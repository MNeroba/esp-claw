/* Native attachment storage regression; SDK transport and I/O faults mocked. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "esp_log.h"
#include "claw_utils_file.h"

static char target[256], txn_dir[300], stage[320], backup[320], journal[320];
static unsigned char payload[3000];
static const char original[] = "previous attachment";
static const char rival[] = "other writer";
static bool fail_alloc, fail_open, fail_fdopen, fail_write, fail_flush, fail_sync, fail_close;
static bool fail_init, fail_cleanup, complete, chunked, interim, rival_at_cleanup, rival_at_rename;
static bool moved_error, exit_during_receive, exit_after_rename, download_mode;
static int status_code, initiated, performed, callback_failures;
static unsigned write_calls, rename_calls, fail_rename_mask;
static int64_t declared_length;
static size_t payload_size, out_bytes;
static esp_err_t transport_error;

void *__real_calloc(size_t n, size_t size);
int __real_open(const char *path, int flags, ...);
FILE *__real_fdopen(int fd, const char *mode);
size_t __real_fwrite(const void *p, size_t size, size_t n, FILE *f);
int __real_fflush(FILE *f);
int __real_fsync(int fd);
int __real_fclose(FILE *f);
int __real_rename(const char *src, const char *dst);
int __real_unlink(const char *path);

static void put(const char *path, const void *bytes, size_t size) {
    FILE *f = fopen(path, "wb"); assert(f);
    assert(__real_fwrite(bytes, 1, size, f) == size && !__real_fclose(f));
}
static void absent(const char *path) { struct stat st; assert(stat(path, &st) != 0 && errno == ENOENT); }
static void expect(const char *path, const void *bytes, size_t size) {
    unsigned char b[257]; FILE *f = fopen(path, "rb"); assert(f);
    size_t off = 0, n;
    while ((n = fread(b, 1, sizeof(b), f)) != 0) {
        assert(n <= size - off && !memcmp(b, (const unsigned char *)bytes + off, n)); off += n;
    }
    assert(off == size && !ferror(f) && !__real_fclose(f));
}
void *__wrap_calloc(size_t n, size_t size) { if (fail_alloc) return NULL; return __real_calloc(n, size); }
int __wrap_open(const char *path, int flags, ...) {
    if (!strcmp(path, journal)) {
        int mode = 0600;
        if (flags & O_CREAT) {
            va_list ap; va_start(ap, flags); mode = va_arg(ap, int); va_end(ap);
        }
        return __real_open(path, flags, mode);
    }
    assert(!strcmp(path, stage) && (flags & (O_CREAT | O_EXCL | O_WRONLY)) == (O_CREAT | O_EXCL | O_WRONLY));
    assert(!(flags & O_TRUNC));
    va_list ap; va_start(ap, flags); int mode = va_arg(ap, int); va_end(ap);
    assert(mode == (download_mode ? 0600 : 0666));
    if (fail_open) { errno = ENOSPC; return -1; }
    return __real_open(path, flags, mode);
}
FILE *__wrap_fdopen(int fd, const char *mode) { if (fail_fdopen) { errno = ENOMEM; return NULL; } return __real_fdopen(fd, mode); }
size_t __wrap_fwrite(const void *p, size_t size, size_t n, FILE *f) {
    ++write_calls;
    if (fail_write && n) { errno = ENOSPC; return __real_fwrite(p, size, n - 1, f); }
    return __real_fwrite(p, size, n, f);
}
int __wrap_fflush(FILE *f) { if (fail_flush) { errno = ENOSPC; return EOF; } return __real_fflush(f); }
int __wrap_fsync(int fd) { if (fail_sync) { errno = EIO; return -1; } return __real_fsync(fd); }
int __wrap_fclose(FILE *f) { int rc = __real_fclose(f); if (fail_close) { errno = EIO; return EOF; } return rc; }
int __wrap_rename(const char *src, const char *dst) {
    ++rename_calls;
    if (download_mode) assert(!strcmp(src, stage) && !strcmp(dst, target));
    if (rename_calls <= 8 && (fail_rename_mask & (1u << (rename_calls - 1)))) { errno = EIO; return -1; }
    if (rival_at_rename && !strcmp(dst, target)) put(target, rival, sizeof(rival) - 1);
    /* FATFS f_rename fails when its destination exists. */
    struct stat st; if (stat(dst, &st) == 0) { errno = EEXIST; return -1; }
    if (errno != ENOENT) return -1;
    int rc = __real_rename(src, dst);
    if (!rc && exit_after_rename) _exit(70);
    if (!rc && moved_error) { errno = EIO; return -1; }
    return rc;
}
int __wrap_unlink(const char *path) { assert(strcmp(path, target)); return __real_unlink(path); }

