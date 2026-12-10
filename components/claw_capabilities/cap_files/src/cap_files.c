/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "cap_files.h"

#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "claw_cap.h"
#include "claw_paths.h"
#include "claw_utils_attachment_store.h"
#include "claw_utils_file.h"
#include "claw_utils_file_pin.h"
#include "esp_log.h"

static const char *TAG = "cap_files";

#define CAP_FILES_MAX_FILE_SIZE (32 * 1024)

#define CAP_FILES_TRUNCATION_SUFFIX_RESERVE 96

/* Sandbox roots are resolved from claw_paths on demand so cap_files always
 * follows the live mount points (flash vs SD for DATA). Writability is fixed
 * by the semantic role of each logical root: DATA is writable, SYSTEM is the
 * read-only firmware partition. All tool paths must be absolute and fall under
 * one of these roots. */
static const struct {
    claw_path_root_t key;
    bool             writable;
} s_root_specs[] = {
    { CLAW_PATH_DATA,   true  },
    { CLAW_PATH_SYSTEM, false },
};

#define CAP_FILES_ROOT_SPEC_COUNT (sizeof(s_root_specs) / sizeof(s_root_specs[0]))

typedef struct {
    const char *dir;       /* NULL means path matched no configured root */
    bool        writable;
} cap_files_resolved_root_t;

/* Resolve which configured root contains path, returning its live mount path
 * and writability. The dir field is NULL when path escapes every root. */
static cap_files_resolved_root_t cap_files_match_root(const char *path)
{
    cap_files_resolved_root_t result = { NULL, false };

    for (size_t i = 0; i < CAP_FILES_ROOT_SPEC_COUNT; i++) {
        const char *base = claw_paths_get(s_root_specs[i].key);
        size_t      base_len;

        if (!base) {
            continue;
        }
        base_len = strlen(base);
        if (strncmp(path, base, base_len) == 0
            && (path[base_len] == '\0' || path[base_len] == '/')) {
            result.dir = base;
            result.writable = s_root_specs[i].writable;
            return result;
        }
    }
    return result;
}

static bool cap_files_any_root_configured(void)
{
    for (size_t i = 0; i < CAP_FILES_ROOT_SPEC_COUNT; i++) {
        if (claw_paths_get(s_root_specs[i].key)) {
            return true;
        }
    }
    return false;
}

static bool cap_files_text_contains_ci(const char *haystack, const char *needle)
{
    size_t needle_len;

    if (!needle || !needle[0]) {
        return true;
    }
    if (!haystack) {
        return false;
    }

    needle_len = strlen(needle);
    for (const char *cursor = haystack; *cursor; cursor++) {
        size_t i;

        for (i = 0; i < needle_len; i++) {
            unsigned char hc = (unsigned char)cursor[i];
            unsigned char nc = (unsigned char)needle[i];

            if (hc == '\0') {
                return false;
            }
            if (hc >= 'A' && hc <= 'Z') {
                hc = (unsigned char)(hc - 'A' + 'a');
            }
            if (nc >= 'A' && nc <= 'Z') {
                nc = (unsigned char)(nc - 'A' + 'a');
            }
            if (hc != nc) {
                break;
            }
        }
        if (i == needle_len) {
            return true;
        }
    }

    return false;
}

/* Names beginning with '.' are treated as hidden (Unix convention). Seed trees
 * such as /system/.recovery use this prefix to stay out of list_dir output so
 * the LLM does not see or recurse into them. Access by explicit path still works. */
static bool cap_files_is_hidden_name(const char *name)
{
    return name && name[0] == '.';
}

/* Reject invalid UTF-8 before it reaches the VFS. FATFS may otherwise return
 * an unusable byte sequence and a later stat/open would address a different
 * or non-existent entry. */
