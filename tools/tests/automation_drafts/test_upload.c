/* Exercise the exact production upload handler on a temporary host directory. */
#define _GNU_SOURCE
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#define HTTP_SERVER_PATH_MAX 256
#define HTTP_SERVER_UPLOAD_MAX_SIZE 1024
#define HTTP_SERVER_SCRATCH_SIZE 16
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGI(...) ((void)0)
typedef int esp_err_t;
enum { ESP_OK = 0, ESP_ERR_NO_MEM = -1, HTTPD_400_BAD_REQUEST = 400, HTTPD_500_INTERNAL_SERVER_ERROR = 500 };
typedef struct { size_t content_len; } httpd_req_t;
static bool fail_alloc;
static char target[HTTP_SERVER_PATH_MAX];
static size_t test_strlcpy(char *dst,const char *src,size_t size) {
    size_t n = strlen(src); if (size) { size_t m = n < size-1 ? n : size-1; memcpy(dst,src,m); dst[m] = 0; } return n;
}
#define strlcpy test_strlcpy
static bool http_server_auth_require(httpd_req_t *r) { (void)r; return true; }
static int http_server_query_get(httpd_req_t *r,const char *key,char *dst,size_t n) { (void)r; (void)key; strlcpy(dst,"/file",n); return ESP_OK; }
static int http_server_resolve_storage_path(const char *p,char *dst,size_t n) { (void)p; strlcpy(dst,target,n); return ESP_OK; }
static int httpd_resp_send_err(httpd_req_t *r,int code,const char *m) { (void)r; (void)m; return code; }
static void httpd_resp_send_500(httpd_req_t *r) { (void)r; }
static char *http_server_alloc_scratch_buffer(void) { return fail_alloc ? NULL : malloc(HTTP_SERVER_SCRATCH_SIZE); }
static int httpd_req_recv(httpd_req_t *r,char *buf,size_t n) { (void)r; memset(buf,'x',n); return (int)n; }
static void httpd_resp_set_type(httpd_req_t *r,const char *t) { (void)r; (void)t; }
static void httpd_resp_set_hdr(httpd_req_t *r,const char *h,const char *v) { (void)r; (void)h; (void)v; }
static int httpd_resp_sendstr(httpd_req_t *r,const char *s) { (void)r; (void)s; return ESP_OK; }
#include "upload.inc"
int main(void) {
    char directory[] = "/tmp/claw-upload-XXXXXX"; assert(mkdtemp(directory));
    snprintf(target,sizeof(target),"%s/data",directory);
    FILE *f = fopen(target,"wb"); assert(f); assert(fputs("preserve me",f) >= 0); assert(!fclose(f));
    httpd_req_t req = {.content_len=33}; fail_alloc = true;
    assert(files_upload_handler(&req) == ESP_ERR_NO_MEM);
    char buf[64] = {0}; f = fopen(target,"rb"); assert(f); assert(fread(buf,1,sizeof(buf),f) == 11); assert(!fclose(f)); assert(!strcmp(buf,"preserve me"));
    fail_alloc = false; assert(files_upload_handler(&req) == ESP_OK);
    f = fopen(target,"rb"); assert(f); assert(fread(buf,1,sizeof(buf),f) == 33); assert(!fclose(f));
    for (size_t i=0;i<33;++i) assert(buf[i]=='x');
    req.content_len = 0; fail_alloc = true; assert(files_upload_handler(&req)==ESP_OK);
    struct stat st; assert(!stat(target,&st) && st.st_size==0); assert(!unlink(target));
    strlcpy(target,directory,sizeof(target)); fail_alloc = false; req.content_len = 1;
    assert(files_upload_handler(&req)==HTTPD_500_INTERNAL_SERVER_ERROR); assert(!rmdir(directory));
    puts("PASS: upload OOM preserves existing file; successful and empty uploads; failed open cleanup");
    return 0;
}