static size_t test_strlcpy(char *dst, const char *src, size_t size) {
    size_t n = strlen(src); if (size) { size_t m = n < size - 1 ? n : size - 1; memcpy(dst, src, m); dst[m] = 0; } return n;
}
#define strlcpy test_strlcpy

typedef enum { HTTP_EVENT_ON_DATA, HTTP_EVENT_ON_FINISH } event_id_t;
typedef struct mock_client *esp_http_client_handle_t;
typedef struct {
    event_id_t event_id;
    esp_http_client_handle_t client;
    void *user_data, *data;
    int data_len;
} esp_http_client_event_t;
typedef struct {
    const char *url;
    esp_err_t (*event_handler)(esp_http_client_event_t *);
    void *user_data;
    int timeout_ms, buffer_size, buffer_size_tx;
    esp_err_t (*crt_bundle_attach)(void *);
} esp_http_client_config_t;
struct mock_client { esp_http_client_config_t config; int status; };
static struct mock_client sdk;
static esp_err_t esp_crt_bundle_attach(void *p) { (void)p; return ESP_OK; }
static esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config) {
    ++initiated; absent(target); assert(config->timeout_ms == 30000 && config->buffer_size == 2048 && config->buffer_size_tx == 1024);
    assert(config->event_handler && config->user_data && config->crt_bundle_attach);
    if (fail_init) return NULL;
    sdk.config = *config; sdk.status = 0; return &sdk;
}
static int esp_http_client_get_status_code(esp_http_client_handle_t c) { return c->status; }
static int64_t esp_http_client_get_content_length(esp_http_client_handle_t c) { (void)c; return declared_length; }
static bool esp_http_client_is_complete_data_received(esp_http_client_handle_t c) { (void)c; return complete; }
static bool esp_http_client_is_chunked_response(esp_http_client_handle_t c) { (void)c; return chunked; }
static esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c) {
    (void)c; absent(target);
    if (rival_at_cleanup) put(target, rival, sizeof(rival) - 1);
    return fail_cleanup ? ESP_FAIL : ESP_OK;
}
static void event(esp_http_client_handle_t c, event_id_t id, const void *data, size_t size) {
    absent(target);
    esp_http_client_event_t e = { .event_id=id, .client=c, .user_data=c->config.user_data, .data=(void *)data, .data_len=(int)size };
    /* Match ESP-IDF perform: the callback result need not stop body dispatch. */
    if (c->config.event_handler(&e) != ESP_OK) ++callback_failures;
}
static esp_err_t esp_http_client_perform(esp_http_client_handle_t c) {
    ++performed;
    if (interim) {
        c->status=302; event(c,HTTP_EVENT_ON_DATA,"redirect body",13);
        c->status=401; event(c,HTTP_EVENT_ON_DATA,"auth body",9);
    }
    c->status=status_code;
    for (size_t off=0; off<payload_size;) {
        size_t n=payload_size-off; if(n>701)n=701;
        event(c,HTTP_EVENT_ON_DATA,payload+off,n); off+=n;
        if(exit_during_receive)_exit(71);
    }
    event(c,HTTP_EVENT_ON_FINISH,NULL,0); return transport_error;
}
#include "attachment.inc"

