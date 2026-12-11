/* Native regression tests: real production writer functions, Lua 5.4,
 * cJSON and filesystem; fake HTTP SDK events, never a live network request. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_log.h"
#include "claw_utils_file.h"
#include "cJSON.h"

#define EXT_RAM_BSS_ATTR
static size_t test_strlcpy(char *dst, const char *src, size_t size) {
    size_t n = strlen(src); if (size) { size_t m = n < size - 1 ? n : size - 1; memcpy(dst, src, m); dst[m] = 0; } return n;
}
#define strlcpy test_strlcpy

typedef struct { int unused; } claw_cap_call_context_t;
typedef enum { HTTP_METHOD_GET, HTTP_METHOD_POST, HTTP_METHOD_PUT, HTTP_METHOD_PATCH, HTTP_METHOD_DELETE, HTTP_METHOD_HEAD } esp_http_client_method_t;
typedef enum { HTTP_EVENT_ON_HEADER, HTTP_EVENT_REDIRECT, HTTP_EVENT_ON_DATA, HTTP_EVENT_ON_FINISH } event_id_t;
typedef struct mock_client *esp_http_client_handle_t;
typedef struct {
    event_id_t event_id;
    esp_http_client_handle_t client;
    void *user_data;
    void *data;
    int data_len;
    const char *header_key, *header_value;
} esp_http_client_event_t;
typedef struct {
    const char *url;
    esp_err_t (*event_handler)(esp_http_client_event_t *);
    void *user_data;
    int timeout_ms, buffer_size;
    esp_err_t (*crt_bundle_attach)(void *);
    bool disable_auto_redirect;
} esp_http_client_config_t;
struct mock_client { esp_http_client_config_t config; int status; };
static struct mock_client sdk;
static bool fail_init, fail_method, fail_header, fail_post, fail_cleanup, fail_redirect;
static bool complete, chunked, redirect_body, auth_body, bad_redirect;
static int final_status, performed, redirects, callback_failures;
static int64_t declared_length;
static esp_err_t transport_error;
static size_t payload_size;
static unsigned char payload[3000];
static char target[256], txn_dir[300], stage[320], backup[320], journal[320], legacy_temp[300];
static bool fail_alloc, fail_open, fail_fdopen, fail_write, fail_flush, fail_sync, fail_close;
static unsigned write_calls, rename_calls, fail_rename_mask;
static const char original[] = "original bytes";

void *__real_calloc(size_t n, size_t size);
int __real_open(const char *path, int flags, ...);
FILE *__real_fdopen(int fd, const char *mode);
size_t __real_fwrite(const void *p, size_t size, size_t n, FILE *f);
int __real_fflush(FILE *f);
int __real_fsync(int fd);
int __real_fclose(FILE *f);
int __real_rename(const char *src, const char *dst);
int __real_unlink(const char *path);
void *__wrap_calloc(size_t n, size_t size) {
    if (fail_alloc) { errno = ENOMEM; return NULL; } return __real_calloc(n, size);
}
int __wrap_open(const char *path, int flags, ...) {
    if (!strcmp(path, journal)) return __real_open(path, flags, 0600);
    assert(!strcmp(path, stage) && !(flags & O_TRUNC) && (flags & O_EXCL));
    if (fail_open) { errno = ENOSPC; return -1; } return __real_open(path, flags, 0666);
}
FILE *__wrap_fdopen(int fd, const char *mode) {
    if (fail_fdopen) { errno = ENOMEM; return NULL; } return __real_fdopen(fd, mode);
}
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
    if (rename_calls <= 8 && (fail_rename_mask & (1u << (rename_calls - 1)))) { errno = EIO; return -1; }
    struct stat st; if (stat(dst, &st) == 0) { errno = EEXIST; return -1; }
    if (errno != ENOENT) return -1;
    return __real_rename(src, dst);
}
int __wrap_unlink(const char *path) {
    assert(strcmp(path, target) && strcmp(path, legacy_temp));
    return __real_unlink(path);
}

static esp_err_t esp_crt_bundle_attach(void *p) { (void)p; return ESP_OK; }
static esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config) {
    assert(config->disable_auto_redirect && config->event_handler && config->user_data);
    if (fail_init) return NULL;
    sdk.config = *config; sdk.status = 0; return &sdk;
}
static esp_err_t esp_http_client_set_method(esp_http_client_handle_t c, esp_http_client_method_t m) { (void)c; (void)m; return fail_method ? ESP_FAIL : ESP_OK; }
static esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *k, const char *v) { (void)c; assert(k && v); return fail_header ? ESP_FAIL : ESP_OK; }
static esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t c, const char *data, int n) { (void)c; assert(data && n >= 0); return fail_post ? ESP_FAIL : ESP_OK; }
static esp_err_t esp_http_client_get_url(esp_http_client_handle_t c, char *out, int size) { return strlcpy(out, c->config.url, (size_t)size) < (size_t)size ? ESP_OK : ESP_FAIL; }
static esp_err_t esp_http_client_set_redirection(esp_http_client_handle_t c) { (void)c; ++redirects; return fail_redirect ? ESP_FAIL : ESP_OK; }
static int esp_http_client_get_status_code(esp_http_client_handle_t c) { return c->status; }
static int64_t esp_http_client_get_content_length(esp_http_client_handle_t c) { (void)c; return declared_length; }
static bool esp_http_client_is_complete_data_received(esp_http_client_handle_t c) { (void)c; return complete; }
static bool esp_http_client_is_chunked_response(esp_http_client_handle_t c) { (void)c; return chunked; }
static esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c) { (void)c; return fail_cleanup ? ESP_FAIL : ESP_OK; }
static void event(esp_http_client_handle_t c, event_id_t id, const void *data, size_t n, const char *key, const char *value) {
    esp_http_client_event_t e = { .event_id=id, .client=c, .user_data=c->config.user_data,
        .data=(void *)data, .data_len=(int)n, .header_key=key, .header_value=value };
    /* Real ESP-IDF http_on_body does not propagate the callback return value. */
    if (c->config.event_handler(&e) != ESP_OK) ++callback_failures;
}
static esp_err_t esp_http_client_perform(esp_http_client_handle_t c) {
    ++performed;
    if (redirect_body) {
        c->status = 302;
        event(c, HTTP_EVENT_ON_HEADER, NULL, 0, "Location", bad_redirect ? "https://denied.test/file" : "https://allowed.test/final");
        event(c, HTTP_EVENT_ON_DATA, "redirect body", 13, NULL, NULL);
        event(c, HTTP_EVENT_REDIRECT, NULL, 0, NULL, NULL);
        event(c, HTTP_EVENT_ON_DATA, "late redirect", 13, NULL, NULL);
    }
    if (auth_body) { c->status = 401; event(c, HTTP_EVENT_ON_DATA, "auth body", 9, NULL, NULL); }
    c->status = final_status;
    for (size_t off = 0; off < payload_size;) {
        size_t n = payload_size - off; if (n > 701) n = 701;
        event(c, HTTP_EVENT_ON_DATA, payload + off, n, NULL, NULL); off += n;
    }
    event(c, HTTP_EVENT_ON_FINISH, NULL, 0, NULL, NULL);
    return transport_error;
}
#include "http.inc"

