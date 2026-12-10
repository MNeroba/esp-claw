/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_memory_session_gen.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_log.h"

static const char *TAG = "claw_memory";

/* Compare only committed metadata; the checksum is verified separately. */
static bool session_gen_marker_equal(const claw_memory_session_gen_marker_t *a,
                                     const claw_memory_session_gen_marker_t *b)
{
    return a->magic == b->magic &&
           a->version == b->version &&
           a->header_size == b->header_size &&
           a->generation == b->generation &&
           a->obsolete_generation == b->obsolete_generation &&
           a->data_size == b->data_size &&
           a->idx_size == b->idx_size &&
           a->entry_count == b->entry_count;
}

static uint32_t session_gen_checksum(const void *data, size_t size)
{
    const unsigned char *bytes = data;
    uint32_t hash = CLAW_MEMORY_SESSION_CHECKSUM_SEED;

    for (size_t i = 0; i < size; i++) {
        hash ^= bytes[i];
        hash *= 16777619u;
    }
    return hash;
}

static char *session_gen_join_dup(const char *base, const char *suffix)
{
    size_t base_len;
    size_t suffix_len;
    char *path;

    if (!base || !base[0] || !suffix) {
        return NULL;
    }
    base_len = strlen(base);
    suffix_len = strlen(suffix);
    if (base_len > SIZE_MAX - suffix_len - 1) {
        return NULL;
    }
    path = malloc(base_len + suffix_len + 1);
    if (!path) {
        return NULL;
    }
    memcpy(path, base, base_len);
    memcpy(path + base_len, suffix, suffix_len + 1);
    return path;
}

static char *session_gen_numbered_path_dup(const char *base, uint32_t generation,
                                           const char *suffix)
{
    char tail[32];
    int written;

    written = snprintf(tail, sizeof(tail), ".g%u%s", (unsigned)generation, suffix);
    if (written < 0 || (size_t)written >= sizeof(tail)) {
        return NULL;
    }
    return session_gen_join_dup(base, tail);
}

static char *session_gen_data_path_dup(const char *base, uint32_t generation)
{
    return session_gen_numbered_path_dup(base, generation, "");
}

static char *session_gen_idx_path_dup(const char *base, uint32_t generation)
{
    return session_gen_numbered_path_dup(base, generation, ".idx");
}

static char *session_gen_slot_path_dup(const char *base, unsigned slot)
{
    char tail[16];
    int written;

    written = snprintf(tail, sizeof(tail), ".gen%u", slot);
    if (written < 0 || (size_t)written >= sizeof(tail)) {
        return NULL;
    }
    return session_gen_join_dup(base, tail);
}

static char *session_gen_marker_tmp_path_dup(const char *base)
{
    return session_gen_join_dup(base, ".gen.tmp");
}

static char *session_gen_legacy_idx_path_dup(const char *base)
{
    return session_gen_join_dup(base, ".idx");
}

static esp_err_t session_gen_unlink_path(const char *path, bool *out_deleted)
{
    if (!path) {
        return ESP_ERR_INVALID_ARG;
    }
    if (unlink(path) == 0) {
        if (out_deleted) *out_deleted = true;
        return ESP_OK;
    }
    if (errno == ENOENT) {
        return ESP_OK;
    }
    ESP_LOGE(TAG, "remove history generation artifact %s failed: errno=%d", path, errno);
    return ESP_FAIL;
}

