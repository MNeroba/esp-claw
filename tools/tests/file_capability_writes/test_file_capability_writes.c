/* Native disposable-file tests with real cJSON and production capability bodies.
 * Linker fault hooks emulate FAT rename semantics and I/O failures. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "esp_log.h"
#include "claw_utils_file.h"
#include "cJSON.h"

typedef enum { CLAW_PATH_DATA, CLAW_PATH_SYSTEM } claw_path_root_t;
typedef struct { int unused; } claw_cap_call_context_t;
static const char *TAG = "cap_files";
static char data_root[256], system_root[256], source[256], target[256], system_file[256], alias[256];
static char src_txn[300], dst_txn[300], stage[320], backup[320], journal[320], src_journal[320];
static FILE *source_stream;
static bool fail_malloc, fail_calloc, fail_source_open, fail_source_close, fail_dest_close;
static bool fail_write, fail_flush, fail_sync, fail_backup_unlink, fail_final_stat, alias_active;
static unsigned fail_read_at, fail_fstat_at, read_calls, fstat_calls, rename_calls, fail_rename_mask;
static unsigned moved_error_at, exit_after_rename;
static int rename_error;
static bool read_error;
static unsigned char source_data[2500];
static const char original[] = "prior destination";
static char output[1024];

static const char *claw_paths_get(claw_path_root_t key) { return key == CLAW_PATH_DATA ? data_root : system_root; }
static size_t test_strlcpy(char *dst, const char *src, size_t size) {
    size_t n = strlen(src); if (size) { size_t m = n < size-1 ? n : size-1; memcpy(dst,src,m); dst[m] = 0; } return n;
}
#define strlcpy test_strlcpy

void *__real_malloc(size_t size);
void *__real_calloc(size_t n, size_t size);
FILE *__real_fopen(const char *path, const char *mode);
size_t __real_fread(void *p, size_t size, size_t n, FILE *f);
int __real_ferror(FILE *f);
size_t __real_fwrite(const void *p, size_t size, size_t n, FILE *f);
int __real_fflush(FILE *f);
int __real_fsync(int fd);
int __real_fclose(FILE *f);
int __real_fstat(int fd, struct stat *st);
int __real_stat(const char *path, struct stat *st);
int __real_rename(const char *src, const char *dst);
int __real_unlink(const char *path);
int __real_open(const char *path, int flags, ...);

void *__wrap_malloc(size_t size) {
    if (fail_malloc && size == 1024) { errno = ENOMEM; return NULL; }
    return __real_malloc(size);
}
void *__wrap_calloc(size_t n, size_t size) {
    if (fail_calloc) { errno = ENOMEM; return NULL; }
    return __real_calloc(n, size);
}
FILE *__wrap_fopen(const char *path, const char *mode) {
    /* cap_files may open a source for reading; never truncate either live name. */
    assert(!strcmp(mode, "rb"));
    if (fail_source_open) { errno = EIO; return NULL; }
    source_stream = __real_fopen(path, mode);
    return source_stream;
}
size_t __wrap_fread(void *p, size_t size, size_t n, FILE *f) {
    if (f == source_stream && ++read_calls == fail_read_at) { read_error = true; errno = EIO; return 0; }
    return __real_fread(p, size, n, f);
}
int __wrap_ferror(FILE *f) { return (f == source_stream && read_error) || __real_ferror(f); }
size_t __wrap_fwrite(const void *p, size_t size, size_t n, FILE *f) {
    if (fail_write && n) { errno = ENOSPC; return __real_fwrite(p, size, n-1, f); }
    return __real_fwrite(p, size, n, f);
}
int __wrap_fflush(FILE *f) { if (fail_flush) { errno = ENOSPC; return EOF; } return __real_fflush(f); }
int __wrap_fsync(int fd) { if (fail_sync) { errno = EIO; return -1; } return __real_fsync(fd); }
int __wrap_fclose(FILE *f) {
    bool is_source = f == source_stream;
    if (is_source) source_stream = NULL;
    int rc = __real_fclose(f);
    if ((is_source && fail_source_close) || (!is_source && fail_dest_close)) { errno = EIO; return EOF; }
    return rc;
}
int __wrap_fstat(int fd, struct stat *st) {
    int rc = __real_fstat(fd, st);
    if (rc == 0 && ++fstat_calls == fail_fstat_at) st->st_size++;
    return rc;
}
int __wrap_stat(const char *path, struct stat *st) {
    if (fail_final_stat && rename_calls >= 2 && !strcmp(path, target)) { errno = EIO; return -1; }
    /* Emulate a FAT short-name alias with a different lexical lock name. */
    if (alias_active && !strcmp(path, alias)) path = target;
    return __real_stat(path, st);
}
int __wrap_rename(const char *src, const char *dst) {
    ++rename_calls;
    if (rename_calls <= 8 && (fail_rename_mask & (1u << (rename_calls-1)))) { errno = rename_error; return -1; }
    struct stat st;
    if (__real_stat(dst, &st) == 0) { errno = EEXIST; return -1; }
    if (errno != ENOENT) return -1;
    if (alias_active && !strcmp(src, alias)) src = target;
    int rc = __real_rename(src, dst);
    if (!rc && rename_calls == exit_after_rename) _exit(70);
    if (!rc && rename_calls == moved_error_at) { errno = EIO; return -1; }
    return rc;
}
int __wrap_unlink(const char *path) {
    assert(strcmp(path, source) && strcmp(path, target) && strcmp(path, system_file));
    if (fail_backup_unlink && !strcmp(path, backup)) { errno = EIO; return -1; }
    return __real_unlink(path);
}
int __wrap_open(const char *path, int flags, ...) {
    if (!strcmp(path, journal) || !strcmp(path, src_journal)) return __real_open(path, flags, 0600);
    assert(strcmp(path, source) && strcmp(path, target) && strcmp(path, system_file));
    assert((flags & (O_CREAT|O_EXCL|O_WRONLY)) == (O_CREAT|O_EXCL|O_WRONLY) && !(flags & O_TRUNC));
    return __real_open(path, flags, 0666);
}
#include "claw_utils_file_pin.h"

