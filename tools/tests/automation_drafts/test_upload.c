/* Exact production upload handler and staged-file helper on disposable host files.
 * Linker fault hooks emulate FAT rename semantics and I/O failures. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "claw_utils_file.h"
#include "claw_utils_file_pin.h"
#include "claw_utils_attachment_fence.h"
#include "claw_utils_attachment_store.h"
#define HTTP_SERVER_PATH_MAX 256
#define HTTP_SERVER_UPLOAD_MAX_SIZE 1024
#define HTTP_SERVER_SCRATCH_SIZE 16
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGI(...) ((void)0)
enum { HTTPD_400_BAD_REQUEST = 400, HTTPD_500_INTERNAL_SERVER_ERROR = 500 };
typedef struct { size_t content_len; } httpd_req_t;
static bool fail_alloc, fail_calloc, fail_write, fail_flush, fail_sync, fail_close;
static bool fail_backup_unlink, fail_receive, fail_open, fail_fdopen, fail_final_stat;
static unsigned recv_calls, rename_calls, fail_rename_mask, moved_error_at, exit_after_rename;
static char target[HTTP_SERVER_PATH_MAX], directory[HTTP_SERVER_PATH_MAX];
bool claw_attachment_store_is_open(void) { return false; }
esp_err_t claw_attachment_store_check_mutation_absolute(const char *p, bool d) {
    (void)p; (void)d; return ESP_OK;
}
typedef struct { char storage_base_path[HTTP_SERVER_PATH_MAX]; } http_server_ctx_t;
static http_server_ctx_t s_upload_ctx;
static http_server_ctx_t *http_server_ctx(void) { return &s_upload_ctx; }
static esp_err_t files_send_attachment_unavailable(httpd_req_t *req,
                                                   const char *error,
                                                   const char *message,
                                                   const char *status) {
    (void)req; (void)error; (void)message; (void)status;
    return ESP_FAIL;
}
claw_attachment_mutation_t claw_utils_attachment_fence_check_paths(
    const char *root, const char *const *paths, size_t count,
    const char *absolute, bool descendants) {
    (void)root; (void)paths; (void)count; (void)absolute; (void)descendants;
    return CLAW_ATTACHMENT_MUTATION_ALLOWED;
}

static char txn_dir[HTTP_SERVER_PATH_MAX + 32], stage[HTTP_SERVER_PATH_MAX + 40], backup[HTTP_SERVER_PATH_MAX + 40], journal[HTTP_SERVER_PATH_MAX + 40];

void *__real_calloc(size_t n, size_t size);
size_t __real_fwrite(const void *p, size_t size, size_t n, FILE *f);
int __real_fflush(FILE *f);
int __real_fsync(int fd);
int __real_fclose(FILE *f);
int __real_rename(const char *src, const char *dst);
int __real_unlink(const char *path);
int __real_stat(const char *path, struct stat *st);
int __real_open(const char *path, int flags, ...);
FILE *__real_fdopen(int fd, const char *mode);

void *__wrap_calloc(size_t n, size_t size) {
    if (fail_calloc) { errno = ENOMEM; return NULL; }
    return __real_calloc(n, size);
}
size_t __wrap_fwrite(const void *p, size_t size, size_t n, FILE *f) {
    if (fail_write && n) { errno = ENOSPC; return __real_fwrite(p, size, n - 1, f); }
    return __real_fwrite(p, size, n, f);
}
int __wrap_fflush(FILE *f) {
    if (fail_flush) { errno = ENOSPC; return EOF; }
    return __real_fflush(f);
}
int __wrap_fsync(int fd) {
    if (fail_sync) { errno = EIO; return -1; }
    return __real_fsync(fd);
}
int __wrap_fclose(FILE *f) {
    int rc = __real_fclose(f);
    if (fail_close) { errno = EIO; return EOF; }
    return rc;
}
int __wrap_open(const char *path, int flags, ...) {
    if (!strcmp(path, journal)) return __real_open(path, flags, 0600);
    /* The helper must never open the live destination with a truncating mode. */
    assert(strcmp(path, stage) == 0);
    assert((flags & (O_CREAT | O_EXCL | O_WRONLY)) == (O_CREAT | O_EXCL | O_WRONLY));
    assert(!(flags & O_TRUNC));
    if (fail_open) { errno = ENOSPC; return -1; }
    return __real_open(path, flags, 0666);
}
FILE *__wrap_fdopen(int fd, const char *mode) {
    if (fail_fdopen) { errno = ENOMEM; return NULL; }
    return __real_fdopen(fd, mode);
}
int __wrap_stat(const char *path, struct stat *st) {
    if (fail_final_stat && rename_calls >= 2 && !strcmp(path, target)) {
        errno = EIO;
        return -1;
    }
    return __real_stat(path, st);
}
int __wrap_rename(const char *src, const char *dst) {
    ++rename_calls;
    if (rename_calls <= 8 && (fail_rename_mask & (1u << (rename_calls - 1)))) {
        errno = EIO;
        return -1;
    }
    /* ESP-IDF FAT VFS uses f_rename, which refuses an existing destination. */
    struct stat st;
    if (__real_stat(dst, &st) == 0) { errno = EEXIST; return -1; }
    if (errno != ENOENT) return -1;
    int rc = __real_rename(src, dst);
    if (rc == 0 && rename_calls == exit_after_rename) _exit(70);
    if (rc == 0 && rename_calls == moved_error_at) { errno = EIO; return -1; }
    return rc;
}
int __wrap_unlink(const char *path) {
    /* Any attempt by the production helper to unlink the live target fails the test. */
    assert(strcmp(path, target) != 0);
    if (fail_backup_unlink && !strcmp(path, backup)) { errno = EIO; return -1; }
    return __real_unlink(path);
}

