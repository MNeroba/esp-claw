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
#include "claw_utils_file_pair_journal.h"

static const char *TAG = "claw_utils_pair";

#define PAIR_PATH_COUNT 8
#define PAIR_PATH_SLACK 32

static const char *const s_stage_names[2] = {
    CLAW_UTILS_PAIR_TXN_STAGE0_NAME,
    CLAW_UTILS_PAIR_TXN_STAGE1_NAME,
};
static const char *const s_backup_names[2] = {
    CLAW_UTILS_PAIR_TXN_BACKUP0_NAME,
    CLAW_UTILS_PAIR_TXN_BACKUP1_NAME,
};

struct claw_utils_file_pair_txn {
    FILE *file[2];
    char *first_path;
    char *second_path;
    char *dir;
    char *journal;
    char *stage[2];
    char *backup[2];
    const char *first_name;
    const char *second_name;
    uint64_t bytes[2];
    uint64_t old_size[2];
    uint32_t old_crc[2];
    uint32_t crc[2];
    uint8_t phase;
    uint8_t flags;
    uint8_t journal_record[CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE];
    bool stage_owned[2];
    bool backup_owned[2];
    bool published[2];
    bool existed[2];
    bool failed[2];
    char paths[];
};

/* ESP-IDF FATFS has no symbolic links; hosts use lstat so a symlinked
 * transaction artifact is rejected instead of followed. */
static int pair_lstat(const char *path, struct stat *st)
{
#ifdef ESP_PLATFORM
    return stat(path, st);
#else
    return lstat(path, st);
#endif
}

/* Distinguish a missing name from an inaccessible, symlinked or non-regular
 * entry: only plain regular files are eligible pair members. */
static int pair_file_info(const char *path, struct stat *st)
{
    if (pair_lstat(path, st) == 0) {
        return S_ISREG(st->st_mode) && st->st_size >= 0 ? 1 : -1;
    }
    return errno == ENOENT ? 0 : -1;
}

static bool pair_size_matches(const char *path, uintmax_t bytes)
{
    struct stat st;
    return pair_file_info(path, &st) == 1 && (uintmax_t)st.st_size == bytes;
}

static bool pair_name_absent(const char *path)
{
    struct stat st;
    return pair_file_info(path, &st) == 0;
}

static bool pair_write_full(int fd, const uint8_t *data, size_t size)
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

static bool pair_unlink_checked(const char *path)
{
    if (unlink(path) == 0 || errno == ENOENT) return true;
    ESP_LOGW(TAG, "Cannot remove pair transaction file %s errno=%d", path, errno);
    return false;
}

/* Hash exactly the bytes currently stored at path.  A size mismatch, read
 * error or trailing byte is a failure, never a partial CRC.  The fixed buffer
 * keeps the commit/recovery stack cost independent of the file size. */
static bool pair_file_crc(const char *path, uintmax_t bytes, uint32_t *out_crc)
{
    struct stat st;
    if (!out_crc || pair_file_info(path, &st) != 1 || (uintmax_t)st.st_size != bytes) {
        return false;
    }
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    uint8_t buffer[CLAW_UTILS_PAIR_CRC_CHUNK_SIZE];
    uint32_t running = 0xFFFFFFFFu;
    uintmax_t remaining = bytes;
    bool ok = true;
    while (remaining > 0) {
        const size_t want = remaining < sizeof(buffer) ? (size_t)remaining : sizeof(buffer);
        const size_t got = fread(buffer, 1, want, file);
        if (got != want) {
            ok = false;
            break;
        }
        running = claw_utils_pair_crc_update(running, buffer, got);
        remaining -= got;
    }
    if (ok && fgetc(file) != EOF) ok = false;
    if (ferror(file)) ok = false;
    if (fclose(file) != 0) ok = false;
    if (ok) *out_crc = (uint32_t)~running;
    return ok;
}

/* Verify size and content.  The CRC catches a same-size torn/corrupt rename
 * before the pair is reported as published, and later tells recovery whether
 * a same-size target holds the staged replacement or the prior bytes. */
