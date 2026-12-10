/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_utils_file.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_log.h"

static const char *TAG = "claw_utils_file";
#define TXN_SUFFIX ".claw-txn"
#define TXN_NEW "/new"
#define TXN_OLD "/old"

struct claw_utils_file_txn {
    FILE *file;
    char *path;
    char *dir;
    char *stage;
    char *backup;
    size_t bytes;
    bool stage_owned;
    bool failed;
    char paths[];
};

/* Distinguish a missing name from an inaccessible or non-regular file. */
static int regular_file_info(const char *path, struct stat *st)
{
    if (stat(path, st) == 0) {
        return S_ISREG(st->st_mode) && st->st_size >= 0 ? 1 : -1;
    }
    return errno == ENOENT ? 0 : -1;
}

static bool file_size_matches(const char *path, uintmax_t bytes)
{
    struct stat st;
    return regular_file_info(path, &st) == 1 && (uintmax_t)st.st_size == bytes;
}

static void remove_owned_stage(claw_utils_file_txn_t txn)
{
    if (txn->stage_owned && unlink(txn->stage) != 0 && errno != ENOENT) {
        ESP_LOGW(TAG, "Cannot remove staged file %s errno=%d", txn->stage, errno);
    }
    /* Never recursively delete a transaction directory or any unknown files. */
    if (rmdir(txn->dir) != 0) {
        ESP_LOGW(TAG, "Transaction directory retained: %s errno=%d", txn->dir, errno);
    }
}

void claw_utils_file_txn_abort(claw_utils_file_txn_t txn)
{
    if (!txn) return;
    if (txn->file && fclose(txn->file) != 0) {
        ESP_LOGW(TAG, "Failed to close aborted stage %s errno=%d", txn->stage, errno);
    }
    remove_owned_stage(txn);
    free(txn);
}

