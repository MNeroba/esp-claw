/*
 * Host regression for durable attachment mutation fencing (STO-03 follow-up).
 *
 * Compiles the real pure predicate, process-wide store/manifest, transient pin
 * registry, and the real Files API + cap_files handlers (the latter extracted
 * verbatim by run_tests.py). The filesystem is a private temporary DATA root;
 * only ESP-IDF/FreeRTOS primitives are stubbed.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "cJSON.h"
#include "claw_paths.h"
#include "claw_utils_attachment_fence.h"
#include "claw_utils_attachment_store.h"
#include "claw_utils_file.h"
#include "claw_utils_file_pin.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define HTTP_SERVER_PATH_MAX        256
#define HTTP_SERVER_UPLOAD_MAX_SIZE (64U * 1024U * 1024U)
#define HTTP_SERVER_SCRATCH_SIZE    16

enum {
    HTTPD_400_BAD_REQUEST = 400,
    HTTPD_404_NOT_FOUND = 404,
    HTTPD_500_INTERNAL_SERVER_ERROR = 500,
};

typedef struct {
    size_t content_len;
} httpd_req_t;

/* The extracted cap_files handlers take the capability context pointer but
 * never inspect it; the real struct is not needed on the host. */
typedef struct {
    int unused;
} claw_cap_call_context_t;

static const char *TAG = "mutation_fence_test";

static char s_root[512];
static char s_manifest[600];
static char s_query_path[HTTP_SERVER_PATH_MAX];
static bool s_query_recursive;
static const char *s_json_body;

static int s_status_code;
static char s_status_text[40];
static char s_body[256];
static char s_error_code[64];

typedef struct {
    char storage_base_path[HTTP_SERVER_PATH_MAX];
} http_server_ctx_t;

static http_server_ctx_t s_ctx;

const char *esp_err_to_name(esp_err_t err)
{
    return err == ESP_OK ? "ESP_OK" : "ESP_ERROR";
}

void host_log_noop(const char *tag, const char *format, ...)
{
    (void)tag;
    (void)format;
}

const char *claw_paths_get(claw_path_root_t root)
{
    return root == CLAW_PATH_DATA ? s_root : NULL;
}

http_server_ctx_t *http_server_ctx(void)
{
    return &s_ctx;
}

/* --- FreeRTOS recursive mutex ------------------------------------------- */

struct host_recursive_semaphore {
    pthread_mutex_t mutex;
};

SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void)
{
    struct host_recursive_semaphore *semaphore = calloc(1, sizeof(*semaphore));
    pthread_mutexattr_t attributes;

    assert(semaphore);
    assert(pthread_mutexattr_init(&attributes) == 0);
    assert(pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE) == 0);
    assert(pthread_mutex_init(&semaphore->mutex, &attributes) == 0);
    assert(pthread_mutexattr_destroy(&attributes) == 0);
    return semaphore;
}

BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t semaphore,
                                   TickType_t ticks_to_wait)
{
    (void)ticks_to_wait;
    return pthread_mutex_lock(&semaphore->mutex) == 0 ? 1 : 0;
}

BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t semaphore)
{
    return pthread_mutex_unlock(&semaphore->mutex) == 0 ? 1 : 0;
}

/* --- HTTP server / httpd stubs ------------------------------------------ */

static bool http_server_auth_require(httpd_req_t *req)
{
    (void)req;
    return true;
}

static bool http_server_path_is_safe(const char *path)
{
    return path && path[0] == '/' && !strstr(path, "..") &&
           !strchr(path, '\\');
}

static esp_err_t http_server_query_get(httpd_req_t *req, const char *key,
                                       char *value, size_t value_size)
{
    (void)req;
    if (strcmp(key, "path") == 0) {
        return snprintf(value, value_size, "%s", s_query_path) < (int)value_size
               ? ESP_OK : ESP_ERR_INVALID_SIZE;
    }
    if (strcmp(key, "recursive") == 0) {
        return snprintf(value, value_size, "%s",
                        s_query_recursive ? "1" : "0") < (int)value_size
               ? ESP_OK : ESP_ERR_INVALID_SIZE;
    }
    return ESP_ERR_NOT_FOUND;
}

