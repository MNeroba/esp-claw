/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_utils_attachment_manifest.h"

#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_log.h"
#include "mbedtls/sha256.h"

#include "claw_utils_file.h"

static const char *TAG = "attachment_manifest";

#define MANIFEST_HEADER             "CLAW-ATTACH-MANIFEST/1"
#define MANIFEST_FILE_NAME          "attachment_manifest.txt"
#define MANIFEST_FULL_PATH_MAX      (CLAW_ATTACHMENT_MANIFEST_ROOT_MAX + 1U + \
                                     sizeof(MANIFEST_FILE_NAME) + 8U)
#define MANIFEST_LINE_MAX           320U
#define MANIFEST_READ_CHUNK         4096U
#define MANIFEST_QUARANTINE_TRIES   4U

/* Largest serialized form of one record. Kept next to the schema so a future
 * bound/capacity increase cannot silently produce a manifest that load()
 * rejects as oversized after a successful save(). */
#define MANIFEST_U64_DIGITS_MAX     20U
#define MANIFEST_I64_DIGITS_MAX     19U
#define MANIFEST_RECORD_MAX_BYTES ( \
    (sizeof("record\n") - 1U) + \
    (sizeof("path=") - 1U + (CLAW_ATTACHMENT_MANIFEST_PATH_MAX - 1U) + 1U) + \
    (sizeof("size=") - 1U + MANIFEST_U64_DIGITS_MAX + 1U) + \
    (sizeof("sha256=") - 1U + 64U + 1U) + \
    (sizeof("owner=") - 1U + (CLAW_ATTACHMENT_MANIFEST_OWNER_MAX - 1U) + 1U) + \
    (sizeof("owner_ref=") - 1U + (CLAW_ATTACHMENT_MANIFEST_REF_MAX - 1U) + 1U) + \
    (sizeof("message_ref=") - 1U + \
     (CLAW_ATTACHMENT_MANIFEST_MESSAGE_MAX - 1U) + 1U) + \
    (sizeof("created_at_ms=") - 1U + MANIFEST_I64_DIGITS_MAX + 1U) + \
    (sizeof("last_seen_ms=") - 1U + MANIFEST_I64_DIGITS_MAX + 1U) + \
    (sizeof("temporary=") - 1U + 1U + 1U) + \
    (sizeof("referenced=") - 1U + 1U + 1U) + \
    (sizeof("endrecord\n") - 1U))
#define MANIFEST_HEADER_MAX_BYTES ( \
    (sizeof(MANIFEST_HEADER "\n") - 1U) + \
    (sizeof("generation=") - 1U + 10U + 1U) + \
    (sizeof("records=") - 1U + 10U + 1U) + \
    (sizeof("endmanifest\n") - 1U))

_Static_assert(MANIFEST_HEADER_MAX_BYTES +
               CLAW_ATTACHMENT_MANIFEST_MAX_RECORDS * MANIFEST_RECORD_MAX_BYTES
               <= CLAW_ATTACHMENT_MANIFEST_MAX_FILE_BYTES,
               "manifest capacity must fit CONFIG/load file bound");
_Static_assert(sizeof("path=") - 1U + CLAW_ATTACHMENT_MANIFEST_PATH_MAX
               <= MANIFEST_LINE_MAX,
               "path line must fit the line reader");
_Static_assert(sizeof("message_ref=") - 1U +
               CLAW_ATTACHMENT_MANIFEST_MESSAGE_MAX <= MANIFEST_LINE_MAX,
               "message reference line must fit the line reader");

struct claw_attachment_manifest {
    char root[CLAW_ATTACHMENT_MANIFEST_ROOT_MAX];
    char path[MANIFEST_FULL_PATH_MAX];
    uint32_t generation;
    size_t count;
    bool degraded;
    /* A corrupt manifest that could not be moved aside must never be
     * overwritten by a later save. */
    bool blocked;
    claw_attachment_manifest_record_t records[CLAW_ATTACHMENT_MANIFEST_MAX_RECORDS];
};

/* Capacity/RAM budget: 48 rows of at most 448 B each and a loaded handle of at
 * most 21 KiB (measured host structure is about 20.1 KiB). */
_Static_assert(sizeof(claw_attachment_manifest_record_t) <= 448U,
               "attachment record exceeds the per-row RAM budget");
_Static_assert(sizeof(struct claw_attachment_manifest) <= 21U * 1024U,
               "loaded manifest table exceeds the RAM budget");

static void manifest_copy(char *destination, size_t destination_size, const char *source)
{
    if (!destination || destination_size == 0) return;
    if (!source) {
        destination[0] = '\0';
        return;
    }
    snprintf(destination, destination_size, "%s", source);
}