esp_err_t claw_utils_file_txn_begin(const char *path, claw_utils_file_txn_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    *out = NULL;
    if (!path || !path[0]) return ESP_ERR_INVALID_ARG;
    const size_t len = strlen(path);
    const char *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    if (!name[0] || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    struct stat st;
    if (regular_file_info(path, &st) < 0) return ESP_ERR_INVALID_ARG;

    /* Allocate all publication paths before creating anything on disk. */
    const size_t extra = sizeof(TXN_SUFFIX) + sizeof(TXN_NEW);
    if (len > (SIZE_MAX - sizeof(struct claw_utils_file_txn)) / 4 - extra) {
        return ESP_ERR_INVALID_SIZE;
    }
    const size_t stride = len + extra;
    claw_utils_file_txn_t txn = calloc(1, sizeof(*txn) + 4 * stride);
    if (!txn) return ESP_ERR_NO_MEM;
    txn->path = txn->paths;
    txn->dir = txn->path + stride;
    txn->stage = txn->dir + stride;
    txn->backup = txn->stage + stride;
    memcpy(txn->path, path, len + 1);
    snprintf(txn->dir, stride, "%s%s", path, TXN_SUFFIX);
    snprintf(txn->stage, stride, "%s%s", txn->dir, TXN_NEW);
    snprintf(txn->backup, stride, "%s%s", txn->dir, TXN_OLD);

    /* Exclusive mkdir is the per-target ownership boundary for this API.
     * Never adopt an existing name: it may be user data or recovery material. */
    if (mkdir(txn->dir, 0775) != 0) {
        const int error = errno;
        ESP_LOGW(TAG, "Cannot acquire transaction %s errno=%d", txn->dir, error);
        free(txn);
        return error == EEXIST ? ESP_ERR_INVALID_STATE : ESP_FAIL;
    }
    int fd = open(txn->stage, O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (fd < 0) {
        claw_utils_file_txn_abort(txn);
        return ESP_FAIL;
    }
    txn->stage_owned = true;
    txn->file = fdopen(fd, "wb");
    if (!txn->file) {
        close(fd);
        claw_utils_file_txn_abort(txn);
        return ESP_FAIL;
    }
    *out = txn;
    return ESP_OK;
}

esp_err_t claw_utils_file_txn_write(claw_utils_file_txn_t txn, const void *data, size_t size)
{
    if (!txn || !txn->file || txn->failed) return ESP_ERR_INVALID_STATE;
    if ((!data && size) || size > SIZE_MAX - txn->bytes) {
        txn->failed = true;
        return ESP_ERR_INVALID_ARG;
    }
    if (size && (fwrite(data, 1, size, txn->file) != size || ferror(txn->file))) {
        txn->failed = true;
        return ESP_FAIL;
    }
    txn->bytes += size;
    return ESP_OK;
}

esp_err_t claw_utils_file_txn_commit(claw_utils_file_txn_t txn)
{
    if (!txn) return ESP_ERR_INVALID_ARG;
    /* Even a zero-length write must be flushed, synced, closed and checked. */
    bool ok = !txn->failed && !ferror(txn->file) &&
              fflush(txn->file) == 0 && fsync(fileno(txn->file)) == 0;
    if (fclose(txn->file) != 0) ok = false;
    txn->file = NULL;
    if (!ok || !file_size_matches(txn->stage, txn->bytes)) {
        claw_utils_file_txn_abort(txn);
        return ESP_FAIL;
    }

    struct stat original;
    const int exists = regular_file_info(txn->path, &original);
    if (exists < 0) {
        claw_utils_file_txn_abort(txn);
        return ESP_FAIL;
    }
    /* FATFS rename does not replace an existing target. Always retain the
     * original under the owned directory before publishing the new file.
     * On any ambiguous namespace error, do not destroy recovery material. */
    if (exists == 1) {
        struct stat backup;
        if (regular_file_info(txn->backup, &backup) != 0 ||
            rename(txn->path, txn->backup) != 0 ||
            !file_size_matches(txn->backup, (uintmax_t)original.st_size)) {
            goto retained;
        }
    }
    struct stat current;
    if (regular_file_info(txn->path, &current) != 0) goto retained;
    if (rename(txn->stage, txn->path) != 0) {
        /* Restore only into an absent name. If the operation actually took
         * effect or another writer recreated the name, preserve both versions. */
        if (exists == 1 && regular_file_info(txn->path, &current) == 0 &&
            file_size_matches(txn->backup, (uintmax_t)original.st_size) &&
            rename(txn->backup, txn->path) == 0 &&
            file_size_matches(txn->path, (uintmax_t)original.st_size)) {
            claw_utils_file_txn_abort(txn);
            return ESP_FAIL;
        }
        goto retained;
    }
    txn->stage_owned = false;
    if (!file_size_matches(txn->path, txn->bytes)) goto retained;

    /* The new name is published. Do not turn a cleanup failure into a false
     * failed-write result, which could cause a retry of an already committed
     * operation. Leave the backup and lock directory for explicit review. */
    if (exists == 1 && unlink(txn->backup) != 0) {
        ESP_LOGW(TAG, "Published %s; backup retained in %s errno=%d", txn->path, txn->dir, errno);
    } else {
        remove_owned_stage(txn);
    }
    free(txn);
    return ESP_OK;

retained:
    ESP_LOGE(TAG, "Publication outcome uncertain for %s; recovery files retained in %s", txn->path, txn->dir);
    free(txn);
    return ESP_ERR_INVALID_STATE;
}

esp_err_t claw_utils_file_write_atomic(const char *path, const void *data, size_t size)
{
    if (!data && size) return ESP_ERR_INVALID_ARG;
    claw_utils_file_txn_t txn = NULL;
    esp_err_t err = claw_utils_file_txn_begin(path, &txn);
    if (err != ESP_OK) return err;
    err = claw_utils_file_txn_write(txn, data, size);
    if (err != ESP_OK) {
        claw_utils_file_txn_abort(txn);
        return err;
    }
    return claw_utils_file_txn_commit(txn);
}