static void join(char *out, size_t cap, const char *base, const char *suffix) { int n=snprintf(out,cap,"%s%s",base,suffix); assert(n>=0 && (size_t)n<cap); }
static void set_target(const char *base, const char *suffix) {
    join(target,sizeof(target),base,suffix); join(txn_dir,sizeof(txn_dir),target,".claw-txn");
    join(stage,sizeof(stage),txn_dir,"/new"); join(backup,sizeof(backup),txn_dir,"/old"); join(journal,sizeof(journal),txn_dir,"/journal");
}
static void remove_fixture(const char *path) { if(__real_unlink(path)!=0)assert(errno==ENOENT); }
static void reset(void) {
    fail_alloc=fail_open=fail_fdopen=fail_write=fail_flush=fail_sync=fail_close=false;
    fail_init=fail_cleanup=chunked=interim=rival_at_cleanup=rival_at_rename=false;
    moved_error=exit_during_receive=exit_after_rename=download_mode=false;
    complete=true; status_code=200; initiated=performed=callback_failures=0;
    write_calls=rename_calls=fail_rename_mask=0; payload_size=sizeof(payload);
    declared_length=(int64_t)payload_size; transport_error=ESP_OK; out_bytes=99;
}
static void fresh(void) {
    reset(); remove_fixture(stage); remove_fixture(backup); remove_fixture(journal);
    if (rmdir(txn_dir) != 0) assert(errno == ENOENT);
    remove_fixture(target);
}
static esp_err_t download(size_t limit) {
    download_mode=true; return cap_im_attachment_download_url_to_file("test","https://mock.invalid/file",target,limit,&out_bytes);
}
static esp_err_t save(const void *data, size_t size) {
    download_mode=false; return cap_im_attachment_save_buffer_to_file("test",target,data,size);
}
static void clean_failure(void) { assert(out_bytes==0); reset(); absent(target); absent(txn_dir); }
static void old_clean(void) { reset(); expect(target,original,sizeof(original)-1); absent(txn_dir); }
#define DL() download(sizeof(payload))
#define SAVE() save(payload,sizeof(payload))

