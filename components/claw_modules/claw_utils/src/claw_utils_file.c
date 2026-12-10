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
    bool create_only;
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

static esp_err_t txn_acquire(const char *path, claw_utils_file_txn_t *out)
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
    *out = txn;
    return ESP_OK;
}

static esp_err_t txn_begin(const char *path, claw_utils_file_txn_t *out, bool create_only)
{
    esp_err_t err = txn_acquire(path, out);
    if (err != ESP_OK) return err;
    claw_utils_file_txn_t txn = *out;
    *out = NULL;
    txn->create_only = create_only;
    if (create_only) {
        struct stat st;
        if (regular_file_info(txn->path, &st) != 0) {
            claw_utils_file_txn_abort(txn);
            return ESP_ERR_INVALID_STATE;
        }
    }
    int fd = open(txn->stage, O_WRONLY | O_CREAT | O_EXCL, create_only ? 0600 : 0666);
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

esp_err_t claw_utils_file_txn_begin(const char *path, claw_utils_file_txn_t *out)
{
    return txn_begin(path, out, false);
}

esp_err_t claw_utils_file_txn_begin_new(const char *path, claw_utils_file_txn_t *out)
{
    return txn_begin(path, out, true);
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

static bool name_absent(const char *path)
{
    struct stat st;
    return regular_file_info(path, &st) == 0;
}

static bool restore_backup(claw_utils_file_txn_t txn, uintmax_t bytes)
{
    return name_absent(txn->path) && file_size_matches(txn->backup, bytes) &&
           rename(txn->backup, txn->path) == 0 && file_size_matches(txn->path, bytes);
}

/* The caller owns the destination transaction and, for move, the source
 * transaction too. Publish by rename within the filesystem, never by unlinking
 * a live file. The stage and any original backup stay available on uncertainty. */
static esp_err_t txn_publish(claw_utils_file_txn_t txn, const char *source,
                             uintmax_t bytes, bool moving)
{
    struct stat original;
    const int exists = regular_file_info(txn->path, &original);
    if (exists < 0 || !file_size_matches(source, bytes)) goto failed;
    if (txn->create_only && exists != 0) {
        /* A competing creator appeared during staging. Never move or replace
         * its file. The owned stage is still unpublished and can be aborted. */
        claw_utils_file_txn_abort(txn);
        return ESP_ERR_INVALID_STATE;
    }

    if (exists == 1) {
        if (!name_absent(txn->backup) ||
            rename(txn->path, txn->backup) != 0 ||
            !file_size_matches(txn->backup, (uintmax_t)original.st_size)) {
            goto retained;
        }
    }
    if (!name_absent(txn->path)) goto retained;
    /* In particular, a FAT alias of the old destination can now be missing.
     * Restore the original rather than treating the alias as a distinct file. */
    if (!file_size_matches(source, bytes)) {
        if (exists == 1 && restore_backup(txn, (uintmax_t)original.st_size)) goto failed;
        goto retained;
    }
    if (rename(source, txn->path) != 0) {
        /* Restore only if the failed rename did not consume the source or
         * publish another destination. EXDEV is a failure, not copy+delete. */
        if (name_absent(txn->path) && file_size_matches(source, bytes) &&
            (exists == 0 || restore_backup(txn, (uintmax_t)original.st_size))) {
            goto failed;
        }
        goto retained;
    }
    txn->stage_owned = false;
    if (!file_size_matches(txn->path, bytes) || (moving && !name_absent(source))) goto retained;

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

failed:
    claw_utils_file_txn_abort(txn);
    return ESP_FAIL;
retained:
    ESP_LOGE(TAG, "Publication outcome uncertain for %s; recovery files retained in %s", txn->path, txn->dir);
    free(txn);
    return ESP_ERR_INVALID_STATE;
}

esp_err_t claw_utils_file_txn_commit(claw_utils_file_txn_t txn)
{
    if (!txn) return ESP_ERR_INVALID_ARG;
    /* Even a zero-length write must be flushed, synced, closed and checked. */
    bool ok = !txn->failed && !ferror(txn->file) &&
              fflush(txn->file) == 0 && fsync(fileno(txn->file)) == 0;
    if (fclose(txn->file) != 0) ok = false;
    txn->file = NULL;
    if (!ok) {
        claw_utils_file_txn_abort(txn);
        return ESP_FAIL;
    }
    return txn_publish(txn, txn->stage, txn->bytes, false);
}

esp_err_t claw_utils_file_move_atomic(const char *source, const char *destination)
{
    if (!source || !destination || strcmp(source, destination) == 0) return ESP_ERR_INVALID_ARG;
    struct stat st;
    if (regular_file_info(source, &st) != 1) return ESP_ERR_INVALID_ARG;
    claw_utils_file_txn_t src = NULL, dst = NULL;
    esp_err_t err = txn_acquire(source, &src);
    if (err != ESP_OK) return err;
    err = txn_acquire(destination, &dst);
    if (err != ESP_OK) {
        claw_utils_file_txn_abort(src);
        return err;
    }
    if (regular_file_info(src->path, &st) != 1) {
        claw_utils_file_txn_abort(dst);
        claw_utils_file_txn_abort(src);
        return ESP_FAIL;
    }
    err = txn_publish(dst, src->path, (uintmax_t)st.st_size, true);
    if (err == ESP_ERR_INVALID_STATE) {
        /* Do not release the source lease on an uncertain move. The two
         * transaction directories require explicit inspection/recovery. */
        ESP_LOGW(TAG, "Move outcome uncertain; source lease retained in %s", src->dir);
        free(src);
    } else {
        claw_utils_file_txn_abort(src);
    }
    return err;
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
