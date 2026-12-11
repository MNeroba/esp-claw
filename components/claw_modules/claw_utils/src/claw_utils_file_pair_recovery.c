/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_utils_file.h"

#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_log.h"
#include "claw_utils_file_pair_journal.h"

static const char *TAG = "claw_utils_pair_rec";

#define PAIR_RECOVER_PATH_MAX 512

typedef struct {
    char dir[PAIR_RECOVER_PATH_MAX];
    char target[2][PAIR_RECOVER_PATH_MAX];
    char stage[2][PAIR_RECOVER_PATH_MAX];
    char backup[2][PAIR_RECOVER_PATH_MAX];
    char journal[PAIR_RECOVER_PATH_MAX];
    uint8_t record[CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE];
    claw_utils_file_pair_journal_t parsed;
} pair_recover_ctx_t;

typedef struct {
    int state;          /* 0 absent, 1 regular, -1 ambiguous */
    uintmax_t size;
} pair_entry_state_t;

/* ESP-IDF FATFS has no symbolic links; hosts use lstat so a symlinked
 * artifact is rejected instead of followed. */
static int pair_lstat(const char *path, struct stat *st)
{
#ifdef ESP_PLATFORM
    return stat(path, st);
#else
    return lstat(path, st);
#endif
}

static pair_entry_state_t pair_state(const char *path)
{
    pair_entry_state_t result = {.state = 0, .size = 0};
    struct stat st;
    if (pair_lstat(path, &st) != 0) {
        result.state = errno == ENOENT ? 0 : -1;
        return result;
    }
    if (!S_ISREG(st.st_mode) || st.st_size < 0) {
        result.state = -1;
        return result;
    }
    result.state = 1;
    result.size = (uintmax_t)st.st_size;
    return result;
}

static bool pair_join(char *out, size_t out_size, const char *dir, const char *name)
{
    const int written = snprintf(out, out_size, "%s/%s", dir, name);
    return written > 0 && (size_t)written < out_size;
}

typedef enum {
    PAIR_CRC_MATCH = 0,
    PAIR_CRC_DIFFER = 1,
    PAIR_CRC_ERROR = 2,  /* Size mismatch or I/O failure; never guess. */
} pair_crc_result_t;

static pair_crc_result_t pair_crc_compare(const char *path, uintmax_t bytes, uint32_t crc)
{
    const pair_entry_state_t state = pair_state(path);
    if (state.state != 1 || state.size != bytes) return PAIR_CRC_DIFFER;
    FILE *file = fopen(path, "rb");
    if (!file) return PAIR_CRC_ERROR;
    uint8_t buffer[256];
    uint32_t running = 0xFFFFFFFFu;
    uintmax_t remaining = bytes;
    pair_crc_result_t result = PAIR_CRC_MATCH;
    while (remaining > 0) {
        const size_t want = remaining < sizeof(buffer) ? (size_t)remaining : sizeof(buffer);
        const size_t got = fread(buffer, 1, want, file);
        if (got != want) {
            result = PAIR_CRC_ERROR;
            break;
        }
        running = claw_utils_pair_crc_update(running, buffer, got);
        remaining -= got;
    }
    if (result == PAIR_CRC_MATCH && fgetc(file) != EOF) result = PAIR_CRC_ERROR;
    if (ferror(file)) result = PAIR_CRC_ERROR;
    if (fclose(file) != 0) result = PAIR_CRC_ERROR;
    if (result == PAIR_CRC_MATCH && (uint32_t)~running != crc) result = PAIR_CRC_DIFFER;
    return result;
}

static bool pair_backup_valid(const pair_recover_ctx_t *ctx, unsigned index)
{
    const bool existed = index == 0
                             ? (ctx->parsed.flags & CLAW_UTILS_PAIR_FLAG_FIRST_EXISTED) != 0
                             : (ctx->parsed.flags & CLAW_UTILS_PAIR_FLAG_SECOND_EXISTED) != 0;
    const pair_entry_state_t backup = pair_state(ctx->backup[index]);
    if (!existed) {
        /* A prior file did not exist, so no backup may appear. */
        return backup.state == 0;
    }
    return backup.state == 1 && backup.size == ctx->parsed.old_size[index];
}