/* Minimal storage-root and attachment-fence surface for the extracted
 * storage.write_file implementation. This suite tests staged publication, not
 * fence policy; the root is "/" and nothing is pinned/tracked, so resolution
 * leaves the absolute target unchanged. */
#define CLAW_PATH_DATA 0
static const char *claw_paths_get(int root) { (void)root; return "/"; }
static esp_err_t claw_utils_file_pin_check_mutation(const char *path, bool descendants) {
    (void)path; (void)descendants; return ESP_OK;
}
static esp_err_t claw_attachment_store_check_mutation_absolute(const char *path, bool descendants) {
    (void)path; (void)descendants; return ESP_OK;
}
typedef enum { CLAW_ATTACHMENT_MUTATION_ALLOWED = 0 } claw_attachment_mutation_t;
static claw_attachment_mutation_t claw_utils_attachment_fence_check_paths(
        const char *root, const char *const *paths, size_t count,
        const char *path, bool descendants) {
    (void)root; (void)paths; (void)count; (void)path; (void)descendants;
    return CLAW_ATTACHMENT_MUTATION_ALLOWED;
}

/* Public Lua 5.4 API declarations for the installed host shared library. */
typedef struct lua_State lua_State;
typedef int (*lua_CFunction)(lua_State *);
typedef intptr_t lua_KContext;
typedef int (*lua_KFunction)(lua_State *, int, lua_KContext);
extern lua_State *luaL_newstate(void);
extern void lua_close(lua_State *);
extern void lua_settop(lua_State *, int);
extern void lua_pushcclosure(lua_State *, lua_CFunction, int);
extern const char *lua_pushlstring(lua_State *, const char *, size_t);
extern int lua_pcallk(lua_State *, int, int, int, lua_KContext, lua_KFunction);
extern int lua_toboolean(lua_State *, int);
extern const char *luaL_checklstring(lua_State *, int, size_t *);
extern int luaL_argerror(lua_State *, int, const char *);
extern int luaL_error(lua_State *, const char *, ...);
extern void lua_pushboolean(lua_State *, int);
extern void *lua_newuserdatauv(lua_State *, size_t, int);
#define lua_newuserdata(L, size) lua_newuserdatauv((L), (size), 1)
#define luaL_argcheck(L, cond, arg, msg) ((void)((cond) || luaL_argerror((L), (arg), (msg))))
#include "lua.inc"