static esp_err_t http_server_resolve_storage_path(const char *relative_path,
                                                  char *full_path,
                                                  size_t full_path_size)
{
    if (!http_server_path_is_safe(relative_path)) return ESP_ERR_INVALID_ARG;
    return snprintf(full_path, full_path_size, "%s%s", s_root,
                    relative_path) < (int)full_path_size
           ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

static char *http_server_alloc_scratch_buffer(void)
{
    return malloc(HTTP_SERVER_SCRATCH_SIZE);
}

static int httpd_req_recv(httpd_req_t *req, char *buffer, size_t length)
{
    (void)req;
    memset(buffer, 'x', length);
    return (int)length;
}

static int httpd_resp_set_type(httpd_req_t *req, const char *type)
{
    (void)req;
    (void)type;
    return ESP_OK;
}

static int httpd_resp_set_hdr(httpd_req_t *req, const char *key,
                              const char *value)
{
    (void)req;
    (void)key;
    (void)value;
    return ESP_OK;
}

static int httpd_resp_set_status(httpd_req_t *req, const char *status)
{
    (void)req;
    snprintf(s_status_text, sizeof(s_status_text), "%s", status);
    s_status_code = atoi(status);
    return ESP_OK;
}

static int httpd_resp_sendstr(httpd_req_t *req, const char *body)
{
    (void)req;
    snprintf(s_body, sizeof(s_body), "%s", body);
    return ESP_OK;
}

static int httpd_resp_send_err(httpd_req_t *req, int code, const char *message)
{
    (void)req;
    (void)message;
    s_status_code = code;
    return code;
}

static int httpd_resp_send_500(httpd_req_t *req)
{
    (void)req;
    s_status_code = HTTPD_500_INTERNAL_SERVER_ERROR;
    return ESP_FAIL;
}

static void http_server_json_add_string(cJSON *root, const char *key,
                                        const char *value)
{
    cJSON_AddStringToObject(root, key, value);
}

static esp_err_t http_server_send_json_response(httpd_req_t *req, cJSON *root)
{
    cJSON *error = cJSON_GetObjectItem(root, "error");

    (void)req;
    if (cJSON_IsString(error) && error->valuestring) {
        snprintf(s_error_code, sizeof(s_error_code), "%s", error->valuestring);
    }
    cJSON_Delete(root);
    return ESP_OK;
}

static esp_err_t http_server_parse_json_body(httpd_req_t *req, cJSON **out_root)
{
    (void)req;
    *out_root = s_json_body ? cJSON_Parse(s_json_body) : NULL;
    return *out_root ? ESP_OK : ESP_ERR_INVALID_ARG;
}

#include "files.inc"

#include "cap.inc"

/* --- helpers ------------------------------------------------------------ */

static void join(char *out, size_t out_size, const char *relative)
{
    int written = snprintf(out, out_size, "%s%s", s_root, relative);
    assert(written > 0 && (size_t)written < out_size);
}

static void make_dirs(const char *relative)
{
    char path[600];

    join(path, sizeof(path), relative);
    for (char *cursor = path + strlen(s_root) + 1; ; cursor++) {
        if (*cursor == '/' || *cursor == '\0') {
            char saved = *cursor;

            *cursor = '\0';
            if (mkdir(path, 0775) != 0) assert(errno == EEXIST);
            *cursor = saved;
            if (!saved) break;
        }
    }
}

static void put(const char *path, const char *text)
{
    FILE *file = fopen(path, "wb");

    assert(file);
    assert(fwrite(text, 1, strlen(text), file) == strlen(text));
    assert(fclose(file) == 0);
}

static void put_relative(const char *relative, const char *text)
{
    char absolute[600];

    join(absolute, sizeof(absolute), relative);
    put(absolute, text);
}

static void expect(const char *path, const char *text)
{
    char buffer[512];
    FILE *file = fopen(path, "rb");
    size_t read;

    assert(file);
    read = fread(buffer, 1, sizeof(buffer) - 1, file);
    assert(!ferror(file));
    assert(fclose(file) == 0);
    buffer[read] = '\0';
    assert(strcmp(buffer, text) == 0);
}

static bool exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

static char *read_file(const char *path)
{
    FILE *file = fopen(path, "rb");
    long size;
    char *buffer;

    assert(file);
    assert(fseek(file, 0, SEEK_END) == 0);
    size = ftell(file);
    assert(size >= 0);
    assert(fseek(file, 0, SEEK_SET) == 0);
    buffer = malloc((size_t)size + 1);
    assert(buffer);
    assert(fread(buffer, 1, (size_t)size, file) == (size_t)size);
    assert(fclose(file) == 0);
    buffer[size] = '\0';
    return buffer;
}

static void reset_http(void)
{
    s_status_code = 0;
    s_status_text[0] = '\0';
    s_body[0] = '\0';
    s_error_code[0] = '\0';
}

static esp_err_t store_check(const char *relative, bool include_descendants)
{
    char absolute[600];

    join(absolute, sizeof(absolute), relative);
    return claw_attachment_store_check_mutation_absolute(
        absolute, include_descendants);
}

static claw_attachment_mutation_t pure_check(const char *relative,
                                             bool include_descendants)
{
    /* Records are canonical; only the mutated target varies so normalization
     * and boundary behavior are exercised. */
    static const char *const records[1] = {"/inbox/webim/guarded.png"};
    char absolute[600];

    join(absolute, sizeof(absolute), relative);
    return claw_utils_attachment_fence_check_paths(
        s_root, records, 1, absolute, include_descendants);
}

static esp_err_t cap_write(const char *relative, const char *content,
                           char *output)
{
    char absolute[600];
    char input[1400];

    join(absolute, sizeof(absolute), relative);
    snprintf(input, sizeof(input), "{\"path\":\"%s\",\"content\":\"%s\"}",
             absolute, content);
    output[0] = '\0';
    return cap_files_write_file_execute(input, NULL, output, 512);
}

static esp_err_t cap_delete(const char *relative, char *output)
{
    char absolute[600];
    char input[800];

    join(absolute, sizeof(absolute), relative);
    snprintf(input, sizeof(input), "{\"path\":\"%s\"}", absolute);
    output[0] = '\0';
    return cap_files_delete_file_execute(input, NULL, output, 512);
}

static esp_err_t cap_copy(const char *src_relative, const char *dst_relative,
                          char *output)
{
    char src[600];
    char dst[600];
    char input[1400];

    join(src, sizeof(src), src_relative);
    join(dst, sizeof(dst), dst_relative);
    snprintf(input, sizeof(input),
             "{\"src_path\":\"%s\",\"dst_path\":\"%s\"}", src, dst);
    output[0] = '\0';
    return cap_files_copy_file_execute(input, NULL, output, 512);
}

static esp_err_t cap_move(const char *src_relative, const char *dst_relative,
                          char *output)
{
    char src[600];
    char dst[600];
    char input[1400];

    join(src, sizeof(src), src_relative);
    join(dst, sizeof(dst), dst_relative);
    snprintf(input, sizeof(input),
             "{\"src_path\":\"%s\",\"dst_path\":\"%s\"}", src, dst);
    output[0] = '\0';
    return cap_files_move_file_execute(input, NULL, output, 512);
}

static esp_err_t http_upload(const char *relative, size_t content_len)
{
    httpd_req_t req = {.content_len = content_len};

    reset_http();
    snprintf(s_query_path, sizeof(s_query_path), "%s", relative);
    return files_upload_handler(&req);
}

static esp_err_t http_delete(const char *relative, bool recursive)
{
    httpd_req_t req = {.content_len = 0};

    reset_http();
    snprintf(s_query_path, sizeof(s_query_path), "%s", relative);
    s_query_recursive = recursive;
    return files_delete_handler(&req);
}

static esp_err_t http_mkdir(const char *relative)
{
    httpd_req_t req = {.content_len = 0};
    static char body[HTTP_SERVER_PATH_MAX + 32];

    reset_http();
    snprintf(body, sizeof(body), "{\"path\":\"%s\"}", relative);
    s_json_body = body;
    return files_mkdir_handler(&req);
}

static void expect_manifest_conflict(esp_err_t result)
{
    assert(result == ESP_OK);
    assert(s_status_code == 409);
    assert(strcmp(s_error_code, "attachment_manifest_conflict") == 0);
}

static void track_guarded(void)
{
    char absolute[600];
    claw_utils_file_identity_t identity = {0};

    join(absolute, sizeof(absolute), "/inbox/webim/guarded.png");
    put(absolute, "accepted bytes");
    assert(claw_attachment_store_track_file_absolute(
               absolute, CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, "session-a",
               "message-a", false, true, 1000000, &identity) == ESP_OK);
}

/* --- tests -------------------------------------------------------------- */

static void test_missing_manifest_self_protection(void)
{
    char output[512];

    assert(!exists(s_manifest));
    assert(claw_attachment_store_open(s_root) == ESP_OK);
    assert(claw_attachment_store_is_open());
    assert(claw_attachment_store_count() == 0);

    /* Self-paths are reserved even with zero records; ordinary writes pass. */
    assert(store_check("/attachment_manifest.txt", false) ==
           ESP_ERR_INVALID_STATE);
    assert(store_check("/attachment_manifest.txt.corrupt.2", false) ==
           ESP_ERR_INVALID_STATE);
    assert(store_check("/attachment_manifest.txt.claw-txn/new", false) ==
           ESP_ERR_INVALID_STATE);
    assert(store_check("/ordinary.txt", false) == ESP_OK);

    expect_manifest_conflict(http_delete("/attachment_manifest.txt", false));
    assert(!exists(s_manifest));

    assert(cap_write("/attachment_manifest.txt", "hijack", output) ==
           ESP_ERR_INVALID_STATE);
    assert(strstr(output, "attachment manifest") != NULL);
    assert(!exists(s_manifest));

    puts("PASS: missing manifest keeps self-paths reserved without a lockout");
}

static void test_predicate(void)
{
    char long_path[CLAW_UTILS_ATTACHMENT_FENCE_TARGET_MAX + 32];

    assert(pure_check("/inbox/webim/guarded.png", false) ==
           CLAW_ATTACHMENT_MUTATION_TRACKED);
    assert(pure_check("/inbox/webim/GUARDED.PNG", false) ==
           CLAW_ATTACHMENT_MUTATION_TRACKED);
    assert(pure_check("/inbox/webim//guarded.png", false) ==
           CLAW_ATTACHMENT_MUTATION_TRACKED);
    assert(pure_check("/inbox/webim/./guarded.png", false) ==
           CLAW_ATTACHMENT_MUTATION_TRACKED);
    assert(pure_check("/inbox/webim/guarded.png.bak", false) ==
           CLAW_ATTACHMENT_MUTATION_ALLOWED);

    /* Exact-only does not block a parent directory; descendants does. */
    assert(pure_check("/inbox/webim", false) ==
           CLAW_ATTACHMENT_MUTATION_ALLOWED);
    assert(pure_check("/inbox/webim", true) ==
           CLAW_ATTACHMENT_MUTATION_TRACKED);
    assert(pure_check("/inbox", true) == CLAW_ATTACHMENT_MUTATION_TRACKED);
    assert(pure_check("/inbox2", true) == CLAW_ATTACHMENT_MUTATION_ALLOWED);

    assert(pure_check("/attachment_manifest.txt", false) ==
           CLAW_ATTACHMENT_MUTATION_RESERVED);
    assert(pure_check("/ATTACHMENT_MANIFEST.TXT", false) ==
           CLAW_ATTACHMENT_MUTATION_RESERVED);
    assert(pure_check("/attachment_manifest.txt.corrupt", false) ==
           CLAW_ATTACHMENT_MUTATION_RESERVED);
    assert(pure_check("/attachment_manifest.txt.corrupt.3", false) ==
           CLAW_ATTACHMENT_MUTATION_RESERVED);
    assert(pure_check("/attachment_manifest.txt.claw-txn", false) ==
           CLAW_ATTACHMENT_MUTATION_RESERVED);
    assert(pure_check("/attachment_manifest.txt.claw-txn/journal", false) ==
           CLAW_ATTACHMENT_MUTATION_RESERVED);
    assert(pure_check("/attachment_manifest.txt.bak", false) ==
           CLAW_ATTACHMENT_MUTATION_RESERVED);
    assert(pure_check("/attachment_manifest.txtx", false) ==
           CLAW_ATTACHMENT_MUTATION_ALLOWED);
    assert(pure_check("/ordinary.txt", false) ==
           CLAW_ATTACHMENT_MUTATION_ALLOWED);

    /* The DATA root contains the manifest self-path. */
    assert(pure_check("/", true) == CLAW_ATTACHMENT_MUTATION_RESERVED);
    assert(pure_check("/", false) == CLAW_ATTACHMENT_MUTATION_ALLOWED);

    /* The store snapshot applies the same exact/descendant policy. */
    assert(store_check("/inbox/webim/guarded.png", false) ==
           ESP_ERR_INVALID_STATE);
    assert(store_check("/inbox/webim/GUARDED.PNG", true) ==
           ESP_ERR_INVALID_STATE);
    assert(store_check("/inbox", true) == ESP_ERR_INVALID_STATE);
    assert(store_check("/inbox2", true) == ESP_OK);
    assert(store_check("/ordinary.txt", false) == ESP_OK);

    memset(long_path, 'a', sizeof(long_path) - 1);
    long_path[0] = '/';
    long_path[sizeof(long_path) - 1] = '\0';
    assert(claw_utils_attachment_fence_check_paths(
               s_root, NULL, 0, long_path, false) ==
           CLAW_ATTACHMENT_MUTATION_UNVERIFIABLE);
    assert(claw_utils_attachment_fence_check_paths(
               s_root, NULL, 0, "relative.png", false) ==
           CLAW_ATTACHMENT_MUTATION_UNVERIFIABLE);

    puts("PASS: exact, descendant, boundary, case and self-path predicate");
}

static void test_cap_files_byte_preservation(void)
{
    char output[512];
    char guarded[600];
    char copy_path[600];

    join(guarded, sizeof(guarded), "/inbox/webim/guarded.png");
    join(copy_path, sizeof(copy_path), "/inbox/webim/copied.png");

    assert(cap_write("/inbox/webim/guarded.png", "replacement", output) ==
           ESP_ERR_INVALID_STATE);
    assert(strstr(output, "durable attachment manifest") != NULL);
    expect(guarded, "accepted bytes");

    assert(cap_delete("/inbox/webim/guarded.png", output) ==
           ESP_ERR_INVALID_STATE);
    expect(guarded, "accepted bytes");

    put_relative("/scratch.txt", "scratch");
    assert(cap_copy("/scratch.txt", "/inbox/webim/guarded.png", output) ==
           ESP_ERR_INVALID_STATE);
    expect(guarded, "accepted bytes");

    put(copy_path, "scratch");
    assert(cap_move("/inbox/webim/guarded.png", "/inbox/webim/copied.png",
                    output) == ESP_ERR_INVALID_STATE);
    expect(guarded, "accepted bytes");
    expect(copy_path, "scratch");

    assert(cap_move("/inbox/webim/copied.png", "/inbox/webim/guarded.png",
                    output) == ESP_ERR_INVALID_STATE);
    expect(guarded, "accepted bytes");
    expect(copy_path, "scratch");

    /* Copying *from* a tracked source only reads it and must stay allowed. */
    assert(cap_copy("/inbox/webim/guarded.png", "/inbox/webim/copied.png",
                    output) == ESP_OK);
    expect(copy_path, "accepted bytes");
    expect(guarded, "accepted bytes");

    assert(cap_write("/attachment_manifest.txt", "hijack", output) ==
           ESP_ERR_INVALID_STATE);
    assert(cap_delete("/attachment_manifest.txt", output) ==
           ESP_ERR_INVALID_STATE);
    char *manifest = read_file(s_manifest);
    assert(strstr(manifest, "CLAW-ATTACH-MANIFEST/1") != NULL);
    free(manifest);

    puts("PASS: cap_files write/delete/copy-dst/move-src+dst preserve bytes");
}

static void test_files_byte_preservation(void)
{
    char guarded[600];
    char *before;

    join(guarded, sizeof(guarded), "/inbox/webim/guarded.png");
    before = read_file(s_manifest);

    expect_manifest_conflict(http_upload("/inbox/webim/guarded.png", 3));
    expect(guarded, "accepted bytes");
    {
        char txn[700];
        join(txn, sizeof(txn), "/inbox/webim/guarded.png.claw-txn");
        assert(!exists(txn));
    }

    expect_manifest_conflict(http_upload("/inbox/webim/GUARDED.PNG", 3));
    expect(guarded, "accepted bytes");

    expect_manifest_conflict(http_upload("/attachment_manifest.txt", 3));
    char *after = read_file(s_manifest);
    assert(strcmp(before, after) == 0);
    free(after);

    expect_manifest_conflict(http_delete("/inbox/webim/guarded.png", false));
    expect(guarded, "accepted bytes");

    expect_manifest_conflict(http_delete("/inbox/webim", true));
    expect(guarded, "accepted bytes");

    expect_manifest_conflict(http_mkdir("/attachment_manifest.txt"));

    /* Untracked operations still work and publish complete bytes. */
    assert(http_upload("/inbox/webim/uploaded.png", 5) == ESP_OK);
    assert(s_status_code != 409);
    assert(strstr(s_body, "\"ok\":true") != NULL);
    {
        char uploaded[600];
        join(uploaded, sizeof(uploaded), "/inbox/webim/uploaded.png");
        expect(uploaded, "xxxxx");
    }
    assert(http_mkdir("/inbox/webim/newdir") == ESP_OK);
    {
        char newdir[600];
        struct stat st;
        join(newdir, sizeof(newdir), "/inbox/webim/newdir");
        assert(stat(newdir, &st) == 0 && S_ISDIR(st.st_mode));
    }

    assert(http_delete("/inbox/webim/uploaded.png", false) == ESP_OK);
    {
        char uploaded[600];
        join(uploaded, sizeof(uploaded), "/inbox/webim/uploaded.png");
        assert(!exists(uploaded));
    }

    free(before);

    /* Store closed: Files still reserves the manifest self-path from the DATA
     * root and keeps ordinary deletion working. */
    claw_attachment_store_close();
    assert(!claw_attachment_store_is_open());
    expect_manifest_conflict(http_delete("/attachment_manifest.txt", false));
    put_relative("/scratch.txt", "scratch");
    {
        char scratch[600];
        join(scratch, sizeof(scratch), "/scratch.txt");
        assert(http_delete("/scratch.txt", false) == ESP_OK);
        assert(!exists(scratch));
    }
    assert(claw_attachment_store_open(s_root) == ESP_OK);

    puts("PASS: Files upload/delete/recursive delete/mkdir 409 and preserve bytes");
}

static void test_release_allows_untracked(void)
{
    char output[512];
    char guarded[600];

    join(guarded, sizeof(guarded), "/inbox/webim/guarded.png");
    assert(claw_attachment_store_forget_relative("/inbox/webim/guarded.png") ==
           ESP_OK);
    assert(claw_attachment_store_count() == 0);
    assert(store_check("/inbox/webim/guarded.png", false) == ESP_OK);
    assert(store_check("/inbox/webim", true) == ESP_OK);
    expect(guarded, "accepted bytes");

    assert(cap_write("/inbox/webim/guarded.png", "replacement", output) ==
           ESP_OK);
    expect(guarded, "replacement");
    assert(cap_delete("/inbox/webim/guarded.png", output) == ESP_OK);
    assert(!exists(guarded));

    puts("PASS: forgetting a record releases the path for untracked mutations");
}

static void test_corrupt_manifest_conservative(void)
{
    char corrupt[700];
    char old_path[600];
    char output[512];
    claw_attachment_manifest_cleanup_report_t report = {0};
    esp_err_t err;

    join(corrupt, sizeof(corrupt), "/attachment_manifest.txt.corrupt");
    join(old_path, sizeof(old_path), "/inbox/webim/old.png");
    put(old_path, "old tracked bytes");

    claw_attachment_store_close();
    put(s_manifest, "garbage\n");
    err = claw_attachment_store_open(s_root);
    assert(err == ESP_ERR_INVALID_STATE);
    assert(claw_attachment_store_is_open());
    assert(claw_attachment_store_is_degraded());
    assert(claw_attachment_store_count() == 0);

    /* The rejected bytes are quarantined, preserved and themselves reserved. */
    assert(exists(corrupt));
    expect(corrupt, "garbage\n");
    assert(store_check("/attachment_manifest.txt.corrupt", false) ==
           ESP_ERR_INVALID_STATE);
    assert(store_check("/attachment_manifest.txt.claw-txn/new", false) ==
           ESP_ERR_INVALID_STATE);

    /* No global /inbox/webim lockout (avoid bricking); no tracked path can be
     * enumerated, so previously tracked paths are merely untracked again. */
    assert(store_check("/inbox/webim/old.png", false) == ESP_OK);
    assert(cap_write("/inbox/webim/old.png", "new bytes without a manifest",
                     output) == ESP_OK);
    expect(old_path, "new bytes without a manifest");

    /* Cleanup has no records and must never delete a file. */
    assert(claw_attachment_store_cleanup(2000000, 60, 2, false, &report) ==
           ESP_OK);
    assert(report.deleted == 0);
    assert(exists(old_path));

    claw_attachment_store_close();
    puts("PASS: corrupt manifest is quarantined, not a lockout, and deletes nothing");
}

int main(void)
{
    char temporary[] = "/tmp/claw-attachment-fence-XXXXXX";

    assert(mkdtemp(temporary) != NULL);
    snprintf(s_root, sizeof(s_root), "%s", temporary);
    snprintf(s_ctx.storage_base_path, sizeof(s_ctx.storage_base_path), "%s",
             s_root);
    snprintf(s_manifest, sizeof(s_manifest), "%s/attachment_manifest.txt",
             s_root);

    test_missing_manifest_self_protection();

    make_dirs("/inbox/webim");
    track_guarded();

    test_predicate();
    test_cap_files_byte_preservation();
    test_files_byte_preservation();
    test_release_allows_untracked();
    test_corrupt_manifest_conservative();

    puts("PASS: attachment mutation fence host regression");
    return 0;
}