/* A committed transaction may already have lost one or both backups during
 * interrupted cleanup; a backup that is still present must match the old
 * size. */
static bool pair_backup_optional_valid(const pair_recover_ctx_t *ctx, unsigned index)
{
    const pair_entry_state_t backup = pair_state(ctx->backup[index]);
    if (backup.state == 0) return true;
    return pair_backup_valid(ctx, index);
}

static bool pair_target_is_old(const pair_recover_ctx_t *ctx, unsigned index)
{
    const bool existed = index == 0
                             ? (ctx->parsed.flags & CLAW_UTILS_PAIR_FLAG_FIRST_EXISTED) != 0
                             : (ctx->parsed.flags & CLAW_UTILS_PAIR_FLAG_SECOND_EXISTED) != 0;
    const pair_entry_state_t target = pair_state(ctx->target[index]);
    if (!existed) return target.state == 0;
    if (target.state != 1 || target.size != ctx->parsed.old_size[index]) {
        return false;
    }
    /* With equal old/new sizes the staged CRC tells the two contents apart;
     * a read failure is neither state and must be retained. */
    if (target.size != ctx->parsed.new_size[index]) return true;
    return pair_crc_compare(ctx->target[index],
                            ctx->parsed.new_size[index],
                            ctx->parsed.new_crc[index]) == PAIR_CRC_DIFFER;
}

static bool pair_target_is_new(const pair_recover_ctx_t *ctx, unsigned index)
{
    return pair_crc_compare(ctx->target[index],
                            ctx->parsed.new_size[index],
                            ctx->parsed.new_crc[index]) == PAIR_CRC_MATCH;
}

/* Restore the exact prior bytes for one target.  A target holding a CRC
 * verified replacement is removed only when the journal proves it is ours:
 * a prior file was backed up, or the corresponding stage was consumed. */
static bool pair_restore_member(const pair_recover_ctx_t *ctx, unsigned index)
{
    if (pair_target_is_old(ctx, index)) return true;
    const bool existed = index == 0
                             ? (ctx->parsed.flags & CLAW_UTILS_PAIR_FLAG_FIRST_EXISTED) != 0
                             : (ctx->parsed.flags & CLAW_UTILS_PAIR_FLAG_SECOND_EXISTED) != 0;
    const pair_entry_state_t target = pair_state(ctx->target[index]);
    if (target.state == 1) {
        if (!pair_target_is_new(ctx, index)) return false;
        if (existed) {
            /* Prove the prior bytes still exist before removing the only live
             * copy of the replacement. */
            const pair_entry_state_t backup = pair_state(ctx->backup[index]);
            if (backup.state != 1 || backup.size != ctx->parsed.old_size[index]) {
                return false;
            }
        } else if (pair_state(ctx->stage[index]).state != 0) {
            /* Both the stage and a live target exist: do not guess which one
             * produced the target. */
            return false;
        }
        if (unlink(ctx->target[index]) != 0) return false;
    } else if (target.state < 0) {
        return false;
    }

    if (!existed) return true;
    const pair_entry_state_t backup = pair_state(ctx->backup[index]);
    if (backup.state != 1 || backup.size != ctx->parsed.old_size[index]) return false;
    if (rename(ctx->backup[index], ctx->target[index]) != 0) return false;
    const pair_entry_state_t restored = pair_state(ctx->target[index]);
    return restored.state == 1 && restored.size == ctx->parsed.old_size[index];
}

/* Prove a member can be restored before touching either live name. */
static bool pair_restore_possible(const pair_recover_ctx_t *ctx, unsigned index)
{
    if (pair_target_is_old(ctx, index)) return true;
    const bool existed = index == 0
                             ? (ctx->parsed.flags & CLAW_UTILS_PAIR_FLAG_FIRST_EXISTED) != 0
                             : (ctx->parsed.flags & CLAW_UTILS_PAIR_FLAG_SECOND_EXISTED) != 0;
    const pair_entry_state_t target = pair_state(ctx->target[index]);
    if (target.state < 0) return false;
    if (target.state == 1) {
        if (!pair_target_is_new(ctx, index)) return false;
        if (!existed && pair_state(ctx->stage[index]).state != 0) return false;
    }
    if (!existed) return true;
    const pair_entry_state_t backup = pair_state(ctx->backup[index]);
    return backup.state == 1 && backup.size == ctx->parsed.old_size[index];
}