static size_t test_strlcpy(char *dst, const char *src, size_t size) {
    size_t n = strlen(src); if (size) { size_t m = n < size-1 ? n : size-1; memcpy(dst,src,m); dst[m] = 0; } return n;
}
#ifdef strlcpy
#undef strlcpy
#endif
#define strlcpy test_strlcpy
static bool http_server_auth_require(httpd_req_t *r) { (void)r; return true; }
static int http_server_query_get(httpd_req_t *r,const char *key,char *dst,size_t n) { (void)r; (void)key; strlcpy(dst,"/file",n); return ESP_OK; }
static int http_server_resolve_storage_path(const char *p,char *dst,size_t n) { (void)p; strlcpy(dst,target,n); return ESP_OK; }
static int httpd_resp_send_err(httpd_req_t *r,int code,const char *m) { (void)r; (void)m; return code; }
static void httpd_resp_send_500(httpd_req_t *r) { (void)r; }
static esp_err_t httpd_resp_set_status(httpd_req_t *r,const char *s) { (void)r; (void)s; return ESP_OK; }
/* The fixture never pins an attachment, so mutation decisions allow the upload. */
esp_err_t claw_utils_file_pin_check_mutation(const char *path,bool include_descendants) {
    (void)path; (void)include_descendants; return ESP_OK;
}
static char *http_server_alloc_scratch_buffer(void) { return fail_alloc ? NULL : malloc(HTTP_SERVER_SCRATCH_SIZE); }
static int httpd_req_recv(httpd_req_t *r,char *buf,size_t n) {
    (void)r; ++recv_calls;
    if (fail_receive && recv_calls > 1) return -1;
    memset(buf,'x',n); return (int)n;
}
static void httpd_resp_set_type(httpd_req_t *r,const char *t) { (void)r; (void)t; }
static void httpd_resp_set_hdr(httpd_req_t *r,const char *h,const char *v) { (void)r; (void)h; (void)v; }
static int httpd_resp_sendstr(httpd_req_t *r,const char *s) { (void)r; assert(!strcmp(s,"{\"ok\":true}")); return ESP_OK; }
#include "upload.inc"

