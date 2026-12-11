/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_utils_attachment_store.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mbedtls/sha256.h"

static const char *TAG = "attachment_store";

/* The fence is a pure predicate over a caller-owned pointer list. Keep the
 * stack snapshot small while still checking every manifest record: the full
 * 48-record table is evaluated in bounded chunks. */
#define STORE_FENCE_PATHS_PER_CALL 16U

_Static_assert(STORE_FENCE_PATHS_PER_CALL <= CLAW_UTILS_ATTACHMENT_FENCE_MAX_PATHS,
               "mutation-fence chunk exceeds the per-call path bound");

typedef struct {
    SemaphoreHandle_t lock;
    claw_attachment_manifest_handle_t manifest;
    char root[CLAW_ATTACHMENT_MANIFEST_ROOT_MAX];
} attachment_store_t;

static attachment_store_t s_store;

static esp_err_t store_lock_create(void)
{
    if (s_store.lock) return ESP_OK;
    s_store.lock = xSemaphoreCreateRecursiveMutex();
    return s_store.lock ? ESP_OK : ESP_ERR_NO_MEM;
}

static void store_lock(void)
{
    if (s_store.lock) {
        (void)xSemaphoreTakeRecursive(s_store.lock, portMAX_DELAY);
    }
}

static void store_unlock(void)
{
    if (s_store.lock) {
        (void)xSemaphoreGiveRecursive(s_store.lock);
    }
}

static bool store_normalize_root(char *out, size_t out_size, const char *root)
{
    size_t length;

    if (!out || out_size == 0 || !root || root[0] != '/') return false;
    length = strlen(root);
    if (length == 0 || length >= out_size) return false;
    memcpy(out, root, length + 1);
    while (length > 1 && out[length - 1] == '/') {
        out[--length] = '\0';
    }
    return true;
}

/* Caller holds the store lock. */
static bool store_absolute_to_relative_locked(const char *absolute_path,
                                              char *out, size_t out_size)
{
    size_t root_length = strlen(s_store.root);
    const char *relative;

    if (!absolute_path || !s_store.root[0] ||
            strncmp(absolute_path, s_store.root, root_length) != 0) {
        return false;
    }
    relative = absolute_path + root_length;
    if (relative[0] != '/' || relative[1] == '\0') return false;
    if (strlen(relative) >= out_size ||
            strlen(relative) >= CLAW_ATTACHMENT_MANIFEST_PATH_MAX) {
        return false;
    }
    memcpy(out, relative, strlen(relative) + 1);
    return true;
}

/* Caller holds the store lock. */
static bool store_lookup_locked(const char *relative_path,
                                claw_attachment_manifest_record_t *out_record,
                                char *out_root, size_t out_root_size)
{
    const claw_attachment_manifest_record_t *record;

    if (!s_store.manifest || !relative_path) return false;
    record = claw_attachment_manifest_find(s_store.manifest, relative_path);
    if (!record) return false;
    if (out_record) *out_record = *record;
    if (out_root && out_root_size) {
        snprintf(out_root, out_root_size, "%s", s_store.root);
    }
    return true;
}

static esp_err_t store_sha256(const void *bytes, size_t size, uint8_t out[32])
{
    mbedtls_sha256_context context;
    int rc;

    if (!out || (!bytes && size)) return ESP_ERR_INVALID_ARG;
    mbedtls_sha256_init(&context);
    rc = mbedtls_sha256_starts(&context, 0);
    if (rc == 0 && size) rc = mbedtls_sha256_update(&context, bytes, size);
    if (rc == 0) rc = mbedtls_sha256_finish(&context, out);
    mbedtls_sha256_free(&context);
    return rc == 0 ? ESP_OK : ESP_FAIL;
}

