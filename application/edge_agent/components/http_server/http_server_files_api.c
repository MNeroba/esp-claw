/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include "llm/claw_llm_reservation.h"
#include "claw_web_image_path.h"
#include "claw_utils_attachment_fence.h"
#include "claw_utils_attachment_store.h"
#include "claw_utils_file.h"
#include "claw_utils_file_pin.h"
#include "llm/media/claw_media_pipeline.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <mbedtls/sha256.h>
#include "esp_log.h"

static const char *TAG = "http_server_files_api";

/* A pinned path belongs to an accepted attachment that is queued or active.
 * Mutating it would replace or remove the exact bytes that consumer must use,
 * so the Files API returns a conflict instead. */
static bool files_mutation_conflicts(const char *full_path, bool include_descendants)
{
    return claw_utils_file_pin_check_mutation(full_path, include_descendants) ==
           ESP_ERR_INVALID_STATE;
}

static esp_err_t files_send_pinned_conflict(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_status(req, "409 Conflict");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    return httpd_resp_sendstr(req,
        "{\"error\":\"file_pinned\",\"message\":\"File is required by a queued or active attachment\"}");
}

/* A durable manifest record exists for this path, but its bytes no longer
 * match accepted identity. Report that state explicitly instead of serving a
 * silent same-path substitution as if it were the accepted image. */
static esp_err_t files_send_attachment_unavailable(httpd_req_t *req,
                                                   const char *code,
                                                   const char *message,
                                                   const char *status)
{
    cJSON *body = cJSON_CreateObject();

    if (!body) return httpd_resp_send_500(req);
    http_server_json_add_string(body, "error", code);
    http_server_json_add_string(body, "message", message);
    httpd_resp_set_status(req, status);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    return http_server_send_json_response(req, body);
}

/* A durable manifest record (or the manifest file itself) must never be
 * replaced or deleted through the Files API. The process-wide store owns the
 * manifest; when it never opened (startup failure), the pure predicate still
 * reserves the manifest self-paths from the known DATA root. */
static bool files_manifest_conflicts(const char *full_path,
                                     bool include_descendants)
{
    if (claw_attachment_store_check_mutation_absolute(full_path,
                                                      include_descendants) !=
            ESP_OK) {
        return true;
    }
    if (!claw_attachment_store_is_open()) {
        return claw_utils_attachment_fence_check_paths(
                   http_server_ctx()->storage_base_path, NULL, 0, full_path,
                   include_descendants) != CLAW_ATTACHMENT_MUTATION_ALLOWED;
    }
    return false;
}

static esp_err_t files_send_manifest_conflict(httpd_req_t *req)
{
    return files_send_attachment_unavailable(
        req, "attachment_manifest_conflict",
        "Path is protected by the durable attachment manifest (accepted attachment or manifest file)",
        "409 Conflict");
}