static bool pair_content_matches(const char *path, uintmax_t bytes, uint32_t crc)
{
    uint32_t actual = 0;
    return pair_file_crc(path, bytes, &actual) && actual == crc;
}

/* A backup proves the recorded prior bytes only when both the size and the
 * prior CRC match.  A prior name that did not exist must have no backup. */
static bool pair_backup_matches(const claw_utils_file_pair_txn_t pair, unsigned index)
{
    if (!pair->existed[index]) return pair_name_absent(pair->backup[index]);
    return pair_content_matches(pair->backup[index], pair->old_size[index],
                                pair->old_crc[index]);
}

static esp_err_t pair_journal_write(claw_utils_file_pair_txn_t pair, bool create, uint8_t phase)
{
    if (!pair || !claw_utils_pair_phase_is_valid(phase)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!claw_utils_file_pair_journal_encode(
            phase, pair->flags,
            pair->first_name, pair->second_name,
            pair->old_size[0], pair->old_crc[0], pair->bytes[0], pair->crc[0],
            pair->old_size[1], pair->old_crc[1], pair->bytes[1], pair->crc[1],
            pair->journal_record, sizeof(pair->journal_record))) {
        return ESP_ERR_INVALID_SIZE;
    }

    int flags = O_WRONLY;
    if (create) flags |= O_CREAT | O_EXCL;
    const int fd = open(pair->journal, flags, 0600);
    if (fd < 0) return ESP_FAIL;

    esp_err_t err = ESP_OK;
    struct stat st;
    if (!create) {
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
            st.st_size != (off_t)sizeof(pair->journal_record)) {
            err = ESP_ERR_INVALID_STATE;
        } else if (lseek(fd, 0, SEEK_SET) != 0) {
            err = ESP_FAIL;
        }
    }
    if (err == ESP_OK && !pair_write_full(fd, pair->journal_record, sizeof(pair->journal_record))) {
        err = ESP_FAIL;
    }
    if (err == ESP_OK && fsync(fd) != 0) {
        err = ESP_FAIL;
    }
    if (close(fd) != 0 && err == ESP_OK) {
        err = ESP_FAIL;
    }
    if (err != ESP_OK && create) {
        /* We created this exact name exclusively, so removing a partial record
         * cannot affect another writer. */
        (void)unlink(pair->journal);
    }
    if (err == ESP_OK) pair->phase = phase;
    return err;
}

/* Remove only entries owned by an unpublished transaction.  The journal is
 * removed last; any failure leaves the evidence for explicit recovery. */
static void pair_discard_unpublished(claw_utils_file_pair_txn_t pair)
{
    for (unsigned i = 0; i < 2; ++i) {
        if (pair->stage_owned[i]) {
            if (!pair_unlink_checked(pair->stage[i])) return;
            pair->stage_owned[i] = false;
        }
    }
    if (!pair_unlink_checked(pair->journal)) return;
    if (rmdir(pair->dir) != 0 && errno != ENOENT) {
        ESP_LOGW(TAG, "Pair transaction directory retained: %s errno=%d", pair->dir, errno);
    }
}

/* Restore one target to its pre-publication state.  The caller has already
 * verified the journal; the target is changed only when it is provably the
 * staged replacement and the prior bytes are provably present in a backup. */