static bool manifest_path_is_safe(const char *path)
{
    if (!path || path[0] != '/' || path[1] == '\0' ||
            strlen(path) >= CLAW_ATTACHMENT_MANIFEST_PATH_MAX) {
        return false;
    }
    const char *cursor = path + 1;
    while (*cursor) {
        const char *segment = cursor;
        while (*cursor && *cursor != '/') cursor++;
        size_t length = (size_t)(cursor - segment);
        if (length == 0) return false;
        if (length == 2 && segment[0] == '.' && segment[1] == '.') return false;
        for (size_t i = 0; i < length; i++) {
            unsigned char ch = (unsigned char)segment[i];
            if (ch < 0x20 || ch == 0x7f || ch == '\\') return false;
        }
        if (*cursor == '/') {
            cursor++;
            if (*cursor == '\0') return false;
        }
    }
    return true;
}

static bool manifest_text_is_safe(const char *value, size_t max_length, bool allow_empty)
{
    if (!value) return allow_empty;
    size_t length = strlen(value);
    if (length > max_length || (!allow_empty && length == 0)) return false;
    for (size_t i = 0; i < length; i++) {
        unsigned char ch = (unsigned char)value[i];
        if (ch < 0x20 || ch == 0x7f) return false;
    }
    return true;
}

static bool manifest_owner_is_known(const char *owner)
{
    return owner && (strcmp(owner, CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM) == 0 ||
                     strcmp(owner, CLAW_ATTACHMENT_MANIFEST_OWNER_TELEGRAM) == 0);
}

static bool manifest_webim_path(const char *path)
{
    return path && strncmp(path, CLAW_ATTACHMENT_MANIFEST_WEBIM_PREFIX,
                           sizeof(CLAW_ATTACHMENT_MANIFEST_WEBIM_PREFIX) - 1) == 0;
}

static bool manifest_join_root(const char *root, const char *relative_path,
                               char *out, size_t out_size)
{
    int written;

    if (!root || !relative_path || !out || out_size == 0) return false;
    written = snprintf(out, out_size, "%s%s", root, relative_path);
    return written > 0 && (size_t)written < out_size;
}

static bool manifest_parse_u64(const char *text, uint64_t *out)
{
    char *end = NULL;
    unsigned long long value;

    if (!text || !text[0] || !out) return false;
    errno = 0;
    value = strtoull(text, &end, 10);
    if (errno != 0 || !end || *end != '\0') return false;
    *out = (uint64_t)value;
    return true;
}

static bool manifest_parse_bool(const char *text, bool *out)
{
    if (!text || !out) return false;
    if (strcmp(text, "0") == 0) {
        *out = false;
        return true;
    }
    if (strcmp(text, "1") == 0) {
        *out = true;
        return true;
    }
    return false;
}

static void manifest_hex_encode(const uint8_t *bytes, size_t length, char *out)
{
    static const char digits[] = "0123456789abcdef";

    for (size_t i = 0; i < length; i++) {
        out[i * 2] = digits[bytes[i] >> 4];
        out[i * 2 + 1] = digits[bytes[i] & 0x0f];
    }
    out[length * 2] = '\0';
}