/* This suite exercises the staged-writer contract, not attachment pins; the
 * production handlers must see "no pins" so their conflict branch is skipped. */
esp_err_t claw_utils_file_pin_check_mutation(const char *path, bool include_descendants)
{
    (void)path;
    (void)include_descendants;
    return ESP_OK;
}

/* The durable manifest fence has its own host suite; keep it inactive here so
 * the staged-writer contract is isolated. */
esp_err_t claw_attachment_store_check_mutation_absolute(
    const char *absolute_path, bool include_descendants)
{
    (void)absolute_path;
    (void)include_descendants;
    return ESP_OK;
}

#include "cap.inc"

static void join(char *out, size_t capacity, const char *base, const char *suffix) {
    int n = snprintf(out, capacity, "%s%s", base, suffix); assert(n >= 0 && (size_t)n < capacity);
}
static void put(const char *path, const void *bytes, size_t size) {
    FILE *f = __real_fopen(path, "wb"); assert(f); assert(__real_fwrite(bytes, 1, size, f) == size); assert(!__real_fclose(f));
}
static void expect(const char *path, const void *bytes, size_t size) {
    unsigned char b[257]; FILE *f = __real_fopen(path, "rb"); assert(f);
    size_t off = 0, n; while ((n = __real_fread(b, 1, sizeof(b), f)) != 0) {
        assert(n <= size-off); assert(!memcmp(b, (const unsigned char *)bytes+off, n)); off += n;
    }
    assert(off == size && !__real_ferror(f) && !__real_fclose(f));
}
static void absent(const char *path) { struct stat st; assert(__real_stat(path,&st) != 0 && errno == ENOENT); }
static void exists_dir(const char *path) { struct stat st; assert(!__real_stat(path,&st) && S_ISDIR(st.st_mode)); }
static void remove_fixture(const char *path) { if (__real_unlink(path) != 0) assert(errno == ENOENT); }
static void remove_dir_fixture(const char *path) { if (rmdir(path) != 0) assert(errno == ENOENT); }
static void reset(void) {
    assert(!source_stream);
    fail_malloc=fail_calloc=fail_source_open=fail_source_close=fail_dest_close=false;
    fail_write=fail_flush=fail_sync=fail_backup_unlink=fail_final_stat=alias_active=false;
    fail_read_at=fail_fstat_at=read_calls=fstat_calls=rename_calls=fail_rename_mask=0;
    moved_error_at=exit_after_rename=0; rename_error=EIO; read_error=false;
}
static void fresh(void) {
    reset(); remove_fixture(stage); remove_fixture(backup); remove_fixture(journal); remove_fixture(src_journal);
    remove_dir_fixture(src_txn); remove_dir_fixture(dst_txn);
    put(source, source_data, sizeof(source_data)); put(target, original, sizeof(original)-1);
}
static void expect_originals(void) {
    reset(); expect(source, source_data, sizeof(source_data)); expect(target, original, sizeof(original)-1);
    absent(src_txn); absent(dst_txn);
}
static esp_err_t write_file(const char *path, const char *content) {
    char input[1024]; int n=snprintf(input,sizeof(input),"{\"path\":\"%s\",\"content\":\"%s\"}",path,content);
    assert(n>0 && (size_t)n<sizeof(input)); return cap_files_write_file_execute(input,NULL,output,sizeof(output));
}
static esp_err_t transfer(bool move, const char *src, const char *dst) {
    char input[1024]; int n=snprintf(input,sizeof(input),"{\"src_path\":\"%s\",\"dst_path\":\"%s\"}",src,dst);
    assert(n>0 && (size_t)n<sizeof(input));
    return move ? cap_files_move_file_execute(input,NULL,output,sizeof(output)) : cap_files_copy_file_execute(input,NULL,output,sizeof(output));
}
#define COPY() transfer(false,source,target)
#define MOVE() transfer(true,source,target)