static bool pair_restore_target(claw_utils_file_pair_txn_t pair, unsigned index)
{
    const char *target = index == 0 ? pair->first_path : pair->second_path;
    struct stat st;
    int target_state = pair_file_info(target, &st);
    if (target_state < 0) return false;

    if (target_state == 0) {
        if (!pair->existed[index]) return true;
        if (!pair_backup_matches(pair, index)) return false;
        if (rename(pair->backup[index], target) != 0 ||
            !pair_size_matches(target, pair->old_size[index])) {
            return false;
        }
        pair->backup_owned[index] = false;
        return true;
    }

    /* Equal old/new sizes are distinguished by the recorded old_crc and
     * new_crc.  "Not the new content" is not enough: a same-size stale or
     * corrupt file must not be mistaken for the prior bytes. */
    if (pair->existed[index] &&
        pair_content_matches(target, pair->old_size[index], pair->old_crc[index])) {
        return true;  /* Already the prior bytes. */
    }
    if (!pair_content_matches(target, pair->bytes[index], pair->crc[index])) {
        return false;
    }

    /* The target holds our staged replacement.  Remove it only when the
     * replacement is provably ours: the prior file is content-verified in the
     * backup, or no prior file existed at all. */
    if (pair->existed[index] && !pair_backup_matches(pair, index)) return false;
    if (unlink(target) != 0) return false;
    pair->published[index] = false;
    if (!pair->existed[index]) return true;
    /* Re-verify immediately before consuming the only prior copy. */
    if (!pair_backup_matches(pair, index)) return false;
    if (rename(pair->backup[index], target) != 0 ||
        !pair_size_matches(target, pair->old_size[index])) {
        return false;
    }
    pair->backup_owned[index] = false;
    return true;
}

/* Remove a backup only when it is absent or still proves the recorded prior
 * bytes.  A present but unverifiable backup is retained as ambiguous. */
static bool pair_drop_backup(claw_utils_file_pair_txn_t pair, unsigned index)
{
    struct stat st;
    const int backup_state = pair_file_info(pair->backup[index], &st);
    if (backup_state < 0) return false;
    if (backup_state == 0) {
        pair->backup_owned[index] = false;
        return true;
    }
    if (!pair_backup_matches(pair, index)) {
        ESP_LOGW(TAG, "Pair backup %s does not prove prior content; retained",
                 pair->backup[index]);
        return false;
    }
    if (!pair_unlink_checked(pair->backup[index])) return false;
    pair->backup_owned[index] = false;
    return true;
}

/* Return both targets to the prior pair, then remove owned metadata.  False
 * means the outcome is unproven: every remaining artifact is retained. */
static bool pair_rollback(claw_utils_file_pair_txn_t pair)
{
    for (int index = 1; index >= 0; --index) {
        if (!pair_restore_target(pair, (unsigned)index)) {
            ESP_LOGE(TAG, "Cannot restore prior pair member %s", index == 0 ? pair->first_path : pair->second_path);
            return false;
        }
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (!pair_drop_backup(pair, i)) return false;
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (pair->stage_owned[i]) {
            if (!pair_unlink_checked(pair->stage[i])) return false;
            pair->stage_owned[i] = false;
        }
    }
    if (!pair_unlink_checked(pair->journal)) return false;
    if (rmdir(pair->dir) != 0 && errno != ENOENT) {
        ESP_LOGW(TAG, "Restored pair but transaction directory retained: %s errno=%d", pair->dir, errno);
        return false;
    }
    return true;
}

/* Remove a verified committed transaction's backups and metadata.  Cleanup
 * failure is retained, never turned into a failed-write result. */
static void pair_release(claw_utils_file_pair_txn_t pair)
{
    for (unsigned i = 0; i < 2; ++i) {
        if (pair->stage_owned[i]) {
            if (!pair_unlink_checked(pair->stage[i])) return;
            pair->stage_owned[i] = false;
        }
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (!pair_drop_backup(pair, i)) return;
    }
    if (!pair_unlink_checked(pair->journal)) return;
    if (rmdir(pair->dir) != 0 && errno != ENOENT) {
        ESP_LOGW(TAG, "Published pair; transaction directory retained: %s errno=%d", pair->dir, errno);
    }
}

static bool pair_join_path(char *out, size_t out_size, const char *dir, const char *name)
{
    const int written = snprintf(out, out_size, "%s/%s", dir, name);
    return written > 0 && (size_t)written < out_size;
}