static int manifest_hex_value(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

static bool manifest_hex_decode_sha256(const char *text, uint8_t out[32])
{
    if (!text || strlen(text) != 64 || !out) return false;
    for (size_t i = 0; i < 32; i++) {
        int high = manifest_hex_value(text[i * 2]);
        int low = manifest_hex_value(text[i * 2 + 1]);
        if (high < 0 || low < 0) return false;
        out[i] = (uint8_t)((high << 4) | low);
    }
    return true;
}

/* 1 = line read, 0 = clean EOF, -1 = I/O error or overlong line. */
static int manifest_read_line(FILE *file, char *line, size_t line_size)
{
    size_t length;

    if (!fgets(line, (int)line_size, file)) {
        return (feof(file) && !ferror(file)) ? 0 : -1;
    }
    length = strlen(line);
    if (length == 0) return -1;
    if (line[length - 1] != '\n' && !feof(file)) return -1;
    while (length > 0 && (line[length - 1] == '\n' || line[length - 1] == '\r')) {
        line[--length] = '\0';
    }
    return 1;
}

static const char *manifest_value(const char *line, const char *key)
{
    size_t key_length = strlen(key);

    if (strncmp(line, key, key_length) != 0 || line[key_length] != '=') return NULL;
    return line + key_length + 1;
}

static esp_err_t manifest_hash_file(const char *full_path, uint64_t expected_size,
                                    uint8_t out_sha256[32])
{
    unsigned char *buffer = NULL;
    mbedtls_sha256_context context;
    struct stat before = {0};
    struct stat after = {0};
    FILE *file = NULL;
    uint64_t total = 0;
    esp_err_t err = ESP_OK;

    if (!full_path || !out_sha256) return ESP_ERR_INVALID_ARG;
    if (expected_size == 0) return ESP_ERR_INVALID_SIZE;
    if (expected_size > CLAW_ATTACHMENT_MANIFEST_MAX_OBJECT_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (stat(full_path, &before) != 0) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    if (!S_ISREG(before.st_mode) || before.st_size < 0 ||
            (uint64_t)before.st_size != expected_size) {
        return ESP_ERR_INVALID_SIZE;
    }

    buffer = malloc(MANIFEST_READ_CHUNK);
    if (!buffer) return ESP_ERR_NO_MEM;
    file = fopen(full_path, "rb");
    if (!file) {
        free(buffer);
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }

    mbedtls_sha256_init(&context);
    if (mbedtls_sha256_starts(&context, 0) != 0) {
        err = ESP_FAIL;
    }
    while (err == ESP_OK) {
        size_t count = fread(buffer, 1, MANIFEST_READ_CHUNK, file);

        if (count > 0) {
            if (count > expected_size - total) {
                err = ESP_ERR_INVALID_SIZE;
                break;
            }
            total += count;
            if (mbedtls_sha256_update(&context, buffer, count) != 0) {
                err = ESP_FAIL;
                break;
            }
        }
        if (count < MANIFEST_READ_CHUNK) {
            if (ferror(file)) err = ESP_FAIL;
            break;
        }
    }
    if (err == ESP_OK && mbedtls_sha256_finish(&context, out_sha256) != 0) {
        err = ESP_FAIL;
    }
    mbedtls_sha256_free(&context);
    if (fclose(file) != 0 && err == ESP_OK) err = ESP_FAIL;
    free(buffer);
    if (err != ESP_OK) return err;

    if (stat(full_path, &after) != 0 || !S_ISREG(after.st_mode) ||
            after.st_size < 0 || (uint64_t)after.st_size != expected_size ||
            total != expected_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

/* Move a rejected manifest aside exactly once per name. Existing quarantine
 * files are never overwritten. If no free name can be used, refuse future
 * saves instead of replacing bytes that were not understood. */
static void manifest_quarantine(claw_attachment_manifest_handle_t handle)
{
    char quarantine[MANIFEST_FULL_PATH_MAX + 16U];

    for (unsigned attempt = 0; attempt < MANIFEST_QUARANTINE_TRIES; attempt++) {
        if (attempt == 0) {
            snprintf(quarantine, sizeof(quarantine), "%s.corrupt", handle->path);
        } else {
            snprintf(quarantine, sizeof(quarantine), "%s.corrupt.%u",
                     handle->path, attempt);
        }
        if (access(quarantine, F_OK) == 0) continue;
        if (rename(handle->path, quarantine) == 0) {
            ESP_LOGW(TAG, "Retained unreadable manifest as %s", quarantine);
            return;
        }
        break;
    }
    ESP_LOGE(TAG, "Cannot quarantine %s; manifest is read-only", handle->path);
    handle->blocked = true;
}

static esp_err_t manifest_parse_record(claw_attachment_manifest_handle_t handle,
                                       FILE *file, size_t index)
{
    claw_attachment_manifest_record_t record = {0};
    char line[MANIFEST_LINE_MAX];
    bool seen_path = false, seen_size = false, seen_sha = false;
    bool seen_owner = false, seen_temporary = false, seen_referenced = false;
    bool seen_owner_ref = false, seen_message_ref = false;
    bool seen_created = false, seen_last_seen = false;
    int result;

    result = manifest_read_line(file, line, sizeof(line));
    if (result != 1 || strcmp(line, "record") != 0) return ESP_FAIL;

    for (;;) {
        const char *value;

        result = manifest_read_line(file, line, sizeof(line));
        if (result != 1) return ESP_FAIL;
        if (strcmp(line, "endrecord") == 0) break;

        if ((value = manifest_value(line, "path")) != NULL) {
            if (seen_path || !manifest_path_is_safe(value)) return ESP_FAIL;
            manifest_copy(record.path, sizeof(record.path), value);
            seen_path = true;
        } else if ((value = manifest_value(line, "size")) != NULL) {
            uint64_t size;
            if (seen_size || !manifest_parse_u64(value, &size) ||
                    size == 0 || size > CLAW_ATTACHMENT_MANIFEST_MAX_OBJECT_BYTES) {
                return ESP_FAIL;
            }
            record.size = size;
            seen_size = true;
        } else if ((value = manifest_value(line, "sha256")) != NULL) {
            if (seen_sha || !manifest_hex_decode_sha256(value, record.sha256)) {
                return ESP_FAIL;
            }
            seen_sha = true;
        } else if ((value = manifest_value(line, "owner")) != NULL) {
            if (seen_owner || !manifest_text_is_safe(
                    value, CLAW_ATTACHMENT_MANIFEST_OWNER_MAX - 1, false)) {
                return ESP_FAIL;
            }
            manifest_copy(record.owner, sizeof(record.owner), value);
            seen_owner = true;
        } else if ((value = manifest_value(line, "owner_ref")) != NULL) {
            if (seen_owner_ref ||
                    !manifest_text_is_safe(value, CLAW_ATTACHMENT_MANIFEST_REF_MAX - 1, true)) {
                return ESP_FAIL;
            }
            manifest_copy(record.owner_ref, sizeof(record.owner_ref), value);
            seen_owner_ref = true;
        } else if ((value = manifest_value(line, "message_ref")) != NULL) {
            if (seen_message_ref ||
                    !manifest_text_is_safe(value, CLAW_ATTACHMENT_MANIFEST_MESSAGE_MAX - 1, true)) {
                return ESP_FAIL;
            }
            manifest_copy(record.message_ref, sizeof(record.message_ref), value);
            seen_message_ref = true;
        } else if ((value = manifest_value(line, "created_at_ms")) != NULL) {
            uint64_t timestamp;
            if (seen_created || !manifest_parse_u64(value, &timestamp) ||
                    timestamp > INT64_MAX) {
                return ESP_FAIL;
            }
            record.created_at_ms = (int64_t)timestamp;
            seen_created = true;
        } else if ((value = manifest_value(line, "last_seen_ms")) != NULL) {
            uint64_t timestamp;
            if (seen_last_seen || !manifest_parse_u64(value, &timestamp) ||
                    timestamp > INT64_MAX) {
                return ESP_FAIL;
            }
            record.last_seen_ms = (int64_t)timestamp;
            seen_last_seen = true;
        } else if ((value = manifest_value(line, "temporary")) != NULL) {
            if (seen_temporary || !manifest_parse_bool(value, &record.temporary)) {
                return ESP_FAIL;
            }
            seen_temporary = true;
        } else if ((value = manifest_value(line, "referenced")) != NULL) {
            if (seen_referenced || !manifest_parse_bool(value, &record.referenced)) {
                return ESP_FAIL;
            }
            seen_referenced = true;
        } else {
            return ESP_FAIL;
        }
    }

    if (!seen_path || !seen_size || !seen_sha || !seen_owner ||
            !seen_temporary || !seen_referenced) {
        return ESP_FAIL;
    }
    for (size_t previous = 0; previous < index; previous++) {
        if (strcmp(handle->records[previous].path, record.path) == 0) {
            /* Duplicate path records are ambiguous ownership; never guess. */
            return ESP_FAIL;
        }
    }
    handle->records[index] = record;
    return ESP_OK;
}

esp_err_t claw_attachment_manifest_create(
    const claw_attachment_manifest_config_t *config,
    claw_attachment_manifest_handle_t *out_handle)
{
    claw_attachment_manifest_handle_t handle;
    size_t root_length;
    int written;

    if (!config || !config->data_root || config->data_root[0] != '/' || !out_handle) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_handle = NULL;
    root_length = strlen(config->data_root);
    if (root_length == 0 || root_length >= sizeof(handle->root)) {
        return ESP_ERR_INVALID_SIZE;
    }
    handle = calloc(1, sizeof(*handle));
    if (!handle) return ESP_ERR_NO_MEM;

    manifest_copy(handle->root, sizeof(handle->root), config->data_root);
    /* Keep a single separator independent of the caller's trailing slash. */
    while (root_length > 1 && handle->root[root_length - 1] == '/') {
        handle->root[--root_length] = '\0';
    }
    written = snprintf(handle->path, sizeof(handle->path), "%s/%s",
                       handle->root, MANIFEST_FILE_NAME);
    if (written <= 0 || (size_t)written >= sizeof(handle->path)) {
        free(handle);
        return ESP_ERR_INVALID_SIZE;
    }
    *out_handle = handle;
    return ESP_OK;
}

void claw_attachment_manifest_delete(claw_attachment_manifest_handle_t handle)
{
    free(handle);
}

esp_err_t claw_attachment_manifest_load(claw_attachment_manifest_handle_t handle)
{
    char line[MANIFEST_LINE_MAX];
    struct stat st = {0};
    FILE *file = NULL;
    uint64_t generation = 0;
    size_t expected_count = 0;
    bool saw_generation = false;
    bool saw_records = false;
    esp_err_t err = ESP_ERR_INVALID_STATE;

    if (!handle) return ESP_ERR_INVALID_ARG;
    handle->count = 0;
    handle->generation = 0;
    handle->degraded = false;
    handle->blocked = false;

    file = fopen(handle->path, "rb");
    if (!file) {
        if (errno == ENOENT) return ESP_OK;
        handle->blocked = true;
        return ESP_FAIL;
    }
    if (fstat(fileno(file), &st) != 0 || !S_ISREG(st.st_mode) ||
            st.st_size < 0 || (uint64_t)st.st_size > CLAW_ATTACHMENT_MANIFEST_MAX_FILE_BYTES) {
        goto corrupt;
    }
    if (manifest_read_line(file, line, sizeof(line)) != 1 ||
            strcmp(line, MANIFEST_HEADER) != 0) {
        goto corrupt;
    }
    while (manifest_read_line(file, line, sizeof(line)) == 1) {
        const char *value;

        if ((value = manifest_value(line, "generation")) != NULL) {
            if (saw_generation || !manifest_parse_u64(value, &generation) ||
                    generation > UINT32_MAX) {
                goto corrupt;
            }
            saw_generation = true;
        } else if ((value = manifest_value(line, "records")) != NULL) {
            uint64_t count;
            if (saw_records || !manifest_parse_u64(value, &count) ||
                    count > CLAW_ATTACHMENT_MANIFEST_MAX_RECORDS) {
                goto corrupt;
            }
            expected_count = (size_t)count;
            saw_records = true;
            break;
        } else {
            goto corrupt;
        }
    }
    if (!saw_generation || !saw_records) goto corrupt;

    for (size_t i = 0; i < expected_count; i++) {
        if (manifest_parse_record(handle, file, i) != ESP_OK) goto corrupt;
    }
    if (manifest_read_line(file, line, sizeof(line)) != 1 ||
            strcmp(line, "endmanifest") != 0 ||
            manifest_read_line(file, line, sizeof(line)) != 0) {
        goto corrupt;
    }
    if (fclose(file) != 0) {
        handle->count = 0;
        handle->blocked = true;
        return ESP_FAIL;
    }
    handle->count = expected_count;
    handle->generation = (uint32_t)generation;
    return ESP_OK;

corrupt:
    if (file) fclose(file);
    handle->count = 0;
    handle->generation = 0;
    handle->degraded = true;
    manifest_quarantine(handle);
    ESP_LOGW(TAG, "Manifest rejected as corrupt or partial; records retained on disk");
    return err;
}

esp_err_t claw_attachment_manifest_reload(claw_attachment_manifest_handle_t handle)
{
    if (!handle) return ESP_ERR_INVALID_ARG;
    return claw_attachment_manifest_load(handle);
}

static esp_err_t manifest_write_line(claw_utils_file_txn_t txn, const char *format, ...)
{
    char line[MANIFEST_LINE_MAX];
    va_list arguments;
    int written;

    va_start(arguments, format);
    written = vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (written < 0 || (size_t)written >= sizeof(line)) {
        return ESP_ERR_INVALID_SIZE;
    }
    return claw_utils_file_txn_write(txn, line, (size_t)written);
}

esp_err_t claw_attachment_manifest_save(claw_attachment_manifest_handle_t handle)
{
    claw_utils_file_txn_t txn = NULL;
    esp_err_t err;
    uint32_t next_generation;

    if (!handle) return ESP_ERR_INVALID_ARG;
    if (handle->blocked) return ESP_ERR_INVALID_STATE;
    if (handle->count > CLAW_ATTACHMENT_MANIFEST_MAX_RECORDS) {
        return ESP_ERR_INVALID_STATE;
    }
    next_generation = handle->generation + 1;
    if (next_generation == 0) next_generation = 1;

    err = claw_utils_file_txn_begin(handle->path, &txn);
    if (err != ESP_OK) return err;

    err = manifest_write_line(txn, "%s\n", MANIFEST_HEADER);
    if (err == ESP_OK) err = manifest_write_line(txn, "generation=%" PRIu32 "\n",
                                                 next_generation);
    if (err == ESP_OK) err = manifest_write_line(txn, "records=%u\n",
                                                 (unsigned)handle->count);
    for (size_t i = 0; err == ESP_OK && i < handle->count; i++) {
        const claw_attachment_manifest_record_t *record = &handle->records[i];
        char sha256[65];

        manifest_hex_encode(record->sha256, sizeof(record->sha256), sha256);
        err = manifest_write_line(txn, "record\n");
        if (err == ESP_OK) err = manifest_write_line(txn, "path=%s\n", record->path);
        if (err == ESP_OK) err = manifest_write_line(txn, "size=%" PRIu64 "\n", record->size);
        if (err == ESP_OK) err = manifest_write_line(txn, "sha256=%s\n", sha256);
        if (err == ESP_OK) err = manifest_write_line(txn, "owner=%s\n", record->owner);
        if (err == ESP_OK) err = manifest_write_line(txn, "owner_ref=%s\n", record->owner_ref);
        if (err == ESP_OK) err = manifest_write_line(txn, "message_ref=%s\n", record->message_ref);
        if (err == ESP_OK) err = manifest_write_line(txn, "created_at_ms=%" PRId64 "\n",
                                                     record->created_at_ms);
        if (err == ESP_OK) err = manifest_write_line(txn, "last_seen_ms=%" PRId64 "\n",
                                                     record->last_seen_ms);
        if (err == ESP_OK) err = manifest_write_line(txn, "temporary=%u\n",
                                                     record->temporary ? 1U : 0U);
        if (err == ESP_OK) err = manifest_write_line(txn, "referenced=%u\n",
                                                     record->referenced ? 1U : 0U);
        if (err == ESP_OK) err = manifest_write_line(txn, "endrecord\n");
    }
    if (err == ESP_OK) err = manifest_write_line(txn, "endmanifest\n");
    if (err != ESP_OK) {
        claw_utils_file_txn_abort(txn);
        return err;
    }
    err = claw_utils_file_txn_commit(txn);
    if (err == ESP_OK) handle->generation = next_generation;
    return err;
}

static void manifest_remove_index(claw_attachment_manifest_handle_t handle,
                                  size_t index);

static int manifest_find_index(claw_attachment_manifest_handle_t handle, const char *path)
{
    for (size_t i = 0; i < handle->count; i++) {
        if (strcmp(handle->records[i].path, path) == 0) return (int)i;
    }
    return -1;
}

/* The manifest is a bounded recent window, not an unbounded archive. When the
 * table is full, release metadata only, in this order:
 *
 * 1. the oldest unreferenced temporary WebIM record: owner "webim", path under
 *    /inbox/webim/, temporary=1 and referenced=0. This is the same shape TTL
 *    cleanup is allowed to delete, so losing its metadata cannot hide an
 *    accepted file;
 * 2. otherwise the oldest accepted (non-temporary) known-owner record.
 *
 * Unknown/ambiguous owners are never evicted. Every other temporary record
 * (referenced, or not a WebIM path) is also retained. If neither tier has a
 * candidate, add() fails closed with ESP_ERR_NO_MEM. The attachment file is
 * never touched; only the durable identity is lost. */
static int manifest_find_evictable(claw_attachment_manifest_handle_t handle)
{
    int temporary = -1;
    int accepted = -1;

    for (size_t i = 0; i < handle->count; i++) {
        const claw_attachment_manifest_record_t *record = &handle->records[i];

        if (!manifest_owner_is_known(record->owner)) continue;
        if (record->temporary) {
            if (record->referenced ||
                    strcmp(record->owner, CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM) != 0 ||
                    !manifest_webim_path(record->path)) {
                continue;
            }
            if (temporary < 0 ||
                    record->last_seen_ms < handle->records[temporary].last_seen_ms) {
                temporary = (int)i;
            }
        } else if (accepted < 0 ||
                   record->last_seen_ms < handle->records[accepted].last_seen_ms) {
            accepted = (int)i;
        }
    }
    return temporary >= 0 ? temporary : accepted;
}

esp_err_t claw_attachment_manifest_add(
    claw_attachment_manifest_handle_t handle,
    const claw_attachment_manifest_record_t *record)
{
    int index;

    if (!handle || !record) return ESP_ERR_INVALID_ARG;
    if (!manifest_path_is_safe(record->path)) return ESP_ERR_INVALID_ARG;
    if (!manifest_text_is_safe(record->owner, CLAW_ATTACHMENT_MANIFEST_OWNER_MAX - 1, false)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!manifest_text_is_safe(record->owner_ref, CLAW_ATTACHMENT_MANIFEST_REF_MAX - 1, true) ||
            !manifest_text_is_safe(record->message_ref,
                                   CLAW_ATTACHMENT_MANIFEST_MESSAGE_MAX - 1, true)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (record->size == 0 ||
            record->size > CLAW_ATTACHMENT_MANIFEST_MAX_OBJECT_BYTES ||
            record->created_at_ms < 0 || record->last_seen_ms < 0) {
        return ESP_ERR_INVALID_SIZE;
    }

    index = manifest_find_index(handle, record->path);
    if (index >= 0) {
        claw_attachment_manifest_record_t *existing = &handle->records[index];

        if (existing->size != record->size ||
                memcmp(existing->sha256, record->sha256, sizeof(record->sha256)) != 0) {
            /* Never adopt replacement bytes for an already-owned path. */
            return ESP_ERR_INVALID_STATE;
        }
        if (strcmp(existing->owner, record->owner) != 0 &&
                manifest_owner_is_known(existing->owner)) {
            /* A positive owner never silently changes to another producer. */
            return ESP_ERR_INVALID_STATE;
        }
        /* A non-known (unknown/ambiguous) owner stays exactly as recorded; the
         * new reference may still be recorded so the file is not collected. */
        if (record->owner_ref[0]) {
            manifest_copy(existing->owner_ref, sizeof(existing->owner_ref), record->owner_ref);
        }
        if (record->message_ref[0]) {
            manifest_copy(existing->message_ref, sizeof(existing->message_ref),
                          record->message_ref);
        }
        existing->temporary = existing->temporary && record->temporary;
        existing->referenced = existing->referenced || record->referenced;
        if (record->last_seen_ms > existing->last_seen_ms) {
            existing->last_seen_ms = record->last_seen_ms;
        }
        return ESP_OK;
    }

    if (handle->count >= CLAW_ATTACHMENT_MANIFEST_MAX_RECORDS) {
        int evict = manifest_find_evictable(handle);

        if (evict < 0) return ESP_ERR_NO_MEM;
        ESP_LOGW(TAG, "Manifest full; releasing metadata for %s (file retained)",
                 handle->records[evict].path);
        manifest_remove_index(handle, (size_t)evict);
    }
    handle->records[handle->count] = *record;
    handle->count++;
    return ESP_OK;
}

esp_err_t claw_attachment_manifest_mark_accepted(
    claw_attachment_manifest_handle_t handle, const char *path, int64_t now_ms)
{
    int index;

    if (!handle || !path || now_ms < 0) return ESP_ERR_INVALID_ARG;
    index = manifest_find_index(handle, path);
    if (index < 0) return ESP_ERR_NOT_FOUND;
    handle->records[index].temporary = false;
    handle->records[index].referenced = true;
    handle->records[index].last_seen_ms = now_ms;
    return ESP_OK;
}

esp_err_t claw_attachment_manifest_mark_unreferenced(
    claw_attachment_manifest_handle_t handle, const char *path, int64_t now_ms)
{
    int index;

    if (!handle || !path || now_ms < 0) return ESP_ERR_INVALID_ARG;
    index = manifest_find_index(handle, path);
    if (index < 0) return ESP_ERR_NOT_FOUND;
    handle->records[index].referenced = false;
    handle->records[index].last_seen_ms = now_ms;
    return ESP_OK;
}

static void manifest_remove_index(claw_attachment_manifest_handle_t handle, size_t index)
{
    if (index >= handle->count) return;
    if (index + 1 < handle->count) {
        memmove(&handle->records[index], &handle->records[index + 1],
                (handle->count - index - 1) * sizeof(handle->records[0]));
    }
    handle->count--;
    memset(&handle->records[handle->count], 0, sizeof(handle->records[0]));
}

esp_err_t claw_attachment_manifest_remove(
    claw_attachment_manifest_handle_t handle, const char *path)
{
    int index;

    if (!handle || !path) return ESP_ERR_INVALID_ARG;
    index = manifest_find_index(handle, path);
    if (index < 0) return ESP_ERR_NOT_FOUND;
    manifest_remove_index(handle, (size_t)index);
    return ESP_OK;
}

esp_err_t claw_attachment_manifest_remove_owner_ref(
    claw_attachment_manifest_handle_t handle, const char *owner_ref)
{
    size_t index = 0;

    if (!handle || !owner_ref || !owner_ref[0]) return ESP_ERR_INVALID_ARG;
    while (index < handle->count) {
        const claw_attachment_manifest_record_t *record = &handle->records[index];

        if (manifest_owner_is_known(record->owner) &&
                strcmp(record->owner_ref, owner_ref) == 0) {
            manifest_remove_index(handle, index);
            continue;
        }
        index++;
    }
    return ESP_OK;
}

claw_attachment_manifest_status_t claw_attachment_manifest_check_record(
    const char *data_root, const claw_attachment_manifest_record_t *record)
{
    char full_path[MANIFEST_FULL_PATH_MAX + CLAW_ATTACHMENT_MANIFEST_PATH_MAX];
    struct stat st = {0};
    uint8_t sha256[32];
    esp_err_t err;

    if (!data_root || data_root[0] != '/' || !record ||
            !manifest_path_is_safe(record->path) || record->size == 0 ||
            record->size > CLAW_ATTACHMENT_MANIFEST_MAX_OBJECT_BYTES ||
            !manifest_join_root(data_root, record->path, full_path, sizeof(full_path))) {
        return CLAW_ATTACHMENT_MANIFEST_INVALID;
    }
    if (stat(full_path, &st) != 0) {
        return errno == ENOENT ? CLAW_ATTACHMENT_MANIFEST_MISSING
                               : CLAW_ATTACHMENT_MANIFEST_INVALID;
    }
    if (!S_ISREG(st.st_mode) || st.st_size < 0) {
        return CLAW_ATTACHMENT_MANIFEST_INVALID;
    }
    if ((uint64_t)st.st_size != record->size) {
        return CLAW_ATTACHMENT_MANIFEST_CHANGED;
    }
    err = manifest_hash_file(full_path, record->size, sha256);
    if (err != ESP_OK) {
        if (err == ESP_ERR_NOT_FOUND) return CLAW_ATTACHMENT_MANIFEST_MISSING;
        if (err == ESP_ERR_INVALID_SIZE) return CLAW_ATTACHMENT_MANIFEST_CHANGED;
        return CLAW_ATTACHMENT_MANIFEST_INVALID;
    }
    if (memcmp(sha256, record->sha256, sizeof(sha256)) != 0) {
        return CLAW_ATTACHMENT_MANIFEST_CHANGED;
    }
    return CLAW_ATTACHMENT_MANIFEST_OK;
}

esp_err_t claw_attachment_manifest_measure_path(
    const char *absolute_path, uint64_t *out_size, uint8_t out_sha256[32])
{
    struct stat st = {0};
    esp_err_t err;

    if (!absolute_path || absolute_path[0] != '/' || !out_size || !out_sha256) {
        return ESP_ERR_INVALID_ARG;
    }
    if (stat(absolute_path, &st) != 0) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    if (!S_ISREG(st.st_mode) || st.st_size <= 0 ||
            (uint64_t)st.st_size > CLAW_ATTACHMENT_MANIFEST_MAX_OBJECT_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    err = manifest_hash_file(absolute_path, (uint64_t)st.st_size, out_sha256);
    if (err != ESP_OK) return err;
    *out_size = (uint64_t)st.st_size;
    return ESP_OK;
}

esp_err_t claw_attachment_manifest_verify_path(
    claw_attachment_manifest_handle_t handle, const char *path,
    claw_attachment_manifest_status_t *out_status,
    claw_attachment_manifest_record_t *out_record)
{
    int index;

    if (!handle || !path || !out_status) return ESP_ERR_INVALID_ARG;
    *out_status = CLAW_ATTACHMENT_MANIFEST_NOT_TRACKED;
    index = manifest_find_index(handle, path);
    if (index < 0) return ESP_OK;
    *out_status = claw_attachment_manifest_check_record(handle->root, &handle->records[index]);
    if (out_record) *out_record = handle->records[index];
    return ESP_OK;
}

esp_err_t claw_attachment_manifest_reconcile(
    claw_attachment_manifest_handle_t handle,
    claw_attachment_manifest_reconcile_report_t *report)
{
    claw_attachment_manifest_reconcile_report_t local = {0};

    if (!handle) return ESP_ERR_INVALID_ARG;
    for (size_t i = 0; i < handle->count; i++) {
        const claw_attachment_manifest_record_t *record = &handle->records[i];
        char full_path[MANIFEST_FULL_PATH_MAX + CLAW_ATTACHMENT_MANIFEST_PATH_MAX];
        struct stat st = {0};

        local.found++;
        if (!manifest_owner_is_known(record->owner)) local.owner_unknown++;
        if (!manifest_path_is_safe(record->path) || record->size == 0 ||
                record->size > CLAW_ATTACHMENT_MANIFEST_MAX_OBJECT_BYTES ||
                !manifest_join_root(handle->root, record->path, full_path, sizeof(full_path))) {
            local.invalid++;
            continue;
        }
        if (stat(full_path, &st) != 0) {
            local.missing++;
            continue;
        }
        if (!S_ISREG(st.st_mode) || st.st_size < 0) {
            local.invalid++;
            continue;
        }
        if ((uint64_t)st.st_size != record->size) {
            local.changed++;
            continue;
        }
        local.available++;
    }
    if (report) *report = local;
    return ESP_OK;
}

esp_err_t claw_attachment_manifest_cleanup(
    claw_attachment_manifest_handle_t handle, int64_t now_ms,
    uint32_t ttl_seconds, uint32_t max_deletes, bool dry_run,
    claw_attachment_manifest_cleanup_report_t *report)
{
    claw_attachment_manifest_cleanup_report_t local = {0};
    uint64_t ttl_ms = (uint64_t)ttl_seconds * 1000ULL;
    size_t index = 0;

    if (!handle || now_ms <= 0) return ESP_ERR_INVALID_ARG;

    while (index < handle->count) {
        claw_attachment_manifest_record_t *record = &handle->records[index];
        int64_t newest = record->created_at_ms > record->last_seen_ms
                         ? record->created_at_ms : record->last_seen_ms;
        uint64_t age_ms;
        claw_attachment_manifest_status_t status;

        local.examined++;
        if (!record->temporary) {
            index++;
            continue;
        }
        if (record->referenced) {
            local.retained_referenced++;
            index++;
            continue;
        }
        if (!manifest_owner_is_known(record->owner) ||
                !manifest_webim_path(record->path)) {
            local.retained_unknown_owner++;
            index++;
            continue;
        }
        /* Missing or ambiguous age is retained, never treated as ancient. */
        if (newest <= 0 || (uint64_t)now_ms <= (uint64_t)newest) {
            index++;
            continue;
        }
        age_ms = (uint64_t)now_ms - (uint64_t)newest;
        if (age_ms < ttl_ms) {
            index++;
            continue;
        }
        local.eligible++;
        if (dry_run) {
            index++;
            continue;
        }
        if (local.deleted >= max_deletes) {
            local.limited = true;
            index++;
            continue;
        }
        status = claw_attachment_manifest_check_record(handle->root, record);
        if (status != CLAW_ATTACHMENT_MANIFEST_OK) {
            local.retained_unverified++;
            index++;
            continue;
        }

        char full_path[MANIFEST_FULL_PATH_MAX + CLAW_ATTACHMENT_MANIFEST_PATH_MAX];
        if (!manifest_join_root(handle->root, record->path, full_path, sizeof(full_path))) {
            local.errors++;
            index++;
            continue;
        }
        if (unlink(full_path) != 0) {
            if (errno == ENOENT) {
                local.retained_unverified++;
            } else {
                local.errors++;
            }
            index++;
            continue;
        }
        manifest_remove_index(handle, index);
        local.deleted++;
    }

    if (dry_run && local.eligible > max_deletes) {
        local.limited = true;
    }
    if (report) *report = local;
    if (!dry_run && local.deleted > 0) {
        esp_err_t err = claw_attachment_manifest_save(handle);
        if (err != ESP_OK) {
            if (report) report->errors++;
            return err;
        }
    }
    return ESP_OK;
}

size_t claw_attachment_manifest_count(claw_attachment_manifest_handle_t handle)
{
    return handle ? handle->count : 0;
}

const claw_attachment_manifest_record_t *claw_attachment_manifest_get(
    claw_attachment_manifest_handle_t handle, size_t index)
{
    if (!handle || index >= handle->count) return NULL;
    return &handle->records[index];
}

const claw_attachment_manifest_record_t *claw_attachment_manifest_find(
    claw_attachment_manifest_handle_t handle, const char *path)
{
    int index;

    if (!handle || !path) return NULL;
    index = manifest_find_index(handle, path);
    return index < 0 ? NULL : &handle->records[index];
}

const char *claw_attachment_manifest_file_path(
    claw_attachment_manifest_handle_t handle)
{
    return handle ? handle->path : NULL;
}

bool claw_attachment_manifest_is_degraded(
    claw_attachment_manifest_handle_t handle)
{
    return handle ? handle->degraded : true;
}