static int mkdir_parents(char *path, mode_t mode)
{
    if (!path || path[0] != '/') {
        return -1;
    }
    for (char *p = path + 1; *p; p++) {
        if (*p != '/') {
            continue;
        }
        *p = '\0';
        if (mkdir(path, mode) != 0 && errno != EEXIST) {
            *p = '/';
            return -1;
        }
        *p = '/';
    }
    if (mkdir(path, mode) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

#define FILES_LIST_DEFAULT_LIMIT 100
#define FILES_LIST_MAX_LIMIT 200
#define FILES_PROBLEMS_DEFAULT_LIMIT 20
#define FILES_PROBLEMS_MAX_LIMIT 50

static size_t query_size(httpd_req_t *req, const char *key, size_t fallback, size_t maximum)
{
    char value[20];
    if (http_server_query_get(req, key, value, sizeof(value)) != ESP_OK || !value[0]) {
        return fallback;
    }
    char *end = NULL;
    unsigned long parsed = strtoul(value, &end, 10);
    if (!end || *end || parsed > maximum) return maximum;
    return (size_t)parsed;
}

/** A lossy VFS name ('?'/U+FFFD) or invalid UTF-8 is never an actionable path. */
static bool file_name_is_valid(const char *name, bool *lossy_out)
{
    bool lossy = strchr(name, '?') != NULL ||
                 strstr(name, "\xef\xbf\xbd") != NULL;
    if (lossy_out) *lossy_out = lossy;
    return http_server_utf8_is_valid(name) && !lossy;
}

static void add_stat_fields(cJSON *item, const char *storage_root, const char *raw_name)
{
    if (!storage_root || !storage_root[0] || !raw_name) return;
    char raw_full[HTTP_SERVER_PATH_MAX];
    int n = snprintf(raw_full, sizeof(raw_full), "%s/%s", storage_root, raw_name);
    if (n <= 0 || (size_t)n >= sizeof(raw_full)) return;
    struct stat raw_st = {0};
    int stat_rc = stat(raw_full, &raw_st);
    cJSON_AddBoolToObject(item, "stat_ok", stat_rc == 0);
    cJSON_AddNumberToObject(item, "stat_errno", stat_rc == 0 ? 0 : errno);
    if (stat_rc == 0) {
        cJSON_AddBoolToObject(item, "stat_is_dir", S_ISDIR(raw_st.st_mode));
        cJSON_AddNumberToObject(item, "stat_size", (double)raw_st.st_size);
    }
}

/* Hash a regular file for the opt-in export listing. The 4 KiB buffer keeps
 * RAM flat; the caller's remaining byte budget bounds total work. Failure is
 * reported instead of publishing an unverified entry as verified. */
static bool files_sha256_file(const char *full_path, size_t max_bytes,
                              char out_hex[65])
{
    unsigned char buffer[4096];
    unsigned char digest[32];
    mbedtls_sha256_context ctx;
    FILE *file = fopen(full_path, "rb");
    size_t total = 0;
    bool ok = false;

    if (!file) return false;
    mbedtls_sha256_init(&ctx);
    if (mbedtls_sha256_starts(&ctx, 0) != 0) goto done;
    for (;;) {
        size_t got = fread(buffer, 1, sizeof(buffer), file);
        if (got > 0) {
            /* A file can grow between stat() and this read. Check both sides
             * explicitly so max_bytes - got cannot underflow. */
            if (got > max_bytes || total > max_bytes - got) goto done;
            total += got;
            if (mbedtls_sha256_update(&ctx, buffer, got) != 0) goto done;
        }
        if (got < sizeof(buffer)) {
            if (ferror(file)) goto done;
            break;
        }
    }
    if (mbedtls_sha256_finish(&ctx, digest) != 0) goto done;
    for (size_t i = 0; i < sizeof(digest); i++) {
        snprintf(out_hex + i * 2, 3, "%02x", digest[i]);
    }
    ok = true;
done:
    mbedtls_sha256_free(&ctx);
    fclose(file);
    return ok;
}

/* Weak identity is enough for the folder-export change detector. It is not a
 * content hash: same-size same-second replacement is not distinguishable. */
static void files_add_listing_identity(cJSON *item, const struct stat *st)
{
    char etag[48];

    cJSON_AddNumberToObject(item, "mtime", (double)st->st_mtime);
    snprintf(etag, sizeof(etag), "W/\"%llx-%llx\"",
             (unsigned long long)st->st_size,
             (unsigned long long)st->st_mtime);
    http_server_json_add_string(item, "etag", etag);
}

static void files_set_download_validators(httpd_req_t *req, const struct stat *st)
{
    char etag[48];
    char date[48];
    struct tm tm_utc;

    snprintf(etag, sizeof(etag), "W/\"%llx-%llx\"",
             (unsigned long long)st->st_size,
             (unsigned long long)st->st_mtime);
    httpd_resp_set_hdr(req, "ETag", etag);
    if (gmtime_r(&st->st_mtime, &tm_utc) &&
            strftime(date, sizeof(date), "%a, %d %b %Y %H:%M:%S GMT", &tm_utc) > 0) {
        httpd_resp_set_hdr(req, "Last-Modified", date);
    }
}

static cJSON *invalid_entry_json(const char *name, bool lossy, const char *storage_root)
{
    cJSON *item = cJSON_CreateObject();
    if (!item) return NULL;
    http_server_json_add_string(item, "name", "");
    http_server_json_add_string(item, "path", "");
    cJSON_AddBoolToObject(item, "is_dir", false);
    cJSON_AddNumberToObject(item, "size", 0);
    cJSON_AddBoolToObject(item, "accessible", false);
    cJSON_AddBoolToObject(item, "invalid_name", true);
    cJSON_AddBoolToObject(item, "encoding_lossy", lossy);
    cJSON_AddStringToObject(item, "error", lossy ? "unrepresentable_name" : "invalid_name");
    size_t name_len = strlen(name);
    char *hex = malloc(name_len * 3 + 1);
    if (hex) {
        size_t pos = 0;
        for (size_t i = 0; i < name_len; i++) {
            pos += (size_t)snprintf(hex + pos, name_len * 3 + 1 - pos,
                                    i ? " %02x" : "%02x", (unsigned char)name[i]);
        }
        http_server_json_add_string(item, "name_hex", hex);
        free(hex);
    }
    add_stat_fields(item, storage_root, name);
    return item;
}

static esp_err_t files_list_handler_impl(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    char relative_path[HTTP_SERVER_PATH_MAX] = "/";
    if (http_server_query_get(req, "path", relative_path, sizeof(relative_path)) != ESP_OK) {
        strlcpy(relative_path, "/", sizeof(relative_path));
    }
    size_t offset = query_size(req, "offset", 0, SIZE_MAX);
    size_t limit = query_size(req, "limit", FILES_LIST_DEFAULT_LIMIT, FILES_LIST_MAX_LIMIT);
    if (limit == 0) limit = 1;
    char hash_value[8] = "";
    bool include_hash =
        http_server_query_get(req, "hash", hash_value, sizeof(hash_value)) == ESP_OK &&
        strcmp(hash_value, "1") == 0;
    size_t hash_budget = 8U * 1024U * 1024U;
    bool hash_complete = true;

    char full_path[HTTP_SERVER_PATH_MAX];
    if (http_server_resolve_storage_path(relative_path, full_path, sizeof(full_path)) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid path");
    }
    DIR *dir = opendir(full_path);
    if (!dir) {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Directory not found");
    }

    char storage_root[HTTP_SERVER_PATH_MAX] = "";
    (void)http_server_resolve_storage_path("/", storage_root, sizeof(storage_root));
    cJSON *root = cJSON_CreateObject();
    cJSON *entries = cJSON_CreateArray();
    if (!root || !entries) {
        closedir(dir);
        cJSON_Delete(root);
        cJSON_Delete(entries);
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }

    size_t total = 0;
    size_t page_count = 0;
    size_t invalid_count = 0;
    size_t inaccessible_count = 0;
    struct dirent *entry = NULL;
    for (;;) {
        errno = 0;
        entry = readdir(dir);
        if (!entry) {
            if (errno != 0) {
                ESP_LOGW(TAG, "Directory enumeration failed for %s: %s",
                         relative_path, strerror(errno));
                closedir(dir);
                cJSON_Delete(root);
                cJSON_Delete(entries);
                return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                           "Directory enumeration failed");
            }
            break;
        }
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        bool lossy = false;
        if (!file_name_is_valid(entry->d_name, &lossy)) {
            invalid_count++;
            continue;
        }
        char child_relative[HTTP_SERVER_PATH_MAX];
        char child_full[HTTP_SERVER_PATH_MAX];
        if (!http_server_build_child_relative_path(relative_path, entry->d_name,
                                                   child_relative, sizeof(child_relative)) ||
                http_server_resolve_storage_path(child_relative, child_full,
                                                 sizeof(child_full)) != ESP_OK) {
            inaccessible_count++;
            continue;
        }
        struct stat st = {0};
        if (stat(child_full, &st) != 0) {
            inaccessible_count++;
            continue;
        }
        total++;
        if (total <= offset || page_count >= limit) continue;

        cJSON *item = cJSON_CreateObject();
        if (!item) {
            closedir(dir);
            cJSON_Delete(root);
            cJSON_Delete(entries);
            httpd_resp_send_500(req);
            return ESP_ERR_NO_MEM;
        }
        http_server_json_add_string(item, "name", entry->d_name);
        http_server_json_add_string(item, "path", child_relative);
        cJSON_AddBoolToObject(item, "is_dir", S_ISDIR(st.st_mode));
        cJSON_AddNumberToObject(item, "size", (double)st.st_size);
        files_add_listing_identity(item, &st);
        if (include_hash && S_ISREG(st.st_mode) && st.st_size >= 0 &&
                (uint64_t)st.st_size <= hash_budget) {
            char digest[65];
            if (!files_sha256_file(child_full, (size_t)st.st_size, digest)) {
                cJSON_Delete(item);
                closedir(dir);
                cJSON_Delete(root);
                cJSON_Delete(entries);
                return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                           "Failed to hash file for export");
            }
            hash_budget -= (size_t)st.st_size;
            http_server_json_add_string(item, "sha256", digest);
        } else if (include_hash && S_ISREG(st.st_mode)) {
            /* Never claim a verified inventory when a file could not be
             * hashed within the bounded budget. */
            hash_complete = false;
        }
        cJSON_AddBoolToObject(item, "accessible", true);
        cJSON_AddBoolToObject(item, "invalid_name", false);
        cJSON_AddItemToArray(entries, item);
        page_count++;
    }
    if (closedir(dir) != 0) {
        ESP_LOGW(TAG, "Directory close failed for %s: %s", relative_path, strerror(errno));
        cJSON_Delete(root);
        cJSON_Delete(entries);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Directory close failed");
    }
    if (invalid_count || inaccessible_count) {
        ESP_LOGW(TAG, "%u invalid filename(s), %u inaccessible entry/entries in %s",
                 (unsigned)invalid_count, (unsigned)inaccessible_count, relative_path);
    }
    http_server_json_add_string(root, "path", relative_path);
    cJSON_AddNumberToObject(root, "offset", (double)offset);
    cJSON_AddNumberToObject(root, "limit", (double)limit);
    cJSON_AddNumberToObject(root, "total", (double)total);
    cJSON_AddBoolToObject(root, "has_more", offset + page_count < total);
    cJSON_AddBoolToObject(root, "hash_complete", hash_complete);
    cJSON_AddNumberToObject(root, "invalid_count", (double)invalid_count);
    cJSON_AddNumberToObject(root, "inaccessible_count", (double)inaccessible_count);
    if (invalid_count || inaccessible_count) {
        cJSON *problem = cJSON_CreateObject();
        if (problem) {
            cJSON_AddNumberToObject(problem, "invalid_count", (double)invalid_count);
            cJSON_AddNumberToObject(problem, "inaccessible_count", (double)inaccessible_count);
            http_server_json_add_string(problem, "detail", "/api/files/problems");
            cJSON_AddItemToObject(root, "problem", problem);
        }
    }
    cJSON_AddItemToObject(root, "entries", entries);
    return http_server_send_json_response(req, root);
}