static esp_err_t pair_paths_alloc(const char *first_path, const char *second_path,
                                  claw_utils_pair_names_t *names,
                                  claw_utils_file_pair_txn_t *out_pair)
{
    *out_pair = NULL;
    esp_err_t err = claw_utils_pair_validate_paths(first_path, second_path, names);
    if (err != ESP_OK) return err;

    const size_t first_len = strlen(first_path);
    const size_t second_len = strlen(second_path);
    const size_t base = first_len > second_len ? first_len : second_len;
    if (base > SIZE_MAX - PAIR_PATH_SLACK) return ESP_ERR_INVALID_SIZE;
    const size_t stride = base + PAIR_PATH_SLACK;
    if (stride > (SIZE_MAX - sizeof(struct claw_utils_file_pair_txn)) / PAIR_PATH_COUNT) {
        return ESP_ERR_INVALID_SIZE;
    }

    claw_utils_file_pair_txn_t pair =
        calloc(1, sizeof(*pair) + PAIR_PATH_COUNT * stride);
    if (!pair) return ESP_ERR_NO_MEM;

    pair->first_path = pair->paths;
    pair->second_path = pair->first_path + stride;
    pair->dir = pair->second_path + stride;
    pair->journal = pair->dir + stride;
    pair->stage[0] = pair->journal + stride;
    pair->stage[1] = pair->stage[0] + stride;
    pair->backup[0] = pair->stage[1] + stride;
    pair->backup[1] = pair->backup[0] + stride;

    memcpy(pair->first_path, first_path, first_len + 1);
    memcpy(pair->second_path, second_path, second_len + 1);
    pair->first_name = pair->first_path + (size_t)(names->first_name - first_path);
    pair->second_name = pair->second_path + (size_t)(names->second_name - second_path);
    pair->crc[0] = 0xFFFFFFFFu;
    pair->crc[1] = 0xFFFFFFFFu;

    const int dir_len = snprintf(pair->dir, stride, "%s%s", first_path,
                                 CLAW_UTILS_PAIR_TXN_DIR_SUFFIX);
    if (dir_len < 0 || (size_t)dir_len >= stride ||
        !pair_join_path(pair->journal, stride, pair->dir, CLAW_UTILS_PAIR_TXN_JOURNAL_NAME) ||
        !pair_join_path(pair->stage[0], stride, pair->dir, s_stage_names[0]) ||
        !pair_join_path(pair->stage[1], stride, pair->dir, s_stage_names[1]) ||
        !pair_join_path(pair->backup[0], stride, pair->dir, s_backup_names[0]) ||
        !pair_join_path(pair->backup[1], stride, pair->dir, s_backup_names[1])) {
        free(pair);
        return ESP_ERR_INVALID_SIZE;
    }
    *out_pair = pair;
    return ESP_OK;
}