static void join(char *out, size_t size, const char *base, const char *suffix) { int n=snprintf(out,size,"%s%s",base,suffix); assert(n>=0 && (size_t)n<size); }
static void put(const char *path, const void *bytes, size_t size) {
    FILE *f=fopen(path,"wb"); assert(f); assert(__real_fwrite(bytes,1,size,f)==size); assert(!__real_fclose(f));
}
static void expect(const char *path, const void *bytes, size_t size) {
    FILE *f=fopen(path,"rb"); assert(f); unsigned char b[257]; size_t off=0,n;
    while((n=fread(b,1,sizeof(b),f))!=0){ assert(n<=size-off); assert(!memcmp(b,(const unsigned char *)bytes+off,n)); off+=n; }
    assert(off==size && !ferror(f) && !__real_fclose(f));
}
static void absent(const char *path) { struct stat st; assert(stat(path,&st)!=0 && errno==ENOENT); }
static void clean(void) { if(__real_unlink(stage)!=0)assert(errno==ENOENT); if(__real_unlink(backup)!=0)assert(errno==ENOENT); if(__real_unlink(journal)!=0)assert(errno==ENOENT); if(rmdir(txn_dir)!=0)assert(errno==ENOENT); }
static void reset(void) {
    fail_init=fail_method=fail_header=fail_post=fail_cleanup=fail_redirect=false;
    redirect_body=auth_body=bad_redirect=chunked=false; complete=true;
    final_status=200; performed=redirects=callback_failures=0; payload_size=sizeof(payload); declared_length=(int64_t)payload_size; transport_error=ESP_OK;
    fail_alloc=fail_open=fail_fdopen=fail_write=fail_flush=fail_sync=fail_close=false; write_calls=rename_calls=fail_rename_mask=0;
}
static void fresh(void) { reset(); clean(); put(target,original,sizeof(original)-1); }
static void old_clean(void) { reset(); expect(target,original,sizeof(original)-1); absent(txn_dir); expect(legacy_temp,"foreign",7); }
static char output[1024];
static esp_err_t http(const char *method, size_t limit) {
    char input[1024]; int n=snprintf(input,sizeof(input),"{\"url\":\"https://allowed.test/file\",\"method\":\"%s\",\"save_path\":\"%s\",\"max_file_bytes\":%zu,\"headers\":{\"X-Test\":\"1\"}%s}",method,target,limit,!strcmp(method,"POST")?",\"body\":\"test\"":"");
    assert(n>0 && (size_t)n<sizeof(input)); return cap_http_request_execute(input,NULL,output,sizeof(output));
}
static int lua_write(lua_State *L, const char *path, size_t path_len, const void *data, size_t size) {
    lua_settop(L,0); lua_pushcclosure(L,lua_module_storage_write_file,0); lua_pushlstring(L,path,path_len); lua_pushlstring(L,data,size);
    int rc=lua_pcallk(L,2,1,0,0,NULL); if(!rc)assert(lua_toboolean(L,-1)); lua_settop(L,0); return rc;
}
#define HTTP() http("GET",sizeof(payload))
#define LUA() lua_write(L,target,strlen(target),payload,sizeof(payload))