static void store_record_init(claw_attachment_manifest_record_t *record,
                              const char *relative_path,
                              const claw_utils_file_identity_t *identity,
                              const char *owner, const char *owner_ref,
                              const char *message_ref, bool temporary,
                              bool referenced, int64_t now_ms)
{
    memset(record, 0, sizeof(*record));
    snprintf(record->path, sizeof(record->path), "%s", relative_path);
    record->size = identity->size;
    memcpy(record->sha256, identity->sha256, sizeof(record->sha256));
    snprintf(record->owner, sizeof(record->owner), "%s", owner);
    snprintf(record->owner_ref, sizeof(record->owner_ref), "%s",
             owner_ref ? owner_ref : "");
    snprintf(record->message_ref, sizeof(record->message_ref), "%s",
             message_ref ? message_ref : "");
    record->created_at_ms = now_ms;
    record->last_seen_ms = now_ms;
    record->temporary = temporary;
    record->referenced = referenced;
}

esp_err_t claw_attachment_store_open(const char *data_root)
{
    claw_attachment_manifest_config_t config;
    claw_attachment_manifest_handle_t manifest = NULL;
    esp_err_t err;

    if (!data_root || data_root[0] != '/') return ESP_ERR_INVALID_ARG;
    err = store_lock_create();
    if (err != ESP_OK) return err;

    store_lock();
    if (s_store.manifest) {
        store_unlock();
        return ESP_OK;
    }
    if (!store_normalize_root(s_store.root, sizeof(s_store.root), data_root)) {
        store_unlock();
        return ESP_ERR_INVALID_SIZE;
    }
    config.data_root = s_store.root;
    err = claw_attachment_manifest_create(&config, &manifest);
    if (err != ESP_OK) {
        s_store.root[0] = '\0';
        store_unlock();
        return err;
    }
    s_store.manifest = manifest;
    err = claw_attachment_manifest_load(manifest);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Attachment manifest loaded with an error: %s",
                 esp_err_to_name(err));
    }
    store_unlock();
    return err;
}

void claw_attachment_store_close(void)
{
    if (!s_store.lock) return;
    store_lock();
    if (s_store.manifest) {
        claw_attachment_manifest_delete(s_store.manifest);
        s_store.manifest = NULL;
    }
    s_store.root[0] = '\0';
    store_unlock();
}

bool claw_attachment_store_is_open(void)
{
    bool open;

    if (!s_store.lock) return false;
    store_lock();
    open = s_store.manifest != NULL;
    store_unlock();
    return open;
}

esp_err_t claw_attachment_store_verify_bytes_absolute(
    const char *absolute_path, const void *bytes, size_t size,
    claw_attachment_manifest_status_t *out_status)
{
    claw_attachment_manifest_record_t record = {0};
    char relative[CLAW_ATTACHMENT_MANIFEST_PATH_MAX];
    uint8_t digest[32];
    bool found;
    esp_err_t err;

    if (!absolute_path || !out_status || (!bytes && size)) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_status = CLAW_ATTACHMENT_MANIFEST_NOT_TRACKED;
    if (!s_store.lock) return ESP_OK;

    store_lock();
    found = store_absolute_to_relative_locked(absolute_path, relative,
                                              sizeof(relative)) &&
            store_lookup_locked(relative, &record, NULL, 0);
    store_unlock();
    if (!found) return ESP_OK;

    if (record.path[0] != '/' || record.size == 0 ||
            record.size > CLAW_ATTACHMENT_MANIFEST_MAX_OBJECT_BYTES) {
        *out_status = CLAW_ATTACHMENT_MANIFEST_INVALID;
        return ESP_OK;
    }
    if (size != (size_t)record.size) {
        *out_status = CLAW_ATTACHMENT_MANIFEST_CHANGED;
        return ESP_OK;
    }
    if (size > CLAW_ATTACHMENT_MANIFEST_MAX_OBJECT_BYTES) {
        *out_status = CLAW_ATTACHMENT_MANIFEST_INVALID;
        return ESP_OK;
    }
    err = store_sha256(bytes, size, digest);
    if (err != ESP_OK) {
        *out_status = CLAW_ATTACHMENT_MANIFEST_INVALID;
        return err;
    }
    *out_status = memcmp(digest, record.sha256, sizeof(digest)) == 0
                  ? CLAW_ATTACHMENT_MANIFEST_OK
                  : CLAW_ATTACHMENT_MANIFEST_CHANGED;
    return ESP_OK;
}