static esp_err_t pair_open_stage(claw_utils_file_pair_txn_t pair, unsigned index)
{
    const int fd = open(pair->stage[index], O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (fd < 0) return ESP_FAIL;
    pair->stage_owned[index] = true;
    pair->file[index] = fdopen(fd, "wb");
    if (!pair->file[index]) {
        close(fd);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static bool pair_publish_target(claw_utils_file_pair_txn_t pair, unsigned index)
{
    const char *target = index == 0 ? pair->first_path : pair->second_path;
    if (!pair_name_absent(target)) return false;
    if (!pair_size_matches(pair->stage[index], pair->bytes[index])) return false;
    if (rename(pair->stage[index], target) != 0) return false;
    pair->stage_owned[index] = false;
    pair->published[index] = true;
    return pair_content_matches(target, pair->bytes[index], pair->crc[index]);
}

/* Move the prior target aside before its stage is published.  The moved file
 * must still hash to the prior CRC recorded in the journal; a concurrent
 * writer therefore turns the transaction into a retained, never a guessed,
 * state.  Returns false when the operation cannot be proven. */
static bool pair_backup_target(claw_utils_file_pair_txn_t pair, unsigned index)
{
    if (!pair->existed[index]) return true;
    const char *target = index == 0 ? pair->first_path : pair->second_path;
    if (!pair_name_absent(pair->backup[index])) return false;
    if (rename(target, pair->backup[index]) != 0) return false;
    if (!pair_content_matches(pair->backup[index], pair->old_size[index],
                              pair->old_crc[index])) {
        return false;
    }
    pair->backup_owned[index] = true;
    return true;
}

static esp_err_t pair_publish(claw_utils_file_pair_txn_t pair)
{
    for (unsigned i = 0; i < 2; ++i) {
        struct stat st;
        const char *target = i == 0 ? pair->first_path : pair->second_path;
        const int exists = pair_file_info(target, &st);
        if (exists < 0) {
            pair_discard_unpublished(pair);
            free(pair);
            return ESP_FAIL;
        }
        pair->existed[i] = exists == 1;
        pair->old_size[i] = exists == 1 ? (uint64_t)st.st_size : 0;
        pair->old_crc[i] = 0;
        /* The prior bytes are read once before the PREPARED record so a
         * same-size stale backup can never be accepted as prior content.  An
         * unreadable prior file fails the publication before any rename. */
        if (exists == 1 &&
            !pair_file_crc(target, pair->old_size[i], &pair->old_crc[i])) {
            ESP_LOGE(TAG, "Cannot read prior pair member %s for CRC", target);
            pair_discard_unpublished(pair);
            free(pair);
            return ESP_FAIL;
        }
        pair->flags |= exists == 1
                           ? (i == 0 ? CLAW_UTILS_PAIR_FLAG_FIRST_EXISTED
                                     : CLAW_UTILS_PAIR_FLAG_SECOND_EXISTED)
                           : 0;
    }

    /* Nothing is renamed before both stages and the exact prior names, sizes
     * and content CRCs are durably recorded. */
    if (pair_journal_write(pair, false, CLAW_UTILS_PAIR_PHASE_PREPARED) != ESP_OK) {
        pair_discard_unpublished(pair);
        free(pair);
        return ESP_FAIL;
    }

    for (unsigned i = 0; i < 2; ++i) {
        if (!pair_backup_target(pair, i)) goto rollback;
        if (pair_journal_write(pair, false,
                               i == 0 ? CLAW_UTILS_PAIR_PHASE_FIRST_BACKED_UP
                                      : CLAW_UTILS_PAIR_PHASE_SECOND_BACKED_UP) != ESP_OK) {
            goto rollback;
        }
        if (!pair_publish_target(pair, i)) goto rollback;
        if (pair_journal_write(pair, false,
                               i == 0 ? CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED
                                      : CLAW_UTILS_PAIR_PHASE_COMMITTED) != ESP_OK) {
            if (i == 1) {
                /* Both names are published and content-verified.  Retaining
                 * the metadata lets recovery confirm and clean this state;
                 * reporting a failure here could trigger a blind rewrite. */
                ESP_LOGW(TAG, "Published pair; transaction metadata retained in %s", pair->dir);
                free(pair);
                return ESP_OK;
            }
            goto rollback;
        }
    }

    pair_release(pair);
    free(pair);
    return ESP_OK;

rollback:
    if (pair_rollback(pair)) {
        free(pair);
        return ESP_FAIL;
    }
    ESP_LOGE(TAG, "Pair publication outcome uncertain; recovery files retained in %s", pair->dir);
    free(pair);
    return ESP_ERR_INVALID_STATE;
}

esp_err_t claw_utils_file_pair_txn_begin(const char *first_path,
                                         const char *second_path,
                                         claw_utils_file_pair_txn_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    *out = NULL;

    claw_utils_pair_names_t names;
    claw_utils_file_pair_txn_t pair = NULL;
    esp_err_t err = pair_paths_alloc(first_path, second_path, &names, &pair);
    if (err != ESP_OK) return err;

    if (mkdir(pair->dir, 0775) != 0) {
        const int error = errno;
        ESP_LOGW(TAG, "Cannot acquire pair transaction %s errno=%d", pair->dir, error);
        free(pair);
        return error == EEXIST ? ESP_ERR_INVALID_STATE : ESP_FAIL;
    }
    err = pair_journal_write(pair, true, CLAW_UTILS_PAIR_PHASE_STAGING);
    if (err != ESP_OK) {
        (void)rmdir(pair->dir);
        free(pair);
        return err;
    }
    for (unsigned i = 0; i < 2; ++i) {
        err = pair_open_stage(pair, i);
        if (err != ESP_OK) {
            for (unsigned j = 0; j < 2; ++j) {
                if (pair->file[j] && fclose(pair->file[j]) != 0) {
                    ESP_LOGW(TAG, "Failed to close aborted pair stage");
                }
                pair->file[j] = NULL;
            }
            pair_discard_unpublished(pair);
            free(pair);
            return err;
        }
    }
    *out = pair;
    return ESP_OK;
}

esp_err_t claw_utils_file_pair_txn_write(claw_utils_file_pair_txn_t pair,
                                         unsigned index,
                                         const void *data, size_t size)
{
    if (!pair || index > 1 || !pair->file[index] || pair->failed[index]) {
        return ESP_ERR_INVALID_STATE;
    }
    if ((!data && size) || size > SIZE_MAX - pair->bytes[index]) {
        pair->failed[index] = true;
        return ESP_ERR_INVALID_ARG;
    }
    if (size && (fwrite(data, 1, size, pair->file[index]) != size ||
                 ferror(pair->file[index]))) {
        pair->failed[index] = true;
        return ESP_FAIL;
    }
    pair->crc[index] = claw_utils_pair_crc_update(pair->crc[index], data, size);
    pair->bytes[index] += size;
    return ESP_OK;
}

esp_err_t claw_utils_file_pair_txn_commit(claw_utils_file_pair_txn_t pair)
{
    if (!pair) return ESP_ERR_INVALID_ARG;
    for (unsigned i = 0; i < 2; ++i) {
        if (!pair->file[i] || pair->failed[i]) {
            claw_utils_file_pair_txn_abort(pair);
            return ESP_FAIL;
        }
    }

    bool ok = true;
    for (unsigned i = 0; i < 2; ++i) {
        if (fflush(pair->file[i]) != 0 || fsync(fileno(pair->file[i])) != 0) ok = false;
        if (fclose(pair->file[i]) != 0) ok = false;
        pair->file[i] = NULL;
    }
    if (!ok) {
        claw_utils_file_pair_txn_abort(pair);
        return ESP_FAIL;
    }
    pair->crc[0] = ~pair->crc[0];
    pair->crc[1] = ~pair->crc[1];
    return pair_publish(pair);
}

void claw_utils_file_pair_txn_abort(claw_utils_file_pair_txn_t pair)
{
    if (!pair) return;
    for (unsigned i = 0; i < 2; ++i) {
        if (pair->file[i] && fclose(pair->file[i]) != 0) {
            ESP_LOGW(TAG, "Failed to close aborted pair stage %s", pair->stage[i]);
        }
        pair->file[i] = NULL;
    }
    if (pair->published[0] || pair->published[1] ||
        pair->backup_owned[0] || pair->backup_owned[1]) {
        if (!pair_rollback(pair)) {
            ESP_LOGE(TAG, "Aborted pair outcome uncertain; artifacts retained in %s", pair->dir);
        }
    } else {
        pair_discard_unpublished(pair);
    }
    free(pair);
}

esp_err_t claw_utils_file_pair_publish(const char *first_path,
                                       const void *first_data, size_t first_size,
                                       const char *second_path,
                                       const void *second_data, size_t second_size)
{
    if ((!first_data && first_size) || (!second_data && second_size)) {
        return ESP_ERR_INVALID_ARG;
    }
    claw_utils_file_pair_txn_t pair = NULL;
    esp_err_t err = claw_utils_file_pair_txn_begin(first_path, second_path, &pair);
    if (err != ESP_OK) return err;
    err = claw_utils_file_pair_txn_write(pair, 0, first_data, first_size);
    if (err == ESP_OK) {
        err = claw_utils_file_pair_txn_write(pair, 1, second_data, second_size);
    }
    if (err != ESP_OK) {
        claw_utils_file_pair_txn_abort(pair);
        return err;
    }
    return claw_utils_file_pair_txn_commit(pair);
}