static bool cap_files_utf8_is_valid(const char *text)
{
    const unsigned char *s = (const unsigned char *)text;

    if (!s) return false;
    while (*s) {
        unsigned char c = *s++;
        if (c < 0x20 || c == 0x7f) return false;
        if (c < 0x80) continue;
        size_t remaining;
        uint32_t cp;
        if ((c & 0xe0) == 0xc0) {
            remaining = 1;
            cp = c & 0x1f;
            if (cp < 2) return false;
        } else if ((c & 0xf0) == 0xe0) {
            remaining = 2;
            cp = c & 0x0f;
        } else if ((c & 0xf8) == 0xf0) {
            remaining = 3;
            cp = c & 0x07;
        } else {
            return false;
        }
        for (size_t i = 0; i < remaining; i++) {
            if ((*s & 0xc0) != 0x80) return false;
            cp = (cp << 6) | (*s++ & 0x3f);
        }
        if ((remaining == 2 && cp < 0x800) ||
                (remaining == 3 && cp < 0x10000) ||
                (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) {
            return false;
        }
    }
    return true;
}

static bool cap_files_path_is_valid(const char *path)
{
    if (!path || !path[0]) {
        return false;
    }
    if (strstr(path, "..") != NULL || strchr(path, '\\') != NULL) {
        return false;
    }
    if (!cap_files_utf8_is_valid(path)) {
        return false;
    }

    return cap_files_match_root(path).dir != NULL;
}

/* A path is writable only when it falls under a root whose role is writable. */
static bool cap_files_path_is_writable(const char *path)
{
    return cap_files_match_root(path).writable;
}

/* Mutating a pinned path would replace or remove the exact bytes an accepted
 * Web Chat attachment still needs; the tool reports a conflict instead. */
static bool cap_files_path_is_pinned(const char *path, bool include_descendants)
{
    return claw_utils_file_pin_check_mutation(path, include_descendants) ==
           ESP_ERR_INVALID_STATE;
}

/* The process-wide attachment store additionally fences durable records and
 * the manifest self-paths. Both guards are evaluated so a closed store never
 * hides a transient pin. */
static bool cap_files_path_is_manifest_protected(const char *path,
                                                 bool include_descendants)
{
    return claw_attachment_store_check_mutation_absolute(path,
                                                         include_descendants) !=
           ESP_OK;
}

/* Tool paths must be absolute. Validate the path lies under a sandbox root and
 * copy it out verbatim; no relative-to-workspace resolution is performed. */
static esp_err_t cap_files_resolve_path(const char *path, char *resolved, size_t resolved_size)
{
    if (!path || !path[0] || !resolved || resolved_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!cap_files_any_root_configured()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (path[0] != '/') {
        ESP_LOGE(TAG, "path must be absolute: %s", path);
        return ESP_ERR_INVALID_ARG;
    }
    if (!cap_files_path_is_valid(path)) {
        ESP_LOGE(TAG, "path escapes roots: %s", path);
        return ESP_ERR_INVALID_ARG;
    }
    if (strlcpy(resolved, path, resolved_size) >= resolved_size) {
        ESP_LOGE(TAG, "path too long: %s", path);
        return ESP_ERR_INVALID_SIZE;
    }

    return ESP_OK;
}

static esp_err_t cap_files_ensure_dir(const char *path)
{
    struct stat st = {0};

    if (stat(path, &st) == 0) {
        return S_ISDIR(st.st_mode) ? ESP_OK : ESP_FAIL;
    }

    if (mkdir(path, 0755) != 0 && errno != EEXIST) {
        ESP_LOGE(TAG, "mkdir %s: errno=%d", path, errno);
        return ESP_FAIL;
    }

    return ESP_OK;
}

static esp_err_t cap_files_ensure_parent_dirs(const char *path)
{
    char dir[256];
    char *slash = NULL;
    char *cursor = NULL;
    cap_files_resolved_root_t root;
    size_t base_len;

    root = cap_files_match_root(path);
    if (!root.dir) {
        return ESP_ERR_INVALID_ARG;
    }

    strlcpy(dir, path, sizeof(dir));
    slash = strrchr(dir, '/');
    if (!slash) {
        return ESP_OK;
    }

    base_len = strlen(root.dir);
    if ((size_t)(slash - dir) <= base_len) {
        return cap_files_ensure_dir(root.dir);
    }
    *slash = '\0';

    if (cap_files_ensure_dir(root.dir) != ESP_OK) {
        return ESP_FAIL;
    }

    cursor = dir + base_len + 1;
    while (*cursor) {
        if (*cursor == '/') {
            *cursor = '\0';
            if (cap_files_ensure_dir(dir) != ESP_OK) {
                *cursor = '/';
                return ESP_FAIL;
            }
            *cursor = '/';
        }
        cursor++;
    }

    return cap_files_ensure_dir(dir);
}

#define CAP_FILES_MAX_RECURSION_DEPTH 16

static esp_err_t cap_files_list_recursive(const char *dir_path,
                                          const char *keyword,
                                          char *output,
                                          size_t output_size,
                                          size_t *offset,
                                          int *count,
                                          unsigned depth)
{
    DIR *dir = NULL;
    struct dirent *entry = NULL;

    if (depth > CAP_FILES_MAX_RECURSION_DEPTH) {
        ESP_LOGW(TAG, "list %s: recursion limit reached", dir_path);
        return ESP_ERR_INVALID_STATE;
    }
    dir = opendir(dir_path);
    if (!dir) {
        ESP_LOGE(TAG, "opendir %s: errno=%d", dir_path, errno);
        return ESP_FAIL;
    }

    while ((entry = readdir(dir)) != NULL) {
        char full_path[256];
        struct stat st = {0};

        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        /* Hide dot-prefixed entries (files and dirs); also stops recursion into them. */
        if (cap_files_is_hidden_name(entry->d_name)) {
            continue;
        }

        if (snprintf(full_path, sizeof(full_path), "%s/%s", dir_path, entry->d_name) >= (int)sizeof(full_path)) {
            ESP_LOGE(TAG, "path too long: %s/%s", dir_path, entry->d_name);
            closedir(dir);
            return ESP_ERR_INVALID_SIZE;
        }

        if (!cap_files_path_is_valid(full_path)) {
            continue;
        }

        if (stat(full_path, &st) != 0) {
            continue;
        }

        if (S_ISDIR(st.st_mode)) {
            esp_err_t err = cap_files_list_recursive(full_path,
                                                     keyword,
                                                     output,
                                                     output_size,
                                                     offset,
                                                     count,
                                                     depth + 1);
            if (err != ESP_OK) {
                closedir(dir);
                return err;
            }
            continue;
        }

        if (keyword && !cap_files_text_contains_ci(full_path, keyword)) {
            continue;
        }

        if (*offset < output_size - 1) {
            int written = snprintf(output + *offset, output_size - *offset, "%s\n", full_path);
            if (written < 0) {
                closedir(dir);
                return ESP_FAIL;
            }
            if ((size_t)written >= output_size - *offset) {
                *offset = output_size - 1;
            } else {
                *offset += (size_t)written;
            }
        }
        (*count)++;
    }

    closedir(dir);
    return ESP_OK;
}

#define CAP_FILES_COPY_BUFFER_SIZE 1024U

static esp_err_t cap_files_copy_file_internal(const char *src_path, const char *dst_path)
{
    struct stat st;
    if (!cap_files_path_is_valid(src_path) || !cap_files_path_is_valid(dst_path) ||
            !cap_files_path_is_writable(dst_path) || strcmp(src_path, dst_path) == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (stat(src_path, &st) != 0) return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    if (!S_ISREG(st.st_mode) || st.st_size < 0) return ESP_ERR_INVALID_ARG;

    /* Allocate bounded scratch on heap, not a 1 KiB task-stack array. */
    uint8_t *buffer = malloc(CAP_FILES_COPY_BUFFER_SIZE);
    if (!buffer) return ESP_ERR_NO_MEM;
    FILE *src = fopen(src_path, "rb");
    claw_utils_file_txn_t txn = NULL;
    esp_err_t err = ESP_FAIL;
    if (!src) goto done;
    if (fstat(fileno(src), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) goto done;
    const uintmax_t expected = (uintmax_t)st.st_size;
    uintmax_t copied = 0;

    if (cap_files_ensure_parent_dirs(dst_path) != ESP_OK) goto done;
    err = claw_utils_file_txn_begin(dst_path, &txn);
    if (err != ESP_OK) goto done;
    for (;;) {
        size_t count = fread(buffer, 1, CAP_FILES_COPY_BUFFER_SIZE, src);
        if (ferror(src) || count > expected - copied || (!count && !feof(src))) {
            err = ESP_FAIL;
            break;
        }
        err = claw_utils_file_txn_write(txn, buffer, count);
        if (err != ESP_OK) break;
        copied += count;
        if (feof(src)) break;
    }
    /* Detect short reads, growth/truncation and a failed source close before
     * publication. Same-size concurrent changes are outside this contract. */
    if (err == ESP_OK && (copied != expected || fstat(fileno(src), &st) != 0 ||
            !S_ISREG(st.st_mode) || st.st_size < 0 || (uintmax_t)st.st_size != expected)) {
        err = ESP_FAIL;
    }

done:
    if (src && fclose(src) != 0 && err == ESP_OK) err = ESP_FAIL;
    free(buffer);
    if (err == ESP_OK) return claw_utils_file_txn_commit(txn);
    claw_utils_file_txn_abort(txn);
    return err;
}

static esp_err_t cap_files_read_file_execute(const char *input_json,
                                             const claw_cap_call_context_t *ctx,
                                             char *output,
                                             size_t output_size)
{
    cJSON *root = NULL;
    const char *path = NULL;
    char resolved_path[256];
    struct stat st = {0};
    FILE *file = NULL;
    size_t max_read;
    size_t read_size;
    size_t suffix_len;
    bool will_truncate;

    (void)ctx;

    root = cJSON_Parse(input_json);
    if (!root) {
        snprintf(output, output_size, "Error: invalid JSON input");
        return ESP_ERR_INVALID_ARG;
    }

    path = cJSON_GetStringValue(cJSON_GetObjectItem(root, "path"));
    if (cap_files_resolve_path(path, resolved_path, sizeof(resolved_path)) != ESP_OK) {
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: path must be an absolute path within an allowed directory");
        return ESP_ERR_INVALID_ARG;
    }

    if (stat(resolved_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        ESP_LOGE(TAG, "stat %s: errno=%d", resolved_path, errno);
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: file not found: %s", resolved_path);
        return ESP_ERR_NOT_FOUND;
    }

    file = fopen(resolved_path, "rb");
    if (!file) {
        ESP_LOGE(TAG, "fopen %s: errno=%d", resolved_path, errno);
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: file not found: %s", resolved_path);
        return ESP_ERR_NOT_FOUND;
    }

    /* Reserve room for a truncation notice instead of rejecting oversized documentation files. */
    max_read = output_size - 1;
    if (max_read > CAP_FILES_MAX_FILE_SIZE) {
        max_read = CAP_FILES_MAX_FILE_SIZE;
    }
    will_truncate = (off_t)max_read < st.st_size;
    if (will_truncate && max_read > CAP_FILES_TRUNCATION_SUFFIX_RESERVE) {
        max_read -= CAP_FILES_TRUNCATION_SUFFIX_RESERVE;
    }

    read_size = fread(output, 1, max_read, file);
    if (ferror(file)) {
        ESP_LOGE(TAG, "fread %s: errno=%d", resolved_path, errno);
        fclose(file);
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: failed to read file: %s", resolved_path);
        return ESP_FAIL;
    }
    output[read_size] = '\0';
    fclose(file);
    cJSON_Delete(root);

    if ((off_t)read_size < st.st_size) {
        ESP_LOGW(TAG, "read_file truncated path=%s read=%u total=%ld", resolved_path, (unsigned)read_size, (long)st.st_size);
        suffix_len = strlen(output);
        if (suffix_len < output_size - 1) {
            snprintf(output + suffix_len,
                     output_size - suffix_len,
                     "\n[read_file truncated: read %u of %ld bytes]",
                     (unsigned)read_size,
                     (long)st.st_size);
        }
    }
    return ESP_OK;
}

static esp_err_t cap_files_write_file_execute(const char *input_json,
                                              const claw_cap_call_context_t *ctx,
                                              char *output,
                                              size_t output_size)
{
    cJSON *root = NULL;
    const char *path = NULL;
    const char *content = NULL;
    char resolved_path[256];
    size_t content_len;

    (void)ctx;

    root = cJSON_Parse(input_json);
    if (!root) {
        snprintf(output, output_size, "Error: invalid JSON input");
        return ESP_ERR_INVALID_ARG;
    }

    path = cJSON_GetStringValue(cJSON_GetObjectItem(root, "path"));
    content = cJSON_GetStringValue(cJSON_GetObjectItem(root, "content"));
    if (cap_files_resolve_path(path, resolved_path, sizeof(resolved_path)) != ESP_OK) {
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: path must be an absolute path within an allowed directory");
        return ESP_ERR_INVALID_ARG;
    }
    if (!content) {
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: missing content");
        return ESP_ERR_INVALID_ARG;
    }

    if (!cap_files_path_is_writable(resolved_path)) {
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: read-only path: %s", resolved_path);
        return ESP_ERR_INVALID_ARG;
    }

    if (cap_files_path_is_pinned(resolved_path, false)) {
        cJSON_Delete(root);
        snprintf(output, output_size,
                 "Error: path is pinned by a queued or active attachment: %s",
                 resolved_path);
        return ESP_ERR_INVALID_STATE;
    }

    if (cap_files_path_is_manifest_protected(resolved_path, false)) {
        cJSON_Delete(root);
        snprintf(output, output_size,
                 "Error: path conflicts with the durable attachment manifest: %s",
                 resolved_path);
        return ESP_ERR_INVALID_STATE;
    }

    if (cap_files_ensure_parent_dirs(resolved_path) != ESP_OK) {
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: failed to create parent directories for %s", resolved_path);
        return ESP_FAIL;
    }

    content_len = strlen(content);
    esp_err_t err = claw_utils_file_write_atomic(resolved_path, content, content_len);
    cJSON_Delete(root);
    if (err != ESP_OK) {
        snprintf(output, output_size, "Error: write not confirmed: %s; check destination and recovery files before retrying", resolved_path);
        return err;
    }

    snprintf(output, output_size, "OK: wrote %zu bytes to %s", content_len, resolved_path);
    return ESP_OK;
}

static esp_err_t cap_files_delete_file_execute(const char *input_json,
                                               const claw_cap_call_context_t *ctx,
                                               char *output,
                                               size_t output_size)
{
    cJSON *root = NULL;
    const char *path = NULL;
    char resolved_path[256];
    struct stat st = {0};

    (void)ctx;

    root = cJSON_Parse(input_json);
    if (!root) {
        snprintf(output, output_size, "Error: invalid JSON input");
        return ESP_ERR_INVALID_ARG;
    }

    path = cJSON_GetStringValue(cJSON_GetObjectItem(root, "path"));
    if (cap_files_resolve_path(path, resolved_path, sizeof(resolved_path)) != ESP_OK) {
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: path must be an absolute path within an allowed directory");
        return ESP_ERR_INVALID_ARG;
    }

    if (stat(resolved_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: file not found: %s", resolved_path);
        return ESP_ERR_NOT_FOUND;
    }

    if (!cap_files_path_is_writable(resolved_path)) {
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: read-only path: %s", resolved_path);
        return ESP_ERR_INVALID_ARG;
    }

    if (cap_files_path_is_pinned(resolved_path, false)) {
        cJSON_Delete(root);
        snprintf(output, output_size,
                 "Error: path is pinned by a queued or active attachment: %s",
                 resolved_path);
        return ESP_ERR_INVALID_STATE;
    }

    if (cap_files_path_is_manifest_protected(resolved_path, false)) {
        cJSON_Delete(root);
        snprintf(output, output_size,
                 "Error: path conflicts with the durable attachment manifest: %s",
                 resolved_path);
        return ESP_ERR_INVALID_STATE;
    }

    if (unlink(resolved_path) != 0) {
        ESP_LOGE(TAG, "unlink %s: errno=%d", resolved_path, errno);
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: failed to delete file: %s", resolved_path);
        return ESP_FAIL;
    }

    cJSON_Delete(root);
    snprintf(output, output_size, "OK: deleted %s", resolved_path);
    return ESP_OK;
}

static esp_err_t cap_files_copy_file_execute(const char *input_json,
                                             const claw_cap_call_context_t *ctx,
                                             char *output,
                                             size_t output_size)
{
    cJSON *root = NULL;
    const char *src_path = NULL;
    const char *dst_path = NULL;
    char resolved_src_path[256];
    char resolved_dst_path[256];
    esp_err_t err;

    (void)ctx;

    root = cJSON_Parse(input_json);
    if (!root) {
        snprintf(output, output_size, "Error: invalid JSON input");
        return ESP_ERR_INVALID_ARG;
    }

    src_path = cJSON_GetStringValue(cJSON_GetObjectItem(root, "src_path"));
    dst_path = cJSON_GetStringValue(cJSON_GetObjectItem(root, "dst_path"));
    if (cap_files_resolve_path(src_path, resolved_src_path, sizeof(resolved_src_path)) != ESP_OK
        || cap_files_resolve_path(dst_path, resolved_dst_path, sizeof(resolved_dst_path)) != ESP_OK) {
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: source and destination must be absolute paths within allowed directories");
        return ESP_ERR_INVALID_ARG;
    }
    if (strcmp(resolved_src_path, resolved_dst_path) == 0) {
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: source and destination must be different");
        return ESP_ERR_INVALID_ARG;
    }

    if (!cap_files_path_is_writable(resolved_dst_path)) {
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: read-only destination: %s", resolved_dst_path);
        return ESP_ERR_INVALID_ARG;
    }

    if (cap_files_path_is_pinned(resolved_dst_path, false)) {
        cJSON_Delete(root);
        snprintf(output, output_size,
                 "Error: destination is pinned by a queued or active attachment: %s",
                 resolved_dst_path);
        return ESP_ERR_INVALID_STATE;
    }

    if (cap_files_path_is_manifest_protected(resolved_dst_path, false)) {
        cJSON_Delete(root);
        snprintf(output, output_size,
                 "Error: destination conflicts with the durable attachment manifest: %s",
                 resolved_dst_path);
        return ESP_ERR_INVALID_STATE;
    }

    err = cap_files_copy_file_internal(resolved_src_path, resolved_dst_path);
    cJSON_Delete(root);
    if (err == ESP_ERR_NOT_FOUND) {
        snprintf(output, output_size, "Error: file not found: %s", resolved_src_path);
        return err;
    }
    if (err != ESP_OK) {
        snprintf(output, output_size, "Error: copy not confirmed: %s to %s; check destination and recovery files before retrying", resolved_src_path, resolved_dst_path);
        return err;
    }

    snprintf(output, output_size, "OK: copied %s to %s", resolved_src_path, resolved_dst_path);
    return ESP_OK;
}

static esp_err_t cap_files_move_file_execute(const char *input_json,
                                             const claw_cap_call_context_t *ctx,
                                             char *output,
                                             size_t output_size)
{
    cJSON *root = NULL;
    const char *src_path = NULL;
    const char *dst_path = NULL;
    char resolved_src_path[256];
    char resolved_dst_path[256];
    struct stat st = {0};

    (void)ctx;

    root = cJSON_Parse(input_json);
    if (!root) {
        snprintf(output, output_size, "Error: invalid JSON input");
        return ESP_ERR_INVALID_ARG;
    }

    src_path = cJSON_GetStringValue(cJSON_GetObjectItem(root, "src_path"));
    dst_path = cJSON_GetStringValue(cJSON_GetObjectItem(root, "dst_path"));
    if (cap_files_resolve_path(src_path, resolved_src_path, sizeof(resolved_src_path)) != ESP_OK
        || cap_files_resolve_path(dst_path, resolved_dst_path, sizeof(resolved_dst_path)) != ESP_OK) {
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: source and destination must be absolute paths within allowed directories");
        return ESP_ERR_INVALID_ARG;
    }
    if (strcmp(resolved_src_path, resolved_dst_path) == 0) {
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: source and destination must be different");
        return ESP_ERR_INVALID_ARG;
    }

    if (stat(resolved_src_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: file not found: %s", resolved_src_path);
        return ESP_ERR_NOT_FOUND;
    }

    /* Move deletes the source, so both ends must be writable. To pull a file out
     * of a read-only root (e.g. /system), use copy_file instead. */
    if (!cap_files_path_is_writable(resolved_src_path)) {
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: read-only source: %s", resolved_src_path);
        return ESP_ERR_INVALID_ARG;
    }
    if (!cap_files_path_is_writable(resolved_dst_path)) {
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: read-only destination: %s", resolved_dst_path);
        return ESP_ERR_INVALID_ARG;
    }

    if (cap_files_path_is_pinned(resolved_src_path, false)) {
        cJSON_Delete(root);
        snprintf(output, output_size,
                 "Error: source is pinned by a queued or active attachment: %s",
                 resolved_src_path);
        return ESP_ERR_INVALID_STATE;
    }
    if (cap_files_path_is_pinned(resolved_dst_path, false)) {
        cJSON_Delete(root);
        snprintf(output, output_size,
                 "Error: destination is pinned by a queued or active attachment: %s",
                 resolved_dst_path);
        return ESP_ERR_INVALID_STATE;
    }

    if (cap_files_path_is_manifest_protected(resolved_src_path, false) ||
            cap_files_path_is_manifest_protected(resolved_dst_path, false)) {
        cJSON_Delete(root);
        snprintf(output, output_size,
                 "Error: source or destination conflicts with the durable attachment manifest: %s -> %s",
                 resolved_src_path, resolved_dst_path);
        return ESP_ERR_INVALID_STATE;
    }

    if (cap_files_ensure_parent_dirs(resolved_dst_path) != ESP_OK) {
        cJSON_Delete(root);
        snprintf(output, output_size, "Error: failed to create parent directories for %s", resolved_dst_path);
        return ESP_FAIL;
    }

    /* Both paths are in the writable DATA root. Transfer by rename, not a
     * copy+delete fallback that can lose data or delete an aliased source. */
    esp_err_t err = claw_utils_file_move_atomic(resolved_src_path, resolved_dst_path);
    cJSON_Delete(root);
    if (err != ESP_OK) {
        snprintf(output, output_size, "Error: move not confirmed: %s to %s; check source, destination and recovery files before retrying", resolved_src_path, resolved_dst_path);
        return err;
    }
    snprintf(output, output_size, "OK: moved %s to %s", resolved_src_path, resolved_dst_path);
    return ESP_OK;
}

static esp_err_t cap_files_list_dir_execute(const char *input_json,
                                            const claw_cap_call_context_t *ctx,
                                            char *output,
                                            size_t output_size)
{
    cJSON *root = NULL;
    const char *keyword = NULL;
    size_t offset = 0;
    int count = 0;

    (void)ctx;

    output[0] = '\0';
    root = cJSON_Parse(input_json);
    if (root) {
        keyword = cJSON_GetStringValue(cJSON_GetObjectItem(root, "keyword"));
    }

    /* List every configured root in turn. A writable root may not exist yet on
     * a fresh device, so create it first; read-only roots are mounted already. */
    for (size_t i = 0; i < CAP_FILES_ROOT_SPEC_COUNT; i++) {
        const char *base = claw_paths_get(s_root_specs[i].key);
        esp_err_t   err;

        if (!base) {
            continue;
        }
        if (s_root_specs[i].writable && cap_files_ensure_dir(base) != ESP_OK) {
            ESP_LOGW(TAG, "cannot open %s, skipping", base);
            continue;
        }

        err = cap_files_list_recursive(base, keyword, output, output_size, &offset, &count, 0);
        if (err == ESP_ERR_INVALID_SIZE) {
            break;  /* Output buffer is full; stop walking further roots. */
        }
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "list %s: err=0x%x, skipping", base, err);
        }
    }

    cJSON_Delete(root);

    if (count == 0) {
        snprintf(output, output_size, "(no files found)");
    }
    return ESP_OK;
}

static const claw_cap_descriptor_t s_files_descriptors[] = {
    {
        .id = "read_file",
        .name = "read_file",
        .family = "files",
        .description = "Read a text file.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"description\":\"Absolute path under an allowed directory\"}},\"required\":[\"path\"]}",
        .execute = cap_files_read_file_execute,
    },
    {
        .id = "write_file",
        .name = "write_file",
        .family = "files",
        .description = "Create or overwrite a text file",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"description\":\"Absolute path under a writable directory\"},\"content\":{\"type\":\"string\"}},\"required\":[\"path\",\"content\"]}",
        .execute = cap_files_write_file_execute,
    },
    {
        .id = "delete_file",
        .name = "delete_file",
        .family = "files",
        .description = "Delete a file.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"description\":\"Absolute path under a writable directory\"}},\"required\":[\"path\"]}",
        .execute = cap_files_delete_file_execute,
    },
    {
        .id = "copy_file",
        .name = "copy_file",
        .family = "files",
        .description = "Copy a file.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"src_path\":{\"type\":\"string\",\"description\":\"Absolute source path\"},\"dst_path\":{\"type\":\"string\",\"description\":\"Absolute destination path under a writable directory\"}},\"required\":[\"src_path\",\"dst_path\"]}",
        .execute = cap_files_copy_file_execute,
    },
    {
        .id = "move_file",
        .name = "move_file",
        .family = "files",
        .description = "Move a file within the writable DATA filesystem.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"src_path\":{\"type\":\"string\",\"description\":\"Absolute source path under a writable directory\"},\"dst_path\":{\"type\":\"string\",\"description\":\"Absolute destination path under a writable directory\"}},\"required\":[\"src_path\",\"dst_path\"]}",
        .execute = cap_files_move_file_execute,
    },
    {
        .id = "list_dir",
        .name = "list_dir",
        .family = "files",
        .description = "Recursively list files, optionally filtered by case-insensitive path keyword.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"keyword\":{\"type\":\"string\"}}}",
        .execute = cap_files_list_dir_execute,
    },
};

static const claw_cap_group_t s_files_group = {
    .group_id = "cap_files",
    .descriptors = s_files_descriptors,
    .descriptor_count = sizeof(s_files_descriptors) / sizeof(s_files_descriptors[0]),
};

esp_err_t cap_files_register_group(void)
{
    if (!cap_files_any_root_configured()) {
        ESP_LOGE(TAG, "no sandbox root configured in claw_paths");
        return ESP_ERR_INVALID_STATE;
    }
    if (claw_cap_group_exists(s_files_group.group_id)) {
        return ESP_OK;
    }

    return claw_cap_register_group(&s_files_group);
}