int main(void) {
    char temp[]="/tmp/claw-file-caps-XXXXXX"; assert(mkdtemp(temp));
    join(data_root,sizeof(data_root),temp,"/data"); join(system_root,sizeof(system_root),temp,"/system");
    assert(!mkdir(data_root,0775) && !mkdir(system_root,0775));
    join(source,sizeof(source),data_root,"/source"); join(target,sizeof(target),data_root,"/target");
    join(system_file,sizeof(system_file),system_root,"/seed"); join(alias,sizeof(alias),data_root,"/TARGET~1");
    join(src_txn,sizeof(src_txn),source,".claw-txn"); join(dst_txn,sizeof(dst_txn),target,".claw-txn");
    join(stage,sizeof(stage),dst_txn,"/new"); join(backup,sizeof(backup),dst_txn,"/old"); join(journal,sizeof(journal),dst_txn,"/journal"); join(src_journal,sizeof(src_journal),src_txn,"/journal");
    for(size_t i=0;i<sizeof(source_data);i++) source_data[i]=(unsigned char)(i*19u);
    put(system_file,"seed",4);

    fresh(); assert(write_file(target,"new text")==ESP_OK); expect(target,"new text",8); absent(dst_txn);
    assert(write_file(target,"")==ESP_OK); expect(target,"",0); absent(dst_txn);
    fresh(); fail_calloc=true; assert(write_file(target,"new")!=ESP_OK); expect_originals();
    fresh(); fail_write=true; assert(write_file(target,"new")!=ESP_OK); expect_originals();
    fresh(); fail_flush=true; assert(write_file(target,"new")!=ESP_OK); expect_originals();
    fresh(); fail_sync=true; assert(write_file(target,"new")!=ESP_OK); expect_originals();
    fresh(); fail_dest_close=true; assert(write_file(target,"new")!=ESP_OK); expect_originals();
    fresh(); fail_rename_mask=2; assert(write_file(target,"new")!=ESP_OK); expect_originals();
    puts("PASS: write success, empty file, OOM, write/flush/sync/close and rename failure");

    fresh(); assert(COPY()==ESP_OK); expect(source,source_data,sizeof(source_data)); expect(target,source_data,sizeof(source_data)); absent(dst_txn);
    fresh(); remove_fixture(target); assert(COPY()==ESP_OK); expect(target,source_data,sizeof(source_data));
    fresh(); put(source,"",0); assert(COPY()==ESP_OK); expect(target,"",0); absent(dst_txn);
    fresh(); fail_malloc=true; assert(COPY()!=ESP_OK); expect_originals();
    fresh(); fail_calloc=true; assert(COPY()!=ESP_OK); expect_originals();
    fresh(); fail_source_open=true; assert(COPY()!=ESP_OK); expect_originals();
    fresh(); fail_read_at=2; assert(COPY()!=ESP_OK); assert(read_calls==2); expect_originals();
    fresh(); fail_fstat_at=1; assert(COPY()!=ESP_OK); expect_originals();
    fresh(); fail_fstat_at=2; assert(COPY()!=ESP_OK); expect_originals();
    fresh(); fail_source_close=true; assert(COPY()!=ESP_OK); expect_originals();
    fresh(); fail_write=true; assert(COPY()!=ESP_OK); expect_originals();
    fresh(); fail_flush=true; assert(COPY()!=ESP_OK); expect_originals();
    fresh(); fail_sync=true; assert(COPY()!=ESP_OK); expect_originals();
    fresh(); fail_dest_close=true; assert(COPY()!=ESP_OK); expect_originals();
    fresh(); fail_rename_mask=2; assert(COPY()!=ESP_OK); expect_originals();
    fresh(); fail_rename_mask=2|4; assert(COPY()!=ESP_OK); reset(); expect(source,source_data,sizeof(source_data)); absent(target); expect(backup,original,sizeof(original)-1); expect(stage,source_data,sizeof(source_data));
    puts("PASS: binary/empty copy, source read/length/close faults, destination I/O and retained rollback");

    fresh(); assert(MOVE()==ESP_OK); absent(source); expect(target,source_data,sizeof(source_data)); absent(src_txn); absent(dst_txn);
    fresh(); remove_fixture(target); assert(MOVE()==ESP_OK); absent(source); expect(target,source_data,sizeof(source_data)); absent(src_txn); absent(dst_txn);
    fresh(); fail_calloc=true; assert(MOVE()!=ESP_OK); expect_originals();
    fresh(); fail_rename_mask=1; assert(MOVE()!=ESP_OK); reset(); expect(source,source_data,sizeof(source_data)); expect(target,original,sizeof(original)-1); exists_dir(src_txn); exists_dir(dst_txn);
    fresh(); fail_rename_mask=2; assert(MOVE()!=ESP_OK); expect_originals();
    fresh(); fail_rename_mask=2; rename_error=EXDEV; assert(MOVE()!=ESP_OK); expect_originals();
    fresh(); remove_fixture(target); fail_rename_mask=1; rename_error=EXDEV; assert(MOVE()!=ESP_OK); reset(); expect(source,source_data,sizeof(source_data)); absent(target); absent(src_txn); absent(dst_txn);
    fresh(); fail_rename_mask=2|4; assert(MOVE()!=ESP_OK); reset(); expect(source,source_data,sizeof(source_data)); absent(target); expect(backup,original,sizeof(original)-1); absent(stage); exists_dir(src_txn); exists_dir(dst_txn);
    fresh(); moved_error_at=1; assert(MOVE()!=ESP_OK); reset(); expect(source,source_data,sizeof(source_data)); absent(target); expect(backup,original,sizeof(original)-1); exists_dir(src_txn);
    fresh(); moved_error_at=2; assert(MOVE()!=ESP_OK); reset(); absent(source); expect(target,source_data,sizeof(source_data)); expect(backup,original,sizeof(original)-1); exists_dir(src_txn);
    fresh(); fail_final_stat=true; assert(MOVE()!=ESP_OK); reset(); absent(source); expect(target,source_data,sizeof(source_data)); expect(backup,original,sizeof(original)-1); exists_dir(src_txn);
    fresh(); fail_backup_unlink=true; assert(MOVE()==ESP_OK); reset(); absent(source); expect(target,source_data,sizeof(source_data)); expect(backup,original,sizeof(original)-1); absent(src_txn); exists_dir(dst_txn);
    puts("PASS: move rename, EXDEV without destructive fallback, failed rollback, ambiguous outcomes and cleanup");

    fresh(); assert(!mkdir(src_txn,0775)); assert(MOVE()!=ESP_OK); reset(); expect(source,source_data,sizeof(source_data)); expect(target,original,sizeof(original)-1); exists_dir(src_txn); absent(dst_txn);
    fresh(); assert(!mkdir(dst_txn,0775)); put(stage,"foreign",7); assert(MOVE()!=ESP_OK && COPY()!=ESP_OK && write_file(target,"new")!=ESP_OK); reset(); expect(stage,"foreign",7); expect(source,source_data,sizeof(source_data)); expect(target,original,sizeof(original)-1); absent(src_txn);
    fresh(); assert(transfer(true,source,source)!=ESP_OK); expect_originals();
    fresh(); char dot_alias[256]; join(dot_alias,sizeof(dot_alias),data_root,"/./source"); assert(transfer(true,source,dot_alias)!=ESP_OK); expect_originals();
    fresh(); alias_active=true; assert(transfer(true,alias,target)!=ESP_OK); reset(); expect(source,source_data,sizeof(source_data)); expect(target,original,sizeof(original)-1); absent(dst_txn); char alias_txn[300]; join(alias_txn,sizeof(alias_txn),alias,".claw-txn"); absent(alias_txn);
    puts("PASS: source/destination locks, foreign recovery data and same-name/FAT alias rejection");

    fresh(); assert(write_file(system_file,"forbidden")!=ESP_OK); assert(transfer(true,system_file,target)!=ESP_OK); assert(transfer(true,source,system_file)!=ESP_OK); assert(transfer(false,source,system_file)!=ESP_OK); expect(system_file,"seed",4); expect_originals();
    assert(transfer(false,system_file,target)==ESP_OK); expect(target,"seed",4); expect(system_file,"seed",4);
    fresh(); assert(write_file("relative","forbidden")!=ESP_OK); expect_originals();
    fresh(); remove_fixture(source); assert(COPY()==ESP_ERR_NOT_FOUND); assert(MOVE()==ESP_ERR_NOT_FOUND); expect(target,original,sizeof(original)-1);
    fresh(); remove_fixture(target); assert(!mkdir(target,0775)); assert(COPY()!=ESP_OK && MOVE()!=ESP_OK && write_file(target,"new")!=ESP_OK); exists_dir(target); absent(src_txn); absent(dst_txn); assert(!rmdir(target));
    puts("PASS: SYSTEM read-only, allowed SYSTEM copy, invalid paths, missing source and directory rejection");

    for(unsigned boundary=1;boundary<=2;boundary++) {
        fresh(); pid_t child=fork(); assert(child>=0);
        if(child==0){exit_after_rename=boundary; (void)MOVE(); _exit(71);}
        int status; assert(waitpid(child,&status,0)==child && WIFEXITED(status) && WEXITSTATUS(status)==70);
        expect(backup,original,sizeof(original)-1); exists_dir(src_txn); exists_dir(dst_txn);
        if(boundary==1){expect(source,source_data,sizeof(source_data)); absent(target);}
        else{absent(source); expect(target,source_data,sizeof(source_data));}
    }
    puts("PASS: host process exits after both move rename boundaries retain recoverable names");
    fresh(); remove_fixture(source); remove_fixture(target); remove_fixture(system_file); assert(!rmdir(data_root)); assert(!rmdir(system_root)); assert(!rmdir(temp));
    return 0;
}