static bool pair_restore_prior(const pair_recover_ctx_t *ctx)
{
    for (unsigned index = 0; index < 2; ++index) {
        if (!pair_restore_possible(ctx, index)) {
            ESP_LOGE(TAG, "Prior pair member %u cannot be restored", index);
            return false;
        }
    }
    for (int index = 1; index >= 0; --index) {
        if (!pair_restore_member(ctx, (unsigned)index)) {
            ESP_LOGE(TAG, "Cannot restore prior pair member %u", (unsigned)index);
            return false;
        }
    }
    return pair_target_is_old(ctx, 0) && pair_target_is_old(ctx, 1);
}

typedef struct {
    bool journal;
    bool stage[2];
    bool backup[2];
    bool any;
} pair_entries_t;

static bool pair_read_journal(pair_recover_ctx_t *ctx)
{
    const pair_entry_state_t journal = pair_state(ctx->journal);
    if (journal.state != 1 || journal.size != sizeof(ctx->record)) return false;
    FILE *file = fopen(ctx->journal, "rb");
    if (!file) return false;
    const size_t read = fread(ctx->record, 1, sizeof(ctx->record), file);
    bool ok = read == sizeof(ctx->record) && ferror(file) == 0;
    if (ok) ok = fgetc(file) == EOF && ferror(file) == 0;
    if (fclose(file) != 0) ok = false;
    return ok && claw_utils_file_pair_journal_decode(ctx->record, sizeof(ctx->record),
                                                     &ctx->parsed);
}

static esp_err_t pair_inspect_entries(const pair_recover_ctx_t *ctx, pair_entries_t *entries)
{
    memset(entries, 0, sizeof(*entries));
    DIR *dir = opendir(ctx->dir);
    if (!dir) return ESP_FAIL;
    bool bad = false;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            if (errno != 0) bad = true;
            break;
        }
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        if (strcmp(entry->d_name, CLAW_UTILS_PAIR_TXN_JOURNAL_NAME) == 0) {
            entries->journal = true;
        } else if (strcmp(entry->d_name, CLAW_UTILS_PAIR_TXN_STAGE0_NAME) == 0) {
            entries->stage[0] = true;
        } else if (strcmp(entry->d_name, CLAW_UTILS_PAIR_TXN_STAGE1_NAME) == 0) {
            entries->stage[1] = true;
        } else if (strcmp(entry->d_name, CLAW_UTILS_PAIR_TXN_BACKUP0_NAME) == 0) {
            entries->backup[0] = true;
        } else if (strcmp(entry->d_name, CLAW_UTILS_PAIR_TXN_BACKUP1_NAME) == 0) {
            entries->backup[1] = true;
        } else {
            bad = true;
        }
        entries->any = true;
    }
    if (closedir(dir) != 0) bad = true;
    if (bad) return ESP_ERR_INVALID_STATE;
    if (!entries->journal) return ESP_ERR_INVALID_STATE;
    for (unsigned i = 0; i < 2; ++i) {
        const char *paths[2] = {ctx->stage[i], ctx->backup[i]};
        const bool present[2] = {entries->stage[i], entries->backup[i]};
        for (unsigned j = 0; j < 2; ++j) {
            if (present[j] && pair_state(paths[j]).state != 1) {
                return ESP_ERR_INVALID_STATE;
            }
        }
    }
    return ESP_OK;
}

static esp_err_t pair_remove_metadata(const pair_recover_ctx_t *ctx, bool remove_backups,
                                      claw_utils_file_pair_recovery_t *out_action,
                                      claw_utils_file_pair_recovery_t action)
{
    /* Never delete a backup that does not prove the recorded prior size. */
    if (remove_backups &&
        (!pair_backup_optional_valid(ctx, 0) || !pair_backup_optional_valid(ctx, 1))) {
        return ESP_FAIL;
    }
    const char *paths[4] = {
        ctx->stage[0], ctx->stage[1],
        remove_backups ? ctx->backup[0] : NULL,
        remove_backups ? ctx->backup[1] : NULL,
    };
    for (unsigned i = 0; i < 4; ++i) {
        if (!paths[i]) continue;
        const pair_entry_state_t state = pair_state(paths[i]);
        if (state.state == 0) continue;
        if (state.state != 1 || unlink(paths[i]) != 0) return ESP_FAIL;
    }
    if (unlink(ctx->journal) != 0 && errno != ENOENT) return ESP_FAIL;
    if (rmdir(ctx->dir) != 0 && errno != ENOENT) return ESP_FAIL;
    if (out_action) *out_action = action;
    return ESP_OK;
}