static esp_err_t files_problems_handler_impl(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    char relative_path[HTTP_SERVER_PATH_MAX] = "/";
    if (http_server_query_get(req, "path", relative_path, sizeof(relative_path)) != ESP_OK) {
        strlcpy(relative_path, "/", sizeof(relative_path));
    }
    size_t offset = query_size(req, "offset", 0, SIZE_MAX);
    size_t limit = query_size(req, "limit", FILES_PROBLEMS_DEFAULT_LIMIT,
                              FILES_PROBLEMS_MAX_LIMIT);
    if (limit == 0) limit = 1;
    char full_path[HTTP_SERVER_PATH_MAX];
    if (http_server_resolve_storage_path(relative_path, full_path, sizeof(full_path)) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid path");
    }
    DIR *dir = opendir(full_path);
    if (!dir) return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Directory not found");

    char storage_root[HTTP_SERVER_PATH_MAX] = "";
    (void)http_server_resolve_storage_path("/", storage_root, sizeof(storage_root));
    cJSON *root = cJSON_CreateObject();
    cJSON *entries = cJSON_CreateArray();
    if (!root || !entries) {
        closedir(dir);
        cJSON_Delete(root);
        cJSON_Delete(entries);
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    size_t total = 0;
    size_t page_count = 0;
    struct dirent *entry = NULL;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        bool lossy = false;
        if (!file_name_is_valid(entry->d_name, &lossy)) {
            total++;
            if (total <= offset || page_count >= limit) continue;
            cJSON *item = invalid_entry_json(entry->d_name, lossy, storage_root);
            if (item) { cJSON_AddItemToArray(entries, item); page_count++; }
            continue;
        }
        char child_relative[HTTP_SERVER_PATH_MAX];
        char child_full[HTTP_SERVER_PATH_MAX];
        if (!http_server_build_child_relative_path(relative_path, entry->d_name,
                                                   child_relative, sizeof(child_relative)) ||
                http_server_resolve_storage_path(child_relative, child_full,
                                                 sizeof(child_full)) != ESP_OK) {
            total++;
            continue;
        }
        struct stat st = {0};
        if (stat(child_full, &st) != 0) {
            total++;
            if (total <= offset || page_count >= limit) continue;
            cJSON *item = cJSON_CreateObject();
            if (item) {
                http_server_json_add_string(item, "name", entry->d_name);
                http_server_json_add_string(item, "path", "");
                cJSON_AddBoolToObject(item, "is_dir", false);
                cJSON_AddNumberToObject(item, "size", 0);
                cJSON_AddBoolToObject(item, "accessible", false);
                cJSON_AddBoolToObject(item, "invalid_name", false);
                cJSON_AddStringToObject(item, "error", "stat_failed");
                add_stat_fields(item, storage_root, entry->d_name);
                cJSON_AddItemToArray(entries, item);
                page_count++;
            }
        }
    }
    closedir(dir);
    http_server_json_add_string(root, "path", relative_path);
    cJSON_AddNumberToObject(root, "offset", (double)offset);
    cJSON_AddNumberToObject(root, "limit", (double)limit);
    cJSON_AddNumberToObject(root, "total", (double)total);
    cJSON_AddBoolToObject(root, "has_more", offset + page_count < total);
    cJSON_AddItemToObject(root, "entries", entries);
    return http_server_send_json_response(req, root);
}