static esp_err_t store_verify_relative_internal(
    const char *relative_path, claw_attachment_manifest_status_t *out_status)
{
    claw_attachment_manifest_record_t record = {0};
    char root[CLAW_ATTACHMENT_MANIFEST_ROOT_MAX] = {0};
    bool found;

    if (!relative_path || !out_status) return ESP_ERR_INVALID_ARG;
    *out_status = CLAW_ATTACHMENT_MANIFEST_NOT_TRACKED;
    if (!s_store.lock) return ESP_OK;

    store_lock();
    found = store_lookup_locked(relative_path, &record, root, sizeof(root));
    store_unlock();
    if (!found) return ESP_OK;
    *out_status = claw_attachment_manifest_check_record(root, &record);
    return ESP_OK;
}

esp_err_t claw_attachment_store_verify_relative(
    const char *relative_path, claw_attachment_manifest_status_t *out_status)
{
    return store_verify_relative_internal(relative_path, out_status);
}

esp_err_t claw_attachment_store_verify_absolute(
    const char *absolute_path, claw_attachment_manifest_status_t *out_status)
{
    claw_attachment_manifest_record_t record = {0};
    char root[CLAW_ATTACHMENT_MANIFEST_ROOT_MAX] = {0};
    char relative[CLAW_ATTACHMENT_MANIFEST_PATH_MAX];
    bool found = false;

    if (!absolute_path || !out_status) return ESP_ERR_INVALID_ARG;
    *out_status = CLAW_ATTACHMENT_MANIFEST_NOT_TRACKED;
    if (!s_store.lock) return ESP_OK;

    store_lock();
    if (store_absolute_to_relative_locked(absolute_path, relative,
                                          sizeof(relative))) {
        found = store_lookup_locked(relative, &record, root, sizeof(root));
    }
    store_unlock();
    if (!found) return ESP_OK;
    *out_status = claw_attachment_manifest_check_record(root, &record);
    return ESP_OK;
}

esp_err_t claw_attachment_store_check_identity_absolute(
    const char *absolute_path, uint64_t size, const uint8_t sha256[32],
    claw_attachment_manifest_status_t *out_status)
{
    claw_attachment_manifest_record_t record = {0};
    char relative[CLAW_ATTACHMENT_MANIFEST_PATH_MAX];
    bool found;

    if (!absolute_path || !sha256 || !out_status) return ESP_ERR_INVALID_ARG;
    *out_status = CLAW_ATTACHMENT_MANIFEST_NOT_TRACKED;
    if (!s_store.lock) return ESP_OK;

    store_lock();
    found = store_absolute_to_relative_locked(absolute_path, relative,
                                              sizeof(relative)) &&
            store_lookup_locked(relative, &record, NULL, 0);
    store_unlock();
    if (!found) return ESP_OK;
    if (record.size == 0 || record.size > CLAW_ATTACHMENT_MANIFEST_MAX_OBJECT_BYTES) {
        *out_status = CLAW_ATTACHMENT_MANIFEST_INVALID;
    } else if (record.size != size ||
               memcmp(record.sha256, sha256, sizeof(record.sha256)) != 0) {
        *out_status = CLAW_ATTACHMENT_MANIFEST_CHANGED;
    } else {
        *out_status = CLAW_ATTACHMENT_MANIFEST_OK;
    }
    return ESP_OK;
}

