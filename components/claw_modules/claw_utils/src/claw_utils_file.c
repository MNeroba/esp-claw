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
#include "claw_utils_file_txn_journal.h"

static const char *TAG = "claw_utils_file";
#define TXN_SUFFIX CLAW_UTILS_TXN_DIR_SUFFIX
#define TXN_NEW "/" CLAW_UTILS_TXN_STAGE_NAME
#define TXN_OLD "/" CLAW_UTILS_TXN_BACKUP_NAME
#define TXN_JOURNAL "/" CLAW_UTILS_TXN_JOURNAL_NAME

#define TXN_PATH_COUNT 5

struct claw_utils_file_txn {
    FILE *file;
    char *path;
    char *dir;
    char *stage;
    char *backup;
    char *journal;
    char *target_name;
    uint64_t old_size;
    uint64_t new_size;
    size_t bytes;
    uint8_t phase;
    uint8_t journal_record[CLAW_UTILS_TXN_JOURNAL_RECORD_SIZE];
    bool stage_owned;
    bool backup_owned;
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

static bool write_full(int fd, const uint8_t *data, size_t size)
{
    size_t offset = 0;
    while (offset < size) {
        const ssize_t written = write(fd, data + offset, size - offset);
        if (written < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (written == 0) return false;
        offset += (size_t)written;
    }
    return true;
}

/* Create or replace the fixed-size journal record.  Creation is exclusive so
 * an existing name can never be adopted.  Updates are in-place roughly 291
 * byte writes; a torn update invalidates the CRC and recovery then retains
 * every artifact instead of guessing. */
static esp_err_t journal_write(claw_utils_file_txn_t txn, bool create, uint8_t phase)
{
    if (!txn || !claw_utils_txn_phase_is_valid(phase)) return ESP_ERR_INVALID_ARG;
    if (!claw_utils_file_txn_journal_encode(
            phase,
            txn->create_only ? (uint8_t)CLAW_UTILS_TXN_FLAG_CREATE_ONLY : 0u,
            txn->target_name, txn->old_size, txn->new_size,
            txn->journal_record, sizeof(txn->journal_record))) {
        return ESP_ERR_INVALID_SIZE;
    }

    int flags = O_WRONLY;
    if (create) flags |= O_CREAT | O_EXCL;
    const int fd = open(txn->journal, flags, 0600);
    if (fd < 0) return ESP_FAIL;

    esp_err_t err = ESP_OK;
    struct stat st;
    if (!create) {
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
            st.st_size != (off_t)sizeof(txn->journal_record)) {
            err = ESP_ERR_INVALID_STATE;
        } else if (lseek(fd, 0, SEEK_SET) != 0) {
            err = ESP_FAIL;
        }
    }
    if (err == ESP_OK && !write_full(fd, txn->journal_record, sizeof(txn->journal_record))) {
        err = ESP_FAIL;
    }
    if (err == ESP_OK && fsync(fd) != 0) {
        err = ESP_FAIL;
    }
    if (close(fd) != 0 && err == ESP_OK) {
        err = ESP_FAIL;
    }
    if (err != ESP_OK && create) {
        /* We created this journal name exclusively, so removing a partial
         * record is safe.  Do not recurse into anything else. */
        (void)unlink(txn->journal);
    }
    if (err == ESP_OK) txn->phase = phase;
    return err;
}

static bool unlink_checked(const char *path)
{
    if (unlink(path) == 0 || errno == ENOENT) return true;
    ESP_LOGW(TAG, "Cannot remove transaction file %s errno=%d", path, errno);
    return false;
}

/* Remove only entries this helper owns.  The directory is removed only after
 * the journal is gone; any unexpected entry (or an I/O error) leaves the
 * remaining metadata in place for explicit review. */
static void txn_release(claw_utils_file_txn_t txn, bool remove_stage, bool remove_backup)
{
    if (remove_stage && txn->stage_owned) {
        if (!unlink_checked(txn->stage)) return;
        txn->stage_owned = false;
    }
    if (!remove_backup && txn->backup_owned) {
        /* Abort never deletes the only preserved original. Keep the journal and
         * directory for explicit recovery instead. */
        ESP_LOGW(TAG, "Aborted transaction retains original backup in %s", txn->dir);
        return;
    }
    if (remove_backup && txn->backup_owned) {
        if (!unlink_checked(txn->backup)) return;
        txn->backup_owned = false;
    }
    if (!unlink_checked(txn->journal)) return;
    if (rmdir(txn->dir) != 0 && errno != ENOENT) {
        ESP_LOGW(TAG, "Transaction directory retained: %s errno=%d", txn->dir, errno);
    }
}

void claw_utils_file_txn_abort(claw_utils_file_txn_t txn)
{
    if (!txn) return;
    if (txn->file && fclose(txn->file) != 0) {
        ESP_LOGW(TAG, "Failed to close aborted stage %s errno=%d", txn->stage, errno);
    }
    txn->file = NULL;
    txn_release(txn, true, false);
    free(txn);
}

static esp_err_t txn_acquire(const char *path, bool create_only, claw_utils_file_txn_t *out)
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
    if (strlen(name) > CLAW_UTILS_TXN_JOURNAL_NAME_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    struct stat st;
    if (regular_file_info(path, &st) < 0) return ESP_ERR_INVALID_ARG;

    /* Allocate all publication paths before creating anything on disk. */
    const size_t extra = sizeof(TXN_SUFFIX) + sizeof(TXN_NEW) + sizeof(TXN_OLD) + sizeof(TXN_JOURNAL);
    if (len > SIZE_MAX - extra) return ESP_ERR_INVALID_SIZE;
    const size_t stride = len + extra;
    if (stride > (SIZE_MAX - sizeof(struct claw_utils_file_txn)) / TXN_PATH_COUNT) {
        return ESP_ERR_INVALID_SIZE;
    }
    claw_utils_file_txn_t txn = calloc(1, sizeof(*txn) + TXN_PATH_COUNT * stride);
    if (!txn) return ESP_ERR_NO_MEM;
    txn->path = txn->paths;
    txn->dir = txn->path + stride;
    txn->stage = txn->dir + stride;
    txn->backup = txn->stage + stride;
    txn->journal = txn->backup + stride;
    memcpy(txn->path, path, len + 1);
    snprintf(txn->dir, stride, "%s%s", path, TXN_SUFFIX);
    snprintf(txn->stage, stride, "%s%s", txn->dir, TXN_NEW);
    snprintf(txn->backup, stride, "%s%s", txn->dir, TXN_OLD);
    snprintf(txn->journal, stride, "%s%s", txn->dir, TXN_JOURNAL);
    txn->target_name = txn->path + (size_t)(name - path);
    txn->create_only = create_only;
    txn->phase = CLAW_UTILS_TXN_PHASE_STAGING;

    /* Exclusive mkdir is the per-target ownership boundary for this API.
     * Never adopt an existing name: it may be user data or recovery material.
     * Lazy acquisition deliberately does not inspect or recover the old
     * directory; boot-time explicit recovery (or the caller) must resolve it
     * first, otherwise a live target could be resurrected. */
    if (mkdir(txn->dir, 0775) != 0) {
        const int error = errno;
        ESP_LOGW(TAG, "Cannot acquire transaction %s errno=%d", txn->dir, error);
        free(txn);
        return error == EEXIST ? ESP_ERR_INVALID_STATE : ESP_FAIL;
    }

    /* The journal is created exclusively immediately after mkdir and before
     * any stage file exists.  Publication is forbidden without it. */
    esp_err_t err = journal_write(txn, true, CLAW_UTILS_TXN_PHASE_STAGING);
    if (err != ESP_OK) {
        (void)rmdir(txn->dir);  /* only succeeds when no foreign entry appeared */
        free(txn);
        return err;
    }
    *out = txn;
    return ESP_OK;
}

static esp_err_t txn_begin(const char *path, claw_utils_file_txn_t *out, bool create_only)
{
    esp_err_t err = txn_acquire(path, create_only, out);
    if (err != ESP_OK) return err;
    claw_utils_file_txn_t txn = *out;
    *out = NULL;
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
    const bool restored = name_absent(txn->path) && file_size_matches(txn->backup, bytes) &&
                          rename(txn->backup, txn->path) == 0 &&
                          file_size_matches(txn->path, bytes);
    if (restored) txn->backup_owned = false;
    return restored;
}

/* The caller owns the destination transaction and, for move, the source
 * transaction too. Publish by rename within the filesystem, never by unlinking
 * a live file. The stage and any original backup stay available on uncertainty.
 * The journal is durably recorded as PREPARED before the first rename and is
 * advanced before any later destructive step. */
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