static esp_err_t file_download_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    char relative_path[HTTP_SERVER_PATH_MAX];
    strlcpy(relative_path, req->uri + strlen("/files"), sizeof(relative_path));
    http_server_url_decode_path_inplace(relative_path);
    if (!http_server_path_is_safe(relative_path)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid path");
    }

    char full_path[HTTP_SERVER_PATH_MAX];
    if (http_server_resolve_storage_path(relative_path, full_path, sizeof(full_path)) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid path");
    }

    /* Revalidate accepted attachment identity on every read, especially after
     * reboot or a history reload. Untracked legacy paths keep the old behavior;
     * tracked paths fail explicitly when the file is missing or changed. */
    http_attachment_read_t attachment_state =
        http_server_attachment_verify_read(relative_path);
    if (attachment_state == HTTP_ATTACHMENT_READ_MISSING) {
        return files_send_attachment_unavailable(
            req, "attachment_unavailable", "Attachment is no longer available",
            "404 Not Found");
    }
    if (attachment_state == HTTP_ATTACHMENT_READ_CHANGED) {
        return files_send_attachment_unavailable(
            req, "attachment_identity_changed",
            "Attachment changed since it was accepted; upload it again",
            "409 Conflict");
    }
    if (attachment_state == HTTP_ATTACHMENT_READ_INVALID) {
        return files_send_attachment_unavailable(
            req, "attachment_identity_invalid",
            "Attachment identity cannot be verified", "409 Conflict");
    }

    struct stat st = {0};
    if (stat(full_path, &st) != 0 || S_ISDIR(st.st_mode)) {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "File not found");
    }

    FILE *file = fopen(full_path, "rb");
    if (!file) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to open file");
    }

    char *scratch = http_server_alloc_scratch_buffer();
    if (!scratch) {
        fclose(file);
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }

    /* Display only validated raster images inline, never uploaded HTML. */
    const char *mime = claw_web_image_relative_path_valid(relative_path) &&
                       st.st_size > 0 && (uint64_t)st.st_size <= CLAW_WEB_IMAGE_MAX_BYTES
                       ? claw_media_local_image_mime(full_path) : NULL;
    httpd_resp_set_type(req, mime ? mime : "application/octet-stream");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    files_set_download_validators(req, &st);
    while (!feof(file)) {
        size_t read_bytes = fread(scratch, 1, HTTP_SERVER_SCRATCH_SIZE, file);
        if (read_bytes == 0) {
            /* fread returned 0: either clean EOF or a hard read error, which
             * also leaves feof() false and would otherwise spin forever and pin
             * this worker plus its scratch buffer. On a genuine read error,
             * leave the chunked stream unterminated and return ESP_FAIL so the
             * server aborts the connection: the client then sees a broken
             * transfer instead of a cleanly finished but silently truncated
             * file. (Headers may already be on the wire; aborting is still the
             * most honest signal we can give.) Clean EOF just ends the loop. */
            if (ferror(file)) {
                free(scratch);
                fclose(file);
                return ESP_FAIL;
            }
            break;
        }
        if (httpd_resp_send_chunk(req, scratch, read_bytes) != ESP_OK) {
            free(scratch);
            fclose(file);
            return ESP_FAIL;
        }
    }

    free(scratch);
    fclose(file);
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t files_upload_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    char relative_path[HTTP_SERVER_PATH_MAX] = {0};
    if (http_server_query_get(req, "path", relative_path, sizeof(relative_path)) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing path");
    }
    if (req->content_len > HTTP_SERVER_UPLOAD_MAX_SIZE) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid upload size");
    }

    char full_path[HTTP_SERVER_PATH_MAX];
    if (http_server_resolve_storage_path(relative_path, full_path, sizeof(full_path)) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid path");
    }
    if (files_manifest_conflicts(full_path, false)) {
        return files_send_manifest_conflict(req);
    }
    if (files_mutation_conflicts(full_path, false)) {
        return files_send_pinned_conflict(req);
    }

    char parent_path[HTTP_SERVER_PATH_MAX];
    strlcpy(parent_path, full_path, sizeof(parent_path));
    char *slash = strrchr(parent_path, '/');
    if (!slash || slash == parent_path) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid path");
    }
    *slash = '\0';

    struct stat st = {0};
    if (stat(parent_path, &st) != 0 || !S_ISDIR(st.st_mode)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Parent directory not found");
    }

    /* Reserve the bounded receive buffer before creating the stage. */
    char *scratch = NULL;
    if (req->content_len > 0) {
        scratch = http_server_alloc_scratch_buffer();
        if (!scratch) {
            ESP_LOGE(TAG, "Failed to allocate upload buffer for %s", full_path);
            httpd_resp_send_500(req);
            return ESP_ERR_NO_MEM;
        }
    }

    claw_utils_file_txn_t txn = NULL;
    esp_err_t err = claw_utils_file_txn_begin(full_path, &txn);
    if (err != ESP_OK) {
        free(scratch);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                  "Cannot stage upload; check destination and recovery files");
    }

    ESP_LOGI(TAG, "Uploading %zu bytes to %s", req->content_len, full_path);
    size_t remaining = req->content_len;
    while (remaining > 0) {
        size_t chunk = remaining > HTTP_SERVER_SCRATCH_SIZE ? HTTP_SERVER_SCRATCH_SIZE : remaining;
        int received = httpd_req_recv(req, scratch, chunk);
        if (received <= 0 || (size_t)received > chunk) {
            ESP_LOGE(TAG, "Receive failed for %s: error=%d", full_path, received);
            err = ESP_FAIL;
            break;
        }
        err = claw_utils_file_txn_write(txn, scratch, (size_t)received);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Stage write failed for %s", full_path);
            break;
        }
        remaining -= (size_t)received;
    }

    free(scratch);
    if (err != ESP_OK) {
        claw_utils_file_txn_abort(txn);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Upload failed");
    }
    /* The accepted consumer may have pinned this path while the upload was in
     * flight; abort before publication rather than replace pinned bytes. The
     * durable record is re-checked for the same reason. */
    if (files_manifest_conflicts(full_path, false)) {
        claw_utils_file_txn_abort(txn);
        return files_send_manifest_conflict(req);
    }
    if (files_mutation_conflicts(full_path, false)) {
        claw_utils_file_txn_abort(txn);
        return files_send_pinned_conflict(req);
    }
    err = claw_utils_file_txn_commit(txn);
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                  "Upload publication failed; check destination and recovery files before retrying");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static int rmdir_recursive(const char *path)
{
    DIR *dir = opendir(path);
    if (!dir) return -1;

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char child[HTTP_SERVER_PATH_MAX];
        strlcpy(child, path, sizeof(child));
        strlcat(child, "/", sizeof(child));
        strlcat(child, entry->d_name, sizeof(child));

        struct stat st = {0};
        if (stat(child, &st) != 0) { closedir(dir); return -1; }

        int rc = S_ISDIR(st.st_mode) ? rmdir_recursive(child) : unlink(child);
        if (rc != 0) { closedir(dir); return -1; }
    }
    closedir(dir);
    return rmdir(path);
}