esp_err_t claw_attachment_store_track_relative_batch(
    const char *const *relative_paths,
    const claw_utils_file_identity_t *identities, size_t count,
    const char *owner, const char *owner_ref, const char *message_ref,
    bool temporary, bool referenced, int64_t now_ms)
{
    esp_err_t err = ESP_OK;

    if (!relative_paths || !identities || count == 0 ||
            count > CLAW_ATTACHMENT_STORE_MAX_BATCH || !owner || now_ms < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_store.lock) return ESP_ERR_INVALID_STATE;

    store_lock();
    if (!s_store.manifest) {
        store_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    for (size_t i = 0; i < count; i++) {
        claw_attachment_manifest_record_t record;

        if (!relative_paths[i]) {
            err = ESP_ERR_INVALID_ARG;
            break;
        }
        store_record_init(&record, relative_paths[i], &identities[i], owner,
                          owner_ref, message_ref, temporary, referenced, now_ms);
        err = claw_attachment_manifest_add(s_store.manifest, &record);
        if (err != ESP_OK) break;
    }
    if (err == ESP_OK) err = claw_attachment_manifest_save(s_store.manifest);
    if (err != ESP_OK) {
        /* Never leave a partially added batch in RAM when publication or a
         * later record failed. The on-disk manifest is unchanged until save. */
        (void)claw_attachment_manifest_reload(s_store.manifest);
    }
    store_unlock();
    return err;
}

esp_err_t claw_attachment_store_track_file_absolute(
    const char *absolute_path, const char *owner, const char *owner_ref,
    const char *message_ref, bool temporary, bool referenced, int64_t now_ms,
    claw_utils_file_identity_t *out_identity)
{
    claw_utils_file_identity_t identity = {0};
    claw_attachment_manifest_record_t record;
    char relative[CLAW_ATTACHMENT_MANIFEST_PATH_MAX];
    esp_err_t err;

    if (!absolute_path || !owner || now_ms < 0) return ESP_ERR_INVALID_ARG;
    if (!claw_attachment_store_is_open()) return ESP_ERR_INVALID_STATE;
    err = claw_attachment_manifest_measure_path(absolute_path, &identity.size,
                                                identity.sha256);
    if (err != ESP_OK) return err;

    store_lock();
    if (!s_store.manifest) {
        store_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    if (!store_absolute_to_relative_locked(absolute_path, relative,
                                           sizeof(relative))) {
        store_unlock();
        return ESP_ERR_INVALID_ARG;
    }
    store_record_init(&record, relative, &identity, owner, owner_ref,
                      message_ref, temporary, referenced, now_ms);
    err = claw_attachment_manifest_add(s_store.manifest, &record);
    if (err == ESP_OK) err = claw_attachment_manifest_save(s_store.manifest);
    if (err != ESP_OK) {
        (void)claw_attachment_manifest_reload(s_store.manifest);
    }
    store_unlock();
    if (err == ESP_OK && out_identity) *out_identity = identity;
    return err;
}

static esp_err_t store_mark_batch(const char *const *relative_paths,
                                  size_t count, int64_t now_ms, bool accepted)
{
    esp_err_t err = ESP_OK;

    if (!relative_paths || count == 0 ||
            count > CLAW_ATTACHMENT_STORE_MAX_BATCH || now_ms < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_store.lock) return ESP_ERR_INVALID_STATE;

    store_lock();
    if (!s_store.manifest) {
        store_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    for (size_t i = 0; i < count; i++) {
        esp_err_t mark_err;

        if (!relative_paths[i]) {
            err = ESP_ERR_INVALID_ARG;
            break;
        }
        mark_err = accepted
                   ? claw_attachment_manifest_mark_accepted(s_store.manifest,
                                                             relative_paths[i], now_ms)
                   : claw_attachment_manifest_mark_unreferenced(s_store.manifest,
                                                                 relative_paths[i], now_ms);
        /* A path missing from the manifest is reported by the caller's log
         * only; it must not block persistence of the rest of the batch. */
        if (mark_err != ESP_OK && mark_err != ESP_ERR_NOT_FOUND) {
            err = mark_err;
            break;
        }
    }
    if (err == ESP_OK) err = claw_attachment_manifest_save(s_store.manifest);
    store_unlock();
    return err;
}

esp_err_t claw_attachment_store_mark_accepted_relative_batch(
    const char *const *relative_paths, size_t count, int64_t now_ms)
{
    return store_mark_batch(relative_paths, count, now_ms, true);
}

esp_err_t claw_attachment_store_mark_unreferenced_relative_batch(
    const char *const *relative_paths, size_t count, int64_t now_ms)
{
    return store_mark_batch(relative_paths, count, now_ms, false);
}

esp_err_t claw_attachment_store_check_mutation_absolute(
    const char *absolute_path, bool include_descendants)
{
    claw_attachment_mutation_t mutation = CLAW_ATTACHMENT_MUTATION_ALLOWED;
    size_t total = 0;
    bool open = false;

    if (!absolute_path || absolute_path[0] != '/') return ESP_ERR_INVALID_ARG;
    if (!s_store.lock) return ESP_OK;

    store_lock();
    if (s_store.manifest) {
        open = true;
        total = claw_attachment_manifest_count(s_store.manifest);
        if (total > CLAW_ATTACHMENT_MANIFEST_MAX_RECORDS) {
            total = CLAW_ATTACHMENT_MANIFEST_MAX_RECORDS;
        }
        /* Evaluate the pure fence while the manifest lock is held so the path
         * pointers stay stable. The call runs even with zero records because
         * the fence also reserves the manifest self-paths. A conflict in any
         * chunk is final. */
        size_t start = 0;
        do {
            const char *paths[STORE_FENCE_PATHS_PER_CALL];
            size_t count = total - start;

            if (count > STORE_FENCE_PATHS_PER_CALL) {
                count = STORE_FENCE_PATHS_PER_CALL;
            }
            for (size_t i = 0; i < count; i++) {
                const claw_attachment_manifest_record_t *record =
                    claw_attachment_manifest_get(s_store.manifest, start + i);

                paths[i] = record ? record->path : NULL;
            }
            mutation = claw_utils_attachment_fence_check_paths(
                s_store.root, paths, count, absolute_path, include_descendants);
            start += STORE_FENCE_PATHS_PER_CALL;
        } while (start < total &&
                 mutation == CLAW_ATTACHMENT_MUTATION_ALLOWED);
    }
    store_unlock();

    if (!open) {
        /* The caller's Files self-protection can still call the pure fence
         * with an empty record set while the store is closed. */
        return ESP_OK;
    }
    return mutation == CLAW_ATTACHMENT_MUTATION_ALLOWED
           ? ESP_OK : ESP_ERR_INVALID_STATE;
}

/* Caller holds the store lock. */
static esp_err_t store_forget_relative_locked(const char *relative_path)
{
    esp_err_t err;

    if (!s_store.manifest) return ESP_ERR_INVALID_STATE;
    err = claw_attachment_manifest_remove(s_store.manifest, relative_path);
    if (err == ESP_OK) {
        esp_err_t save_err = claw_attachment_manifest_save(s_store.manifest);
        if (save_err != ESP_OK) err = save_err;
    }
    return err;
}

esp_err_t claw_attachment_store_forget_relative(const char *relative_path)
{
    esp_err_t err;

    if (!relative_path) return ESP_ERR_INVALID_ARG;
    if (!s_store.lock) return ESP_ERR_INVALID_STATE;

    store_lock();
    err = store_forget_relative_locked(relative_path);
    store_unlock();
    return err;
}

esp_err_t claw_attachment_store_forget_absolute(const char *absolute_path)
{
    char relative[CLAW_ATTACHMENT_MANIFEST_PATH_MAX];
    esp_err_t err;

    if (!absolute_path) return ESP_ERR_INVALID_ARG;
    if (!s_store.lock) return ESP_ERR_INVALID_STATE;

    store_lock();
    if (!store_absolute_to_relative_locked(absolute_path, relative,
                                           sizeof(relative))) {
        store_unlock();
        return ESP_ERR_NOT_FOUND;
    }
    err = store_forget_relative_locked(relative);
    store_unlock();
    return err;
}

esp_err_t claw_attachment_store_forget_owner_ref(const char *owner_ref)
{
    size_t before;
    esp_err_t err;

    if (!owner_ref || !owner_ref[0]) return ESP_ERR_INVALID_ARG;
    if (!s_store.lock) return ESP_ERR_INVALID_STATE;

    store_lock();
    if (!s_store.manifest) {
        store_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    before = claw_attachment_manifest_count(s_store.manifest);
    err = claw_attachment_manifest_remove_owner_ref(s_store.manifest, owner_ref);
    if (err == ESP_OK &&
            claw_attachment_manifest_count(s_store.manifest) != before) {
        err = claw_attachment_manifest_save(s_store.manifest);
    }
    store_unlock();
    return err;
}

esp_err_t claw_attachment_store_save(void)
{
    esp_err_t err;

    if (!s_store.lock) return ESP_ERR_INVALID_STATE;
    store_lock();
    err = s_store.manifest ? claw_attachment_manifest_save(s_store.manifest)
                           : ESP_ERR_INVALID_STATE;
    store_unlock();
    return err;
}

size_t claw_attachment_store_count(void)
{
    size_t count = 0;

    if (!s_store.lock) return 0;
    store_lock();
    if (s_store.manifest) {
        count = claw_attachment_manifest_count(s_store.manifest);
    }
    store_unlock();
    return count;
}

bool claw_attachment_store_is_tracked_absolute(const char *absolute_path)
{
    char relative[CLAW_ATTACHMENT_MANIFEST_PATH_MAX];
    bool tracked = false;

    if (!absolute_path || !s_store.lock) return false;
    store_lock();
    tracked = store_absolute_to_relative_locked(absolute_path, relative,
                                                sizeof(relative)) &&
              s_store.manifest &&
              claw_attachment_manifest_find(s_store.manifest, relative) != NULL;
    store_unlock();
    return tracked;
}

bool claw_attachment_store_is_degraded(void)
{
    bool degraded = true;

    if (!s_store.lock) return true;
    store_lock();
    if (s_store.manifest) {
        degraded = claw_attachment_manifest_is_degraded(s_store.manifest);
    }
    store_unlock();
    return degraded;
}

esp_err_t claw_attachment_store_promote_interrupted_webim(
    int64_t now_ms, size_t *out_promoted)
{
    size_t promoted = 0;
    esp_err_t err = ESP_OK;

    if (now_ms < 0) return ESP_ERR_INVALID_ARG;
    if (out_promoted) *out_promoted = 0;
    if (!s_store.lock) return ESP_ERR_INVALID_STATE;

    store_lock();
    if (!s_store.manifest) {
        store_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    size_t total = claw_attachment_manifest_count(s_store.manifest);
    for (size_t i = 0; i < total; i++) {
        const claw_attachment_manifest_record_t *record =
            claw_attachment_manifest_get(s_store.manifest, i);

        if (!record || !record->temporary || !record->referenced ||
                strcmp(record->owner, CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM) != 0) {
            continue;
        }
        if (claw_attachment_manifest_mark_accepted(s_store.manifest, record->path,
                                                   now_ms) == ESP_OK) {
            promoted++;
        }
    }
    if (promoted > 0) {
        err = claw_attachment_manifest_save(s_store.manifest);
    }
    store_unlock();
    if (out_promoted) *out_promoted = promoted;
    return err;
}

esp_err_t claw_attachment_store_reconcile(
    claw_attachment_manifest_reconcile_report_t *report)
{
    esp_err_t err;

    if (!s_store.lock) return ESP_ERR_INVALID_STATE;
    store_lock();
    err = s_store.manifest
          ? claw_attachment_manifest_reconcile(s_store.manifest, report)
          : ESP_ERR_INVALID_STATE;
    store_unlock();
    return err;
}

esp_err_t claw_attachment_store_cleanup(
    int64_t now_ms, uint32_t ttl_seconds, uint32_t max_deletes, bool dry_run,
    claw_attachment_manifest_cleanup_report_t *report)
{
    esp_err_t err;

    if (!s_store.lock) return ESP_ERR_INVALID_STATE;
    store_lock();
    err = s_store.manifest
          ? claw_attachment_manifest_cleanup(s_store.manifest, now_ms,
                                             ttl_seconds, max_deletes, dry_run,
                                             report)
          : ESP_ERR_INVALID_STATE;
    store_unlock();
    return err;
}