static bool pair_build_paths(pair_recover_ctx_t *ctx,
                             const char *first_path, const char *second_path,
                             const claw_utils_pair_names_t *names)
{
    const int written = snprintf(ctx->dir, sizeof(ctx->dir), "%s%s", first_path,
                                 CLAW_UTILS_PAIR_TXN_DIR_SUFFIX);
    if (written < 0 || (size_t)written >= sizeof(ctx->dir)) return false;

    const char *first_slash = strrchr(first_path, '/');
    const char *second_slash = strrchr(second_path, '/');
    const size_t first_parent = first_slash ? (size_t)(first_slash - first_path) : 0;
    if (first_parent + 1 + names->first_name_len + 1 > sizeof(ctx->target[0]) ||
        first_parent + 1 + names->second_name_len + 1 > sizeof(ctx->target[1])) {
        return false;
    }
    if (first_parent > 0) {
        memcpy(ctx->target[0], first_path, first_parent);
        memcpy(ctx->target[1], first_path, first_parent);
        ctx->target[0][first_parent] = '/';
        ctx->target[1][first_parent] = '/';
    }
    memcpy(ctx->target[0] + (first_parent ? first_parent + 1 : 0),
           names->first_name, names->first_name_len + 1);
    memcpy(ctx->target[1] + (first_parent ? first_parent + 1 : 0),
           names->second_name, names->second_name_len + 1);
    /* The journal must agree with the caller-supplied second path too. */
    if (second_slash && (size_t)(second_slash - second_path) != first_parent) return false;

    return pair_join(ctx->journal, sizeof(ctx->journal), ctx->dir,
                     CLAW_UTILS_PAIR_TXN_JOURNAL_NAME) &&
           pair_join(ctx->stage[0], sizeof(ctx->stage[0]), ctx->dir,
                     CLAW_UTILS_PAIR_TXN_STAGE0_NAME) &&
           pair_join(ctx->stage[1], sizeof(ctx->stage[1]), ctx->dir,
                     CLAW_UTILS_PAIR_TXN_STAGE1_NAME) &&
           pair_join(ctx->backup[0], sizeof(ctx->backup[0]), ctx->dir,
                     CLAW_UTILS_PAIR_TXN_BACKUP0_NAME) &&
           pair_join(ctx->backup[1], sizeof(ctx->backup[1]), ctx->dir,
                     CLAW_UTILS_PAIR_TXN_BACKUP1_NAME);
}

static esp_err_t pair_recover_retained(claw_utils_file_pair_recovery_t *out_action)
{
    if (out_action) *out_action = CLAW_UTILS_FILE_PAIR_RETAINED;
    return ESP_ERR_INVALID_STATE;
}