int main(void) {
    char directory[]="/tmp/claw-stream-writes-XXXXXX"; assert(mkdtemp(directory));
    join(target,sizeof(target),directory,"/file"); join(txn_dir,sizeof(txn_dir),target,".claw-txn");
    join(stage,sizeof(stage),txn_dir,"/new"); join(backup,sizeof(backup),txn_dir,"/old"); join(journal,sizeof(journal),txn_dir,"/journal"); join(legacy_temp,sizeof(legacy_temp),target,".tmp");
    for(size_t i=0;i<sizeof(payload);i++)payload[i]=(unsigned char)(i*19u);
    strlcpy(s_http_request.allowlist,"allowed.test",sizeof(s_http_request.allowlist)); put(legacy_temp,"foreign",7);
    lua_State *L=luaL_newstate(); assert(L);

    fresh(); assert(HTTP()==ESP_OK && !strncmp(output,"HTTP 200\nSaved response body",28)); expect(target,payload,sizeof(payload)); absent(txn_dir);
    fresh(); assert(!__real_unlink(target)); assert(HTTP()==ESP_OK); expect(target,payload,sizeof(payload));
    fresh(); payload_size=0; declared_length=0; assert(HTTP()==ESP_OK); expect(target,"",0); absent(txn_dir);
    fresh(); chunked=true; declared_length=-1; assert(HTTP()==ESP_OK); expect(target,payload,sizeof(payload));
    fresh(); final_status=201; assert(http("POST",sizeof(payload))==ESP_OK); expect(target,payload,sizeof(payload));
    puts("PASS: binary/new/empty/chunked HTTP saves, exact cap and POST 201");

    fresh(); transport_error=ESP_FAIL; assert(HTTP()!=ESP_OK); old_clean();
    fresh(); complete=false; assert(HTTP()!=ESP_OK); old_clean();
    fresh(); declared_length++; assert(HTTP()!=ESP_OK); old_clean();
    fresh(); chunked=true; complete=false; assert(HTTP()!=ESP_OK); old_clean();
    fresh(); assert(http("GET",sizeof(payload)-1)!=ESP_OK && callback_failures>0); old_clean();
    fresh(); final_status=206; assert(HTTP()!=ESP_OK && write_calls==0); old_clean();
    fresh(); final_status=404; assert(HTTP()!=ESP_OK && write_calls==0); old_clean();
    fresh(); final_status=500; assert(HTTP()!=ESP_OK && write_calls==0); old_clean();
    fresh(); final_status=201; assert(HTTP()!=ESP_OK); old_clean();
    fresh(); assert(http("HEAD",sizeof(payload))!=ESP_OK && performed==0); old_clean();
    fresh(); final_status=206; assert(http("POST",sizeof(payload))!=ESP_OK); old_clean();
    puts("PASS: transport/length/incomplete/over-limit/status failures never publish");

    fresh(); redirect_body=auth_body=true; assert(HTTP()==ESP_OK && redirects==1); expect(target,payload,sizeof(payload)); absent(txn_dir);
    fresh(); redirect_body=bad_redirect=true; assert(HTTP()!=ESP_OK && redirects==0); old_clean();
    fresh(); redirect_body=fail_redirect=true; assert(HTTP()!=ESP_OK && redirects==1); old_clean();
    fresh(); fail_init=true; assert(HTTP()!=ESP_OK); old_clean();
    fresh(); fail_method=true; assert(HTTP()!=ESP_OK && performed==0); old_clean();
    fresh(); fail_header=true; assert(HTTP()!=ESP_OK && performed==0); old_clean();
    fresh(); fail_post=true; assert(http("POST",sizeof(payload))!=ESP_OK && performed==0); old_clean();
    fresh(); fail_cleanup=true; assert(HTTP()!=ESP_OK); old_clean();
    fresh(); assert(cap_http_request_execute("{\"url\":\"https://denied.test/file\"}",NULL,output,sizeof(output))!=ESP_OK && performed==0); old_clean();
    fresh(); memcpy(payload,"abcdef",6); payload_size=6; declared_length=6; final_status=404;
    assert(cap_http_request_execute("{\"url\":\"https://allowed.test/file\",\"max_body_bytes\":3}",NULL,output,sizeof(output))==ESP_OK);
    assert(!strcmp(output,"HTTP 404 (body truncated)\nabc")); old_clean();
    for(size_t i=0;i<sizeof(payload);i++)payload[i]=(unsigned char)(i*19u);
    puts("PASS: redirect/auth body exclusion, blocked redirects, SDK setup failures, text contract");

    fresh(); fail_alloc=true; assert(HTTP()!=ESP_OK); old_clean();
    fresh(); fail_open=true; assert(HTTP()!=ESP_OK); old_clean();
    fresh(); fail_fdopen=true; assert(HTTP()!=ESP_OK); old_clean();
    fresh(); fail_write=true; assert(HTTP()!=ESP_OK && write_calls==1 && callback_failures>1); old_clean();
    fresh(); fail_flush=true; assert(HTTP()!=ESP_OK); old_clean();
    fresh(); fail_sync=true; assert(HTTP()!=ESP_OK); old_clean();
    fresh(); fail_close=true; assert(HTTP()!=ESP_OK); old_clean();
    fresh(); fail_rename_mask=2; assert(HTTP()!=ESP_OK); old_clean();
    fresh(); fail_rename_mask=2|4; assert(HTTP()!=ESP_OK); reset(); absent(target); expect(backup,original,sizeof(original)-1); expect(stage,payload,sizeof(payload));
    fresh(); assert(!mkdir(txn_dir,0775)); put(stage,"foreign",7); assert(HTTP()!=ESP_OK && performed==0); expect(stage,"foreign",7); expect(target,original,sizeof(original)-1);
    puts("PASS: HTTP allocation/open/ENOSPC/sticky-write/flush/sync/close/rollback/collision faults");

    fresh(); assert(LUA()==0); expect(target,payload,sizeof(payload)); absent(txn_dir);
    fresh(); assert(lua_write(L,target,strlen(target),"",0)==0); expect(target,"",0);
    fresh(); char nul_path[300]; size_t len=strlen(target); memcpy(nul_path,target,len+1); memcpy(nul_path+len+1,"bad",3);
    assert(lua_write(L,nul_path,len+4,payload,sizeof(payload))!=0); old_clean();
    fresh(); fail_alloc=true; assert(LUA()!=0); old_clean();
    fresh(); fail_open=true; assert(LUA()!=0); old_clean();
    fresh(); fail_write=true; assert(LUA()!=0); old_clean();
    fresh(); fail_flush=true; assert(LUA()!=0); old_clean();
    fresh(); fail_sync=true; assert(LUA()!=0); old_clean();
    fresh(); fail_close=true; assert(LUA()!=0); old_clean();
    fresh(); fail_rename_mask=2; assert(LUA()!=0); old_clean();
    fresh(); fail_rename_mask=2|4; assert(LUA()!=0); reset(); absent(target); expect(backup,original,sizeof(original)-1); expect(stage,payload,sizeof(payload));
    fresh(); assert(!mkdir(txn_dir,0775)); put(stage,"foreign",7); assert(LUA()!=0); expect(stage,"foreign",7); expect(target,original,sizeof(original)-1);
    puts("PASS: actual Lua pcall, binary/empty data, NUL path rejection and publication failures");
    lua_close(L); fresh(); assert(!__real_unlink(target)); assert(!__real_unlink(legacy_temp)); assert(!rmdir(directory));
    return 0;
}