    txn->old_size = exists == 1 ? (uint64_t)original.st_size : 0;
    txn->new_size = bytes;
    if (journal_write(txn, false, CLAW_UTILS_TXN_PHASE_PREPARED) != ESP_OK) {
        /* Nothing has been renamed yet. Abort the owned stage; the live target
         * was never touched. */
        claw_utils_file_txn_abort(txn);
        return ESP_FAIL;
    }

    if (exists == 1) {
        if (!name_absent(txn->backup) ||
            rename(txn->path, txn->backup) != 0 ||
            !file_size_matches(txn->backup, (uintmax_t)original.st_size)) {
            goto retained;
        }
        txn->backup_owned = true;
        if (journal_write(txn, false, CLAW_UTILS_TXN_PHASE_BACKED_UP) != ESP_OK) {
            /* The original is still only in "old". Try to put it back before
             * aborting; if that cannot be proven, retain every artifact. */
            if (restore_backup(txn, (uintmax_t)original.st_size)) goto failed;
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

    /* The new name is published and verified. Record the commit before
     * cleanup; if the journal update cannot be completed, keep old/journal for
     * explicit recovery rather than reporting a failed write that could cause
     * a blind replay. */
    if (journal_write(txn, false, CLAW_UTILS_TXN_PHASE_COMMITTED) != ESP_OK) {
        ESP_LOGW(TAG, "Published %s; transaction metadata retained in %s", txn->path, txn->dir);
        free(txn);
        return ESP_OK;
    }

    /* Do not turn a cleanup failure into a false failed-write result, which
     * could cause a retry of an already committed operation. */
    txn_release(txn, false, true);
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
    esp_err_t err = txn_acquire(source, false, &src);
    if (err != ESP_OK) return err;
    err = txn_acquire(destination, false, &dst);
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