esp_err_t claw_utils_file_pair_txn_recover(const char *first_path,
                                           const char *second_path,
                                           claw_utils_file_pair_recovery_t *out_action)
{
    if (out_action) *out_action = CLAW_UTILS_FILE_PAIR_RETAINED;
    claw_utils_pair_names_t names;
    esp_err_t err = claw_utils_pair_validate_paths(first_path, second_path, &names);
    if (err != ESP_OK) return err;

    pair_recover_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return ESP_ERR_NO_MEM;
    if (!pair_build_paths(ctx, first_path, second_path, &names)) {
        free(ctx);
        return ESP_ERR_INVALID_SIZE;
    }

    struct stat dir_st;
    if (pair_lstat(ctx->dir, &dir_st) != 0) {
        const int error = errno;
        free(ctx);
        return error == ENOENT ? ESP_ERR_NOT_FOUND : pair_recover_retained(out_action);
    }
    if (!S_ISDIR(dir_st.st_mode)) {
        free(ctx);
        return pair_recover_retained(out_action);
    }

    pair_entries_t entries;
    err = pair_inspect_entries(ctx, &entries);
    if (err != ESP_OK) {
        if (!entries.any && !entries.journal && err == ESP_ERR_INVALID_STATE) {
            /* Cleanup unlinked the journal last and then failed to remove the
             * empty directory.  No target is touched by this state. */
            if (rmdir(ctx->dir) == 0 || errno == ENOENT) {
                if (out_action) *out_action = CLAW_UTILS_FILE_PAIR_CLEANED_STALE;
                free(ctx);
                return ESP_OK;
            }
        }
        free(ctx);
        return pair_recover_retained(out_action);
    }
    if (!pair_read_journal(ctx)) {
        free(ctx);
        return pair_recover_retained(out_action);
    }
    if (strcmp(ctx->parsed.first_name, names.first_name) != 0 ||
        strcmp(ctx->parsed.second_name, names.second_name) != 0) {
        free(ctx);
        return pair_recover_retained(out_action);
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (pair_state(ctx->target[i]).state < 0) {
            free(ctx);
            return pair_recover_retained(out_action);
        }
    }

    const uint8_t phase = ctx->parsed.phase;
    const bool first_new = pair_target_is_new(ctx, 0);
    const bool second_new = pair_target_is_new(ctx, 1);
    const bool first_old = pair_target_is_old(ctx, 0);
    const bool second_old = pair_target_is_old(ctx, 1);
    const bool backups_valid = pair_backup_valid(ctx, 0) && pair_backup_valid(ctx, 1);
    const bool backups_acceptable =
        pair_backup_optional_valid(ctx, 0) && pair_backup_optional_valid(ctx, 1);

    /* STAGING proves this transaction has not renamed anything yet: PREPARED
     * is always journaled before the first rename.  Discard only our own
     * stage files and metadata; any backup already present is ambiguous. */
    if (phase == CLAW_UTILS_PAIR_PHASE_STAGING) {
        if (entries.backup[0] || entries.backup[1]) {
            free(ctx);
            return pair_recover_retained(out_action);
        }
        err = pair_remove_metadata(ctx, false, out_action,
                                   CLAW_UTILS_FILE_PAIR_CLEANED_ABORTED);
        free(ctx);
        return err;
    }

    /* Both names hold the staged replacement.  Before COMMITTED this is only
     * accepted when the prior pair is still fully backed up; a committed
     * journal may already have lost the backups during interrupted cleanup. */
    if (first_new && second_new &&
        (backups_valid ||
         (phase == CLAW_UTILS_PAIR_PHASE_COMMITTED && backups_acceptable))) {
        err = pair_remove_metadata(ctx, true, out_action,
                                   CLAW_UTILS_FILE_PAIR_CLEANED_COMMITTED);
        free(ctx);
        return err;
    }

    if (first_old && second_old && phase != CLAW_UTILS_PAIR_PHASE_COMMITTED) {
        /* Nothing of the replacement is live.  Duplicate backups left by an
         * interrupted rollback may be discarded only when they match the
         * recorded prior sizes; anything else is retained untouched. */
        if (!backups_acceptable) {
            free(ctx);
            return pair_recover_retained(out_action);
        }
        err = pair_remove_metadata(ctx, true, out_action,
                                   CLAW_UTILS_FILE_PAIR_CLEANED_ABORTED);
        free(ctx);
        return err;
    }

    /* Any earlier phase may still carry a rename that happened before its
     * journal update (the journal is advanced after each destructive step).
     * Restore only states that the artifacts prove; otherwise retain.  Every
     * present backup must prove a recorded prior size before any live target
     * is removed or replaced. */
    if (!pair_backup_optional_valid(ctx, 0) || !pair_backup_optional_valid(ctx, 1) ||
        !pair_restore_prior(ctx)) {
        free(ctx);
        return pair_recover_retained(out_action);
    }
    if (!pair_backup_optional_valid(ctx, 0) || !pair_backup_optional_valid(ctx, 1)) {
        free(ctx);
        return pair_recover_retained(out_action);
    }
    err = pair_remove_metadata(ctx, true, out_action,
                               CLAW_UTILS_FILE_PAIR_RESTORED);
    free(ctx);
    return err;
}