static const char old_data[] = "preserve me";
static const char new_data[] = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
static httpd_req_t req = {.content_len = sizeof(new_data) - 1};
static void reset_faults(void) {
    fail_alloc = fail_calloc = fail_write = fail_flush = fail_sync = fail_close = false;
    fail_backup_unlink = fail_receive = fail_open = fail_fdopen = fail_final_stat = false;
    recv_calls = rename_calls = fail_rename_mask = moved_error_at = exit_after_rename = 0;
}
static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "wb"); assert(f);
    assert(__real_fwrite(text, 1, strlen(text), f) == strlen(text));
    assert(!__real_fclose(f));
}
static void expect(const char *path, const char *text) {
    char buf[64]; FILE *f = fopen(path, "rb"); assert(f);
    size_t n = fread(buf, 1, sizeof(buf), f); assert(!ferror(f)); assert(!__real_fclose(f));
    assert(n == strlen(text) && memcmp(buf, text, n) == 0);
}
static void absent(const char *path) {
    struct stat st; assert(__real_stat(path, &st) != 0 && errno == ENOENT);
}
static void clean_transaction(void) {
    /* Only the test owns these fixtures; production never recursively cleans them. */
    if (__real_unlink(stage) != 0) assert(errno == ENOENT);
    if (__real_unlink(backup) != 0) assert(errno == ENOENT);
    if (__real_unlink(journal) != 0) assert(errno == ENOENT);
    if (rmdir(txn_dir) != 0) assert(errno == ENOENT);
}
static void fresh(void) {
    reset_faults(); clean_transaction(); put(target, old_data);
    req.content_len = sizeof(new_data) - 1;
}
static void expect_old_clean(void) { reset_faults(); expect(target, old_data); absent(txn_dir); }
static void expect_upload_failure(void) { assert(files_upload_handler(&req) == HTTPD_500_INTERNAL_SERVER_ERROR); }