static esp_err_t session_gen_delete_generation(const char *base, uint32_t generation,
                                               bool *out_deleted)
{
    char *data_path;
    char *idx_path;
    char *journal_path;
    char *journal_tmp_path;
    esp_err_t err;

    if (!base || generation == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    data_path = session_gen_data_path_dup(base, generation);
    idx_path = session_gen_idx_path_dup(base, generation);
    journal_path = session_gen_numbered_path_dup(base, generation,
                                                 CLAW_MEMORY_SESSION_ROUND_SUFFIX);
    journal_tmp_path = session_gen_numbered_path_dup(base, generation,
                                                     CLAW_MEMORY_SESSION_ROUND_TMP_SUFFIX);
    if (!data_path || !idx_path || !journal_path || !journal_tmp_path) {
        free(data_path);
        free(idx_path);
        free(journal_path);
        free(journal_tmp_path);
        return ESP_ERR_NO_MEM;
    }
    err = session_gen_unlink_path(data_path, out_deleted);
    if (err == ESP_OK) {
        err = session_gen_unlink_path(idx_path, out_deleted);
    }
    if (err == ESP_OK) {
        err = session_gen_unlink_path(journal_path, out_deleted);
    }
    if (err == ESP_OK) {
        err = session_gen_unlink_path(journal_tmp_path, out_deleted);
    }
    free(data_path);
    free(idx_path);
    free(journal_path);
    free(journal_tmp_path);
    return err;
}

/* A missing marker slot is distinguishable from an unreadable or malformed
 * one. Only ENOENT means absent; everything else fails closed. */
static int session_gen_marker_read(const char *path,
                                   claw_memory_session_gen_marker_t *out_marker)
{
    FILE *file = NULL;
    claw_memory_session_gen_marker_t marker;
    size_t header_size = offsetof(claw_memory_session_gen_marker_t, checksum);
    bool ok = true;

    if (!path || !out_marker) {
        return SESSION_GEN_SLOT_INVALID;
    }
    memset(out_marker, 0, sizeof(*out_marker));
    file = fopen(path, "rb");
    if (!file) {
        return errno == ENOENT ? SESSION_GEN_SLOT_ABSENT : SESSION_GEN_SLOT_INVALID;
    }
    if (fread(&marker, 1, sizeof(marker), file) != sizeof(marker) ||
            fgetc(file) != EOF) {
        ok = false;
    }
    if (fclose(file) != 0) {
        ok = false;
    }
    if (!ok) {
        ESP_LOGW(TAG, "session history commit marker %s is not a complete record", path);
        return SESSION_GEN_SLOT_INVALID;
    }
    if (marker.magic != CLAW_MEMORY_SESSION_GEN_MAGIC ||
            marker.version != CLAW_MEMORY_SESSION_GEN_VERSION ||
            marker.header_size != sizeof(marker) ||
            marker.checksum != session_gen_checksum(&marker, header_size)) {
        ESP_LOGW(TAG, "session history commit marker %s is invalid", path);
        return SESSION_GEN_SLOT_INVALID;
    }
    if (marker.generation == 0 || marker.obsolete_generation >= marker.generation ||
            marker.idx_size == 0) {
        ESP_LOGW(TAG, "session history commit marker %s has inconsistent metadata", path);
        return SESSION_GEN_SLOT_INVALID;
    }
    *out_marker = marker;
    return SESSION_GEN_SLOT_VALID;
}

static esp_err_t session_gen_file_size(const char *path, uintmax_t *out_size)
{
    struct stat st;

    if (!path || !out_size) {
        return ESP_ERR_INVALID_ARG;
    }
    if (stat(path, &st) != 0) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    if (!S_ISREG(st.st_mode) || st.st_size < 0) {
        return ESP_ERR_INVALID_STATE;
    }
    *out_size = (uintmax_t)st.st_size;
    return ESP_OK;
}

esp_err_t claw_memory_session_pair_resolve(const char *data_path,
                                           claw_memory_session_pair_t *out_pair)
{
    char *slot_path[CLAW_MEMORY_SESSION_GEN_SLOTS] = {0};
    claw_memory_session_gen_marker_t marker[CLAW_MEMORY_SESSION_GEN_SLOTS] = {0};
    int status[CLAW_MEMORY_SESSION_GEN_SLOTS];
    int active_slot = -1;
    esp_err_t err = ESP_OK;

    if (!data_path || !data_path[0] || !out_pair) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_pair, 0, sizeof(*out_pair));

    for (unsigned slot = 0; slot < CLAW_MEMORY_SESSION_GEN_SLOTS; slot++) {
        slot_path[slot] = session_gen_slot_path_dup(data_path, slot);
        if (!slot_path[slot]) {
            err = ESP_ERR_NO_MEM;
            goto cleanup;
        }
        status[slot] = session_gen_marker_read(slot_path[slot], &marker[slot]);
        if (status[slot] == SESSION_GEN_SLOT_INVALID) {
            /* Never silently fall back to an older pair while a marker
             * artifact exists but cannot be trusted. */
            err = ESP_ERR_INVALID_STATE;
            goto cleanup;
        }
    }

    if (status[0] == SESSION_GEN_SLOT_VALID &&
            status[1] == SESSION_GEN_SLOT_VALID) {
        if (marker[0].generation == marker[1].generation) {
            if (!session_gen_marker_equal(&marker[0], &marker[1])) {
                err = ESP_ERR_INVALID_STATE;
                goto cleanup;
            }
            active_slot = 0;
        } else {
            active_slot = marker[0].generation > marker[1].generation ? 0 : 1;
        }
    } else if (status[0] == SESSION_GEN_SLOT_VALID) {
        active_slot = 0;
    } else if (status[1] == SESSION_GEN_SLOT_VALID) {
        active_slot = 1;
    }

    if (active_slot < 0) {
        /* No marker artifact: the legacy pair is the only committed state. */
        out_pair->generation = 0;
        out_pair->data_path = session_gen_join_dup(data_path, "");
        out_pair->idx_path = session_gen_legacy_idx_path_dup(data_path);
        if (!out_pair->data_path || !out_pair->idx_path) {
            err = ESP_ERR_NO_MEM;
            goto cleanup;
        }
    } else {
        const claw_memory_session_gen_marker_t *active = &marker[active_slot];
        uintmax_t data_size;
        uintmax_t idx_size;

        out_pair->generation = active->generation;
        out_pair->data_path = session_gen_data_path_dup(data_path, active->generation);
        out_pair->idx_path = session_gen_idx_path_dup(data_path, active->generation);
        if (!out_pair->data_path || !out_pair->idx_path) {
            err = ESP_ERR_NO_MEM;
            goto cleanup;
        }
        err = session_gen_file_size(out_pair->data_path, &data_size);
        if (err != ESP_OK || data_size < (uintmax_t)active->data_size) {
            ESP_LOGW(TAG, "session history generation %u data is missing or was truncated",
                     (unsigned)active->generation);
            err = ESP_ERR_INVALID_STATE;
            goto cleanup;
        }
        err = session_gen_file_size(out_pair->idx_path, &idx_size);
        if (err != ESP_OK || idx_size < (uintmax_t)active->idx_size) {
            ESP_LOGW(TAG, "session history generation %u idx is missing or was truncated",
                     (unsigned)active->generation);
            err = ESP_ERR_INVALID_STATE;
            goto cleanup;
        }
        err = ESP_OK;
    }

cleanup:
    for (unsigned slot = 0; slot < CLAW_MEMORY_SESSION_GEN_SLOTS; slot++) {
        free(slot_path[slot]);
    }
    if (err != ESP_OK) {
        claw_memory_session_pair_free(out_pair);
    }
    return err;
}