int main(void) {
    char dir[]="/tmp/claw-attachments-XXXXXX"; assert(mkdtemp(dir)); set_target(dir,"/file");
    for(size_t i=0;i<sizeof(payload);i++)payload[i]=(unsigned char)(i*19u);
    fresh(); assert(DL()==ESP_OK && out_bytes==sizeof(payload)); expect(target,payload,sizeof(payload)); absent(txn_dir);
    fresh(); interim=true; assert(DL()==ESP_OK); expect(target,payload,sizeof(payload)); absent(txn_dir);
    fresh(); chunked=true; declared_length=-1; assert(DL()==ESP_OK); expect(target,payload,sizeof(payload)); absent(txn_dir);
    fresh(); put(target,original,sizeof(original)-1); assert(DL()==ESP_ERR_INVALID_STATE && initiated==0 && out_bytes==0); old_clean();
    fresh(); assert(!mkdir(txn_dir,0775)); put(stage,rival,sizeof(rival)-1);
    assert(DL()==ESP_ERR_INVALID_STATE && initiated==0 && out_bytes==0); expect(stage,rival,sizeof(rival)-1); absent(target);
    puts("PASS: complete staged download, intermediate body exclusion, create-only and foreign transaction");

    fresh(); assert(download(sizeof(payload)-1)==ESP_ERR_INVALID_SIZE && callback_failures>0); clean_failure();
    payload_size=1000; declared_length=1000;
    assert(download(sizeof(payload)-1)==ESP_OK && out_bytes==1000); expect(target,payload,1000);
    fresh(); payload_size=0; declared_length=0; assert(DL()!=ESP_OK); clean_failure();
    fresh(); complete=false; assert(DL()!=ESP_OK); clean_failure();
    fresh(); declared_length++; assert(DL()!=ESP_OK); clean_failure();
    fresh(); chunked=true; complete=false; assert(DL()!=ESP_OK); clean_failure();
    for(int i=0;i<3;i++){fresh(); status_code=(int[]){206,404,500}[i]; assert(DL()!=ESP_OK && write_calls==0); clean_failure();}
    fresh(); transport_error=ESP_ERR_INVALID_SIZE; assert(DL()!=ESP_ERR_INVALID_SIZE); clean_failure();
    fresh(); transport_error=ESP_FAIL; assert(DL()!=ESP_OK); clean_failure();
    fresh(); fail_cleanup=true; assert(DL()!=ESP_OK); clean_failure();
    puts("PASS: size-only fallback, incomplete/empty/status/transport failures preserve absent destination");

    fresh(); fail_init=true; assert(DL()!=ESP_OK); clean_failure();
    fresh(); fail_alloc=true; assert(DL()!=ESP_OK && initiated==0); clean_failure();
    fresh(); fail_open=true; assert(DL()!=ESP_OK && initiated==0); clean_failure();
    fresh(); fail_fdopen=true; assert(DL()!=ESP_OK && initiated==0); clean_failure();
    fresh(); fail_write=true; assert(DL()!=ESP_OK && write_calls==1 && callback_failures>1); clean_failure();
    fresh(); fail_flush=true; assert(DL()!=ESP_OK); clean_failure();
    fresh(); fail_sync=true; assert(DL()!=ESP_OK); clean_failure();
    fresh(); fail_close=true; assert(DL()!=ESP_OK); clean_failure();
    fresh(); fail_rename_mask=1; assert(DL()!=ESP_OK); clean_failure();
    puts("PASS: allocation/open/ENOSPC/sticky-write/flush/sync/close/rename failures");

    fresh(); rival_at_cleanup=true; assert(DL()==ESP_ERR_INVALID_STATE && out_bytes==0 && rename_calls==0);
    expect(target,rival,sizeof(rival)-1); absent(txn_dir);
    fresh(); rival_at_rename=true; assert(DL()==ESP_ERR_INVALID_STATE && out_bytes==0);
    expect(target,rival,sizeof(rival)-1); expect(stage,payload,sizeof(payload)); absent(backup);
    fresh(); moved_error=true; assert(DL()==ESP_ERR_INVALID_STATE && out_bytes==0);
    expect(target,payload,sizeof(payload)); absent(stage); struct stat st; assert(!stat(txn_dir,&st) && S_ISDIR(st.st_mode));
    reset(); assert(DL()!=ESP_OK && initiated==0);
    fresh(); for(int boundary=0;boundary<2;boundary++) {
        fresh(); pid_t child=fork(); assert(child>=0);
        if(!child){exit_during_receive=boundary==0; exit_after_rename=boundary==1; (void)DL(); _exit(72);}
        int result; assert(waitpid(child,&result,0)==child && WIFEXITED(result) && WEXITSTATUS(result)==(boundary==0?71:70));
        assert(!stat(txn_dir,&st) && S_ISDIR(st.st_mode));
        if(boundary==0){absent(target); assert(!stat(stage,&st));} else{expect(target,payload,sizeof(payload)); absent(stage);}
        assert(DL()!=ESP_OK && initiated==0);
    }
    puts("PASS: rival creation before commit/at FAT rename, ambiguous publication and process interruptions");

    fresh(); put(target,original,sizeof(original)-1); assert(SAVE()==ESP_OK); expect(target,payload,sizeof(payload)); absent(txn_dir);
    assert(save(NULL,0)==ESP_OK); expect(target,"",0); absent(txn_dir);
    fresh(); put(target,original,sizeof(original)-1); assert(save(NULL,1)==ESP_ERR_INVALID_ARG); old_clean();
    for(int fault=0;fault<7;fault++) {
        fresh(); put(target,original,sizeof(original)-1);
        bool *faults[]={&fail_alloc,&fail_open,&fail_fdopen,&fail_write,&fail_flush,&fail_sync,&fail_close}; *faults[fault]=true;
        assert(SAVE()!=ESP_OK); old_clean();
    }
    fresh(); put(target,original,sizeof(original)-1); fail_rename_mask=2; assert(SAVE()!=ESP_OK); old_clean();
    fresh(); put(target,original,sizeof(original)-1); fail_rename_mask=2|4; assert(SAVE()!=ESP_OK);
    reset(); absent(target); expect(backup,original,sizeof(original)-1); expect(stage,payload,sizeof(payload));
    puts("PASS: binary/empty buffer replacement, failure preservation and retained rollback");

    fresh(); char long_path[300]; memset(long_path,'a',sizeof(long_path)-1); long_path[0]='/'; long_path[sizeof(long_path)-1]=0;
    assert(cap_im_attachment_save_buffer_to_file("test",long_path,payload,sizeof(payload))!=ESP_OK);
    assert(cap_im_attachment_download_url_to_file("test","https://mock.invalid/file",long_path,sizeof(payload),&out_bytes)!=ESP_OK && !out_bytes && initiated==0);
    char subdir[256]; join(subdir,sizeof(subdir),dir,"/nested"); set_target(dir,"/nested/file");
    assert(DL()==ESP_OK); expect(target,payload,sizeof(payload)); fresh(); assert(!rmdir(subdir));
    put(subdir,original,sizeof(original)-1); assert(DL()!=ESP_OK && initiated==0); expect(subdir,original,sizeof(original)-1); remove_fixture(subdir);
    assert(!rmdir(dir));
    puts("PASS: bounded parent path, missing parent creation and non-directory parent rejection");
    return 0;
}