static esp_err_t files_delete_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    char relative_path[HTTP_SERVER_PATH_MAX] = {0};
    if (http_server_query_get(req, "path", relative_path, sizeof(relative_path)) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing path");
    }

    char recursive_str[8] = {0};
    http_server_query_get(req, "recursive", recursive_str, sizeof(recursive_str));
    bool recursive = (strcmp(recursive_str, "1") == 0 || strcmp(recursive_str, "true") == 0);

    char full_path[HTTP_SERVER_PATH_MAX];
    if (http_server_resolve_storage_path(relative_path, full_path, sizeof(full_path)) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid path");
    }

    /* Check durable identity before stat/unlink: a tracked path conflicts even
     * when its bytes are currently missing, and a recursive delete must also
     * conflict when any tracked file lives below the target. */
    if (files_manifest_conflicts(full_path, true)) {
        return files_send_manifest_conflict(req);
    }

    struct stat st = {0};
    if (stat(full_path, &st) != 0) {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Path not found");
    }
    /* A recursive directory delete must also conflict when any pinned file
     * lives below the target. */
    if (files_mutation_conflicts(full_path, true)) {
        return files_send_pinned_conflict(req);
    }

    if (S_ISDIR(st.st_mode)) {
        if (recursive) {
            if (rmdir_recursive(full_path) != 0) {
                return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Recursive delete failed");
            }
        } else {
            DIR *check_dir = opendir(full_path);
            if (check_dir) {
                bool has_children = false;
                struct dirent *de;
                while ((de = readdir(check_dir)) != NULL) {
                    if (strcmp(de->d_name, ".") != 0 && strcmp(de->d_name, "..") != 0) {
                        has_children = true;
                        break;
                    }
                }
                closedir(check_dir);
                if (has_children) {
                    httpd_resp_set_type(req, "application/json");
                    httpd_resp_set_status(req, "409 Conflict");
                    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
                    return httpd_resp_sendstr(req, "{\"error\":\"directory_not_empty\",\"message\":\"Directory is not empty. Use recursive delete to remove all contents.\"}");
                }
            }
            if (rmdir(full_path) != 0) {
                return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Delete failed");
            }
        }
    } else {
        if (unlink(full_path) != 0) {
            return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Delete failed");
        }
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t files_mkdir_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    cJSON *root = NULL;
    if (http_server_parse_json_body(req, &root) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON body");
    }

    cJSON *path_item = cJSON_GetObjectItemCaseSensitive(root, "path");
    if (!cJSON_IsString(path_item) || !http_server_path_is_safe(path_item->valuestring)) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid path");
    }

    cJSON *rec_item = cJSON_GetObjectItemCaseSensitive(root, "recursive");
    const bool mk_recursive = cJSON_IsBool(rec_item) && cJSON_IsTrue(rec_item);

    char full_path[HTTP_SERVER_PATH_MAX];
    esp_err_t err = http_server_resolve_storage_path(path_item->valuestring, full_path, sizeof(full_path));
    cJSON_Delete(root);
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid path");
    }
    if (files_manifest_conflicts(full_path, false)) {
        return files_send_manifest_conflict(req);
    }

    if (mk_recursive) {
        char mkdir_buf[HTTP_SERVER_PATH_MAX];
        strlcpy(mkdir_buf, full_path, sizeof(mkdir_buf));
        if (mkdir_parents(mkdir_buf, 0775) != 0) {
            return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to create directory");
        }
    } else if (mkdir(full_path, 0775) != 0 && errno != EEXIST) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to create directory");
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}