void claw_memory_session_pair_free(claw_memory_session_pair_t *pair)
{
    if (!pair) {
        return;
    }
    free(pair->data_path);
    free(pair->idx_path);
    memset(pair, 0, sizeof(*pair));
}

esp_err_t claw_memory_session_gen_paths(const char *data_path, uint32_t generation,
                                        char **out_data_path, char **out_idx_path)
{
    char *data_path_copy;
    char *idx_path_copy;

    if (!data_path || !data_path[0] || generation == 0 ||
            !out_data_path || !out_idx_path) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_data_path = NULL;
    *out_idx_path = NULL;
    data_path_copy = session_gen_data_path_dup(data_path, generation);
    idx_path_copy = session_gen_idx_path_dup(data_path, generation);
    if (!data_path_copy || !idx_path_copy) {
        free(data_path_copy);
        free(idx_path_copy);
        return ESP_ERR_NO_MEM;
    }
    *out_data_path = data_path_copy;
    *out_idx_path = idx_path_copy;
    return ESP_OK;
}

bool claw_memory_session_gen_unmarked_artifacts_exist(const char *data_path)
{
    char *data_path_gen1 = NULL;
    char *idx_path_gen1 = NULL;
    char *tmp_path = NULL;
    char *journal_path = NULL;
    char *journal_tmp_path = NULL;
    char *gen_journal_path = NULL;
    char *gen_journal_tmp_path = NULL;
    bool exists = false;

    if (!data_path || !data_path[0]) {
        return false;
    }
    data_path_gen1 = session_gen_data_path_dup(data_path, 1);
    idx_path_gen1 = session_gen_idx_path_dup(data_path, 1);
    tmp_path = session_gen_marker_tmp_path_dup(data_path);
    journal_path = session_gen_join_dup(data_path, CLAW_MEMORY_SESSION_ROUND_SUFFIX);
    journal_tmp_path = session_gen_join_dup(data_path,
                                            CLAW_MEMORY_SESSION_ROUND_TMP_SUFFIX);
    gen_journal_path = session_gen_numbered_path_dup(data_path, 1,
                                                     CLAW_MEMORY_SESSION_ROUND_SUFFIX);
    gen_journal_tmp_path = session_gen_numbered_path_dup(
        data_path, 1, CLAW_MEMORY_SESSION_ROUND_TMP_SUFFIX);
    if (!data_path_gen1 || !idx_path_gen1 || !tmp_path || !journal_path ||
            !journal_tmp_path || !gen_journal_path || !gen_journal_tmp_path) {
        exists = true; /* allocation failure must not permit recreating history */
        goto cleanup;
    }

    const char *paths[] = { data_path_gen1, idx_path_gen1, tmp_path,
                            journal_path, journal_tmp_path,
                            gen_journal_path, gen_journal_tmp_path };
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        struct stat st;
        if (stat(paths[i], &st) == 0) {
            exists = true;
            break;
        }
        if (errno != ENOENT) {
            exists = true;
            break;
        }
    }