int main(void) {
    char temp[] = "/tmp/claw-upload-XXXXXX"; assert(mkdtemp(temp));
    strlcpy(directory,temp,sizeof(directory));
    assert(snprintf(target,sizeof(target),"%s/data",directory) < (int)sizeof(target));
    assert(snprintf(txn_dir,sizeof(txn_dir),"%s.claw-txn",target) < (int)sizeof(txn_dir));
    assert(snprintf(stage,sizeof(stage),"%s/new",txn_dir) < (int)sizeof(stage));
    assert(snprintf(backup,sizeof(backup),"%s/old",txn_dir) < (int)sizeof(backup));
    assert(snprintf(journal,sizeof(journal),"%s/journal",txn_dir) < (int)sizeof(journal));

    fresh(); fail_alloc = true; assert(files_upload_handler(&req) == ESP_ERR_NO_MEM); expect_old_clean();
    fresh(); fail_calloc = true; expect_upload_failure(); expect_old_clean();
    fresh(); fail_open = true; expect_upload_failure(); expect_old_clean();
    fresh(); fail_fdopen = true; expect_upload_failure(); expect_old_clean();
    fresh(); fail_receive = true; expect_upload_failure(); assert(recv_calls == 2); expect_old_clean();
    fresh(); fail_write = true; expect_upload_failure(); expect_old_clean();
    fresh(); fail_flush = true; expect_upload_failure(); expect_old_clean();
    fresh(); fail_sync = true; expect_upload_failure(); expect_old_clean();
    fresh(); fail_close = true; expect_upload_failure(); expect_old_clean();
    puts("PASS: HTTP allocation/open/receive/ENOSPC/flush/sync/close failures preserve original");

    fresh(); assert(files_upload_handler(&req) == ESP_OK); expect(target, new_data); absent(txn_dir);
    req.content_len = 0; fail_alloc = true; assert(files_upload_handler(&req) == ESP_OK); expect(target, ""); absent(txn_dir);
    fresh(); assert(!__real_unlink(target)); assert(files_upload_handler(&req) == ESP_OK); expect(target, new_data); absent(txn_dir);
    fresh(); req.content_len = HTTP_SERVER_UPLOAD_MAX_SIZE + 1; assert(files_upload_handler(&req) == HTTPD_400_BAD_REQUEST); expect_old_clean();
    fresh(); assert(!__real_unlink(target)); assert(!mkdir(target, 0775)); expect_upload_failure(); absent(txn_dir); assert(!rmdir(target));
    puts("PASS: replacement, empty/new upload, size limit and directory rejection");

    fresh(); assert(!mkdir(txn_dir, 0775)); put(stage, "foreign"); expect_upload_failure(); expect(target, old_data); expect(stage, "foreign"); absent(backup);
    fresh(); claw_utils_file_txn_t first = NULL, second = NULL;
    assert(claw_utils_file_txn_begin(target, &first) == ESP_OK);
    assert(claw_utils_file_txn_begin(target, &second) == ESP_ERR_INVALID_STATE && !second);
    assert(claw_utils_file_txn_write(first, "partial", 7) == ESP_OK); claw_utils_file_txn_abort(first); expect_old_clean();
    fresh(); fail_write = true; assert(claw_utils_file_write_atomic(target, new_data, strlen(new_data)) != ESP_OK); expect_old_clean();
    assert(claw_utils_file_write_atomic(target, new_data, strlen(new_data)) == ESP_OK); expect(target, new_data); absent(txn_dir);
    fresh(); assert(claw_utils_file_txn_begin(target, &first) == ESP_OK);
    assert(claw_utils_file_txn_write(first, NULL, 1) != ESP_OK); assert(claw_utils_file_txn_commit(first) != ESP_OK); expect_old_clean();
    puts("PASS: exclusive transaction, foreign directory preservation, helper success/error and sticky write failure");

    fresh(); fail_rename_mask = 1u; expect_upload_failure(); reset_faults(); expect(target, old_data); expect(stage, new_data); absent(backup);
    fresh(); fail_rename_mask = 2u; expect_upload_failure(); expect_old_clean();
    fresh(); fail_rename_mask = 2u | 4u; expect_upload_failure(); reset_faults(); absent(target); expect(backup, old_data); expect(stage, new_data);
    assert(claw_utils_file_txn_begin(target, &second) == ESP_ERR_INVALID_STATE && !second);
    assert(!__real_rename(backup, target)); expect(target, old_data);
    fresh(); moved_error_at = 1; expect_upload_failure(); reset_faults(); absent(target); expect(backup, old_data); expect(stage, new_data);
    fresh(); moved_error_at = 2; expect_upload_failure(); reset_faults(); expect(target, new_data); expect(backup, old_data); absent(stage);
    fresh(); fail_final_stat = true; expect_upload_failure(); reset_faults(); expect(target, new_data); expect(backup, old_data);
    fresh(); fail_backup_unlink = true; assert(files_upload_handler(&req) == ESP_OK); reset_faults(); expect(target, new_data); expect(backup, old_data);
    assert(claw_utils_file_txn_begin(target, &second) == ESP_ERR_INVALID_STATE && !second);
    puts("PASS: FAT rename, failed rollback/ambiguous rename, verification and post-commit cleanup retain recovery material");

    for (unsigned boundary = 1; boundary <= 2; ++boundary) {
        fresh(); pid_t child = fork(); assert(child >= 0);
        if (child == 0) { exit_after_rename = boundary; (void)files_upload_handler(&req); _exit(71); }
        int status; assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 70);
        expect(backup, old_data);
        if (boundary == 1) { absent(target); expect(stage, new_data); }
        else { expect(target, new_data); absent(stage); }
        assert(claw_utils_file_txn_begin(target, &second) == ESP_ERR_INVALID_STATE && !second);
    }
    puts("PASS: process interruption after both rename boundaries retains previous bytes; no automatic recovery claim");
    reset_faults(); clean_transaction(); assert(!__real_unlink(target)); assert(!rmdir(directory));
    return 0;
}