static esp_err_t files_heavy_guard(httpd_req_t *req,
                                   esp_err_t (*impl)(httpd_req_t *))
{
    if (claw_llm_heavy_acquire(0) != ESP_OK) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req,
            "{\"error\":\"busy\",\"message\":\"A memory-heavy operation is active\"}");
    }
    esp_err_t err = impl(req);
    claw_llm_heavy_release();
    return err;
}

static esp_err_t files_list_handler(httpd_req_t *req)
{
    return files_heavy_guard(req, files_list_handler_impl);
}

static esp_err_t files_problems_handler(httpd_req_t *req)
{
    return files_heavy_guard(req, files_problems_handler_impl);
}

esp_err_t http_server_register_files_routes(httpd_handle_t server)
{
    const httpd_uri_t handlers[] = {
        { .uri = "/api/files", .method = HTTP_GET, .handler = files_list_handler },
        { .uri = "/api/files/problems", .method = HTTP_GET, .handler = files_problems_handler },
        { .uri = "/api/files", .method = HTTP_DELETE, .handler = files_delete_handler },
        { .uri = "/api/files/upload", .method = HTTP_POST, .handler = files_upload_handler },
        { .uri = "/api/files/mkdir", .method = HTTP_POST, .handler = files_mkdir_handler },
        { .uri = "/files/*", .method = HTTP_GET, .handler = file_download_handler },
    };

    for (size_t i = 0; i < sizeof(handlers) / sizeof(handlers[0]); ++i) {
        esp_err_t err = httpd_register_uri_handler(server, &handlers[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