cleanup:
    free(data_path_gen1);
    free(idx_path_gen1);
    free(tmp_path);
    free(journal_path);
    free(journal_tmp_path);
    free(gen_journal_path);
    free(gen_journal_tmp_path);
    return exists;
}

static esp_err_t session_gen_write_marker_file(const char *path,
                                               const claw_memory_session_gen_marker_t *marker)
{
    FILE *file;
    int fd;
    bool ok;

    if (!path || !marker) {
        return ESP_ERR_INVALID_ARG;
    }
    fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (fd < 0) {
        return ESP_FAIL;
    }
    file = fdopen(fd, "wb");
    if (!file) {
        close(fd);
        return ESP_FAIL;
    }
    ok = fwrite(marker, 1, sizeof(*marker), file) == sizeof(*marker);
    if (ok) {
        ok = fflush(file) == 0 && fsync(fileno(file)) == 0;
    }
    if (fclose(file) != 0) {
        ok = false;
    }
    if (!ok) {
        (void)unlink(path);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t claw_memory_session_gen_marker_publish(const char *data_path,
                                                 uint32_t generation,
                                                 uint32_t data_size,
                                                 uint32_t idx_size,
                                                 uint32_t entry_count)
{
    char *slot_path = NULL;
    char *tmp_path = NULL;
    claw_memory_session_gen_marker_t marker = {0};
    claw_memory_session_gen_marker_t existing = {0};
    claw_memory_session_gen_marker_t verified = {0};
    int existing_status;
    esp_err_t err;
    unsigned slot;

    if (!data_path || !data_path[0] || generation == 0 || idx_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    slot = generation % CLAW_MEMORY_SESSION_GEN_SLOTS;
    slot_path = session_gen_slot_path_dup(data_path, slot);
    tmp_path = session_gen_marker_tmp_path_dup(data_path);
    if (!slot_path || !tmp_path) {
        err = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    existing_status = session_gen_marker_read(slot_path, &existing);
    if (existing_status == SESSION_GEN_SLOT_INVALID) {
        err = ESP_ERR_INVALID_STATE;
        goto cleanup;
    }
    if (existing_status == SESSION_GEN_SLOT_VALID &&
            existing.generation >= generation) {
        err = ESP_ERR_INVALID_STATE;
        goto cleanup;
    }

    if (unlink(tmp_path) != 0 && errno != ENOENT) {
        err = ESP_FAIL;
        goto cleanup;
    }

    marker.magic = CLAW_MEMORY_SESSION_GEN_MAGIC;
    marker.version = CLAW_MEMORY_SESSION_GEN_VERSION;
    marker.header_size = sizeof(marker);
    marker.generation = generation;
    marker.obsolete_generation = generation - 1;
    marker.data_size = data_size;
    marker.idx_size = idx_size;
    marker.entry_count = entry_count;
    marker.checksum = session_gen_checksum(&marker,
                                           offsetof(claw_memory_session_gen_marker_t,
                                                   checksum));

    err = session_gen_write_marker_file(tmp_path, &marker);
    if (err != ESP_OK) {
        goto cleanup;
    }
    if (existing_status == SESSION_GEN_SLOT_VALID) {
        if (unlink(slot_path) != 0 && errno != ENOENT) {
            err = ESP_FAIL;
            goto cleanup;
        }
    }
    if (rename(tmp_path, slot_path) != 0) {
        /* The publication outcome is treated as uncertain: the active marker
         * in the other slot is untouched, but the caller must retain the new
         * generation files rather than risk a marker with missing files. */
        (void)unlink(tmp_path);
        err = ESP_ERR_INVALID_STATE;
        goto cleanup;
    }
    if (session_gen_marker_read(slot_path, &verified) != SESSION_GEN_SLOT_VALID ||
            memcmp(&marker, &verified, sizeof(marker)) != 0) {
        err = ESP_ERR_INVALID_STATE;
        goto cleanup;
    }
    err = ESP_OK;

cleanup:
    free(slot_path);
    free(tmp_path);
    return err;
}

esp_err_t claw_memory_session_gen_cleanup_stale(const char *data_path,
                                                const claw_memory_session_pair_t *active,
                                                uint32_t next_generation)
{
    char *slot_path[CLAW_MEMORY_SESSION_GEN_SLOTS] = {0};
    claw_memory_session_gen_marker_t marker[CLAW_MEMORY_SESSION_GEN_SLOTS] = {0};
    int status[CLAW_MEMORY_SESSION_GEN_SLOTS];
    bool deleted = false;
    esp_err_t err = ESP_OK;
    char *tmp_path = NULL;

    if (!data_path || !data_path[0] || !active ||
            active->generation == UINT32_MAX ||
            next_generation != active->generation + 1) {
        return ESP_ERR_INVALID_ARG;
    }

    for (unsigned slot = 0; slot < CLAW_MEMORY_SESSION_GEN_SLOTS; slot++) {
        slot_path[slot] = session_gen_slot_path_dup(data_path, slot);
        if (!slot_path[slot]) {
            err = ESP_ERR_NO_MEM;
            goto cleanup;
        }
        status[slot] = session_gen_marker_read(slot_path[slot], &marker[slot]);
        if (status[slot] == SESSION_GEN_SLOT_INVALID) {
            err = ESP_ERR_INVALID_STATE;
            goto cleanup;
        }
        if (status[slot] != SESSION_GEN_SLOT_VALID) {
            continue;
        }
        if (marker[slot].generation > active->generation) {
            err = ESP_ERR_INVALID_STATE;
            goto cleanup;
        }
        if (marker[slot].generation == active->generation) {
            /* A previous commit may have been interrupted after the marker
             * was verified but before the superseded files were removed. */
            if (marker[slot].obsolete_generation != 0 &&
                    marker[slot].obsolete_generation != marker[slot].generation) {
                err = session_gen_delete_generation(data_path,
                                                    marker[slot].obsolete_generation,
                                                    &deleted);
                if (err != ESP_OK) goto cleanup;
            }
            continue;
        }
        err = session_gen_delete_generation(data_path, marker[slot].generation, &deleted);
        if (err != ESP_OK) goto cleanup;
        if (marker[slot].obsolete_generation != 0 &&
                marker[slot].obsolete_generation != marker[slot].generation) {
            err = session_gen_delete_generation(data_path,
                                                marker[slot].obsolete_generation,
                                                &deleted);
            if (err != ESP_OK) goto cleanup;
        }
        err = session_gen_unlink_path(slot_path[slot], &deleted);
        if (err != ESP_OK) goto cleanup;
    }

    if (active->generation > 0) {
        /* The legacy pair is superseded once any generation is committed. */
        char *legacy_idx_path = session_gen_legacy_idx_path_dup(data_path);
        if (!legacy_idx_path) {
            err = ESP_ERR_NO_MEM;
            goto cleanup;
        }
        err = session_gen_unlink_path(data_path, &deleted);
        if (err == ESP_OK) {
            err = session_gen_unlink_path(legacy_idx_path, &deleted);
        }
        free(legacy_idx_path);
        if (err != ESP_OK) goto cleanup;
    }

    err = session_gen_delete_generation(data_path, next_generation, &deleted);
    if (err != ESP_OK) goto cleanup;
    tmp_path = session_gen_marker_tmp_path_dup(data_path);
    if (!tmp_path) {
        err = ESP_ERR_NO_MEM;
        goto cleanup;
    }
    err = session_gen_unlink_path(tmp_path, &deleted);

cleanup:
    for (unsigned slot = 0; slot < CLAW_MEMORY_SESSION_GEN_SLOTS; slot++) {
        free(slot_path[slot]);
    }
    free(tmp_path);
    return err;
}

esp_err_t claw_memory_session_gen_delete_artifacts(const char *data_path,
                                                   bool *out_deleted_any)
{
    char *slot_path[CLAW_MEMORY_SESSION_GEN_SLOTS] = {0};
    claw_memory_session_gen_marker_t marker[CLAW_MEMORY_SESSION_GEN_SLOTS] = {0};
    int status[CLAW_MEMORY_SESSION_GEN_SLOTS];
    bool deleted = false;
    bool invalid_slot = false;
    bool has_valid = false;
    uint32_t max_generation = 0;
    esp_err_t result = ESP_OK;
    esp_err_t err;
    char *tmp_path = NULL;
    char *legacy_idx_path = NULL;
    char *journal_path = NULL;
    char *journal_tmp_path = NULL;

    if (!data_path || !data_path[0] || !out_deleted_any) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_deleted_any = false;

    for (unsigned slot = 0; slot < CLAW_MEMORY_SESSION_GEN_SLOTS; slot++) {
        slot_path[slot] = session_gen_slot_path_dup(data_path, slot);
        if (!slot_path[slot]) {
            result = ESP_ERR_NO_MEM;
            goto cleanup;
        }
        status[slot] = session_gen_marker_read(slot_path[slot], &marker[slot]);
        if (status[slot] == SESSION_GEN_SLOT_INVALID) {
            invalid_slot = true;
        } else if (status[slot] == SESSION_GEN_SLOT_VALID) {
            has_valid = true;
            if (marker[slot].generation > max_generation) {
                max_generation = marker[slot].generation;
            }
        }
    }

    if (has_valid) {
        for (unsigned slot = 0; slot < CLAW_MEMORY_SESSION_GEN_SLOTS; slot++) {
            if (status[slot] != SESSION_GEN_SLOT_VALID) {
                continue;
            }
            err = session_gen_delete_generation(data_path, marker[slot].generation, &deleted);
            if (err != ESP_OK && err != ESP_ERR_INVALID_ARG) result = err;
            if (marker[slot].obsolete_generation != 0 &&
                    marker[slot].obsolete_generation < marker[slot].generation) {
                err = session_gen_delete_generation(data_path,
                                                    marker[slot].obsolete_generation,
                                                    &deleted);
                if (err != ESP_OK && err != ESP_ERR_INVALID_ARG) result = err;
            }
            err = session_gen_unlink_path(slot_path[slot], &deleted);
            if (err != ESP_OK) result = err;
        }
        if (max_generation != UINT32_MAX) {
            err = session_gen_delete_generation(data_path, max_generation + 1, &deleted);
            if (err != ESP_OK) result = err;
        }
        if (invalid_slot && max_generation > 1) {
            err = session_gen_delete_generation(data_path, max_generation - 1, &deleted);
            if (err != ESP_OK) result = err;
        }
    } else {
        /* No trustworthy marker: only the first generation name is derivable. */
        err = session_gen_delete_generation(data_path, 1, &deleted);
        if (err != ESP_OK) result = err;
    }

    /* Never leave a corrupt marker slot behind: a later open would fail closed
     * even though the session is being deleted. */
    for (unsigned slot = 0; slot < CLAW_MEMORY_SESSION_GEN_SLOTS; slot++) {
        err = session_gen_unlink_path(slot_path[slot], &deleted);
        if (err != ESP_OK) result = err;
    }

    tmp_path = session_gen_marker_tmp_path_dup(data_path);
    legacy_idx_path = session_gen_legacy_idx_path_dup(data_path);
    journal_path = session_gen_join_dup(data_path, CLAW_MEMORY_SESSION_ROUND_SUFFIX);
    journal_tmp_path = session_gen_join_dup(data_path,
                                            CLAW_MEMORY_SESSION_ROUND_TMP_SUFFIX);
    if (!tmp_path || !legacy_idx_path || !journal_path || !journal_tmp_path) {
        result = ESP_ERR_NO_MEM;
        goto cleanup;
    }
    err = session_gen_unlink_path(tmp_path, &deleted);
    if (err != ESP_OK) result = err;
    err = session_gen_unlink_path(journal_path, &deleted);
    if (err != ESP_OK) result = err;
    err = session_gen_unlink_path(journal_tmp_path, &deleted);
    if (err != ESP_OK) result = err;
    err = session_gen_unlink_path(data_path, &deleted);
    if (err != ESP_OK) result = err;
    err = session_gen_unlink_path(legacy_idx_path, &deleted);
    if (err != ESP_OK) result = err;

cleanup:
    for (unsigned slot = 0; slot < CLAW_MEMORY_SESSION_GEN_SLOTS; slot++) {
        free(slot_path[slot]);
    }
    free(tmp_path);
    free(legacy_idx_path);
    free(journal_path);
    free(journal_tmp_path);
    if (out_deleted_any) {
        *out_deleted_any = deleted;
    }
    return result;
}
