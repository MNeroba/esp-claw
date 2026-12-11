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
    PAIR_READ_ERROR = -1,       /* stat/open/read failure; never a state. */
    PAIR_READ_ABSENT = 0,
    PAIR_READ_SIZE_MISMATCH = 1,
    PAIR_READ_OK = 2,
} pair_read_result_t;

/* Hash exactly expected_size bytes of one regular file into *out_crc.  The
 * fixed buffer keeps recovery's stack cost independent of the member size. */
static pair_read_result_t pair_read_crc(const char *path, uintmax_t expected_size,
                                        uint32_t *out_crc)
{
    const pair_entry_state_t state = pair_state(path);
    if (state.state < 0) return PAIR_READ_ERROR;
    if (state.state == 0) return PAIR_READ_ABSENT;
    if (state.size != expected_size) return PAIR_READ_SIZE_MISMATCH;
    FILE *file = fopen(path, "rb");
    if (!file) return PAIR_READ_ERROR;
    uint8_t buffer[CLAW_UTILS_PAIR_CRC_CHUNK_SIZE];
    uint32_t running = 0xFFFFFFFFu;
    uintmax_t remaining = expected_size;
    pair_read_result_t result = PAIR_READ_OK;
    while (remaining > 0) {
        const size_t want = remaining < sizeof(buffer) ? (size_t)remaining : sizeof(buffer);
        const size_t got = fread(buffer, 1, want, file);
        if (got != want) {
            result = PAIR_READ_ERROR;
            break;
        }
        running = claw_utils_pair_crc_update(running, buffer, got);
        remaining -= got;
    }
    if (result == PAIR_READ_OK && fgetc(file) != EOF) result = PAIR_READ_ERROR;
    if (ferror(file)) result = PAIR_READ_ERROR;
    if (fclose(file) != 0) result = PAIR_READ_ERROR;
    if (result == PAIR_READ_OK) *out_crc = (uint32_t)~running;
    return result;
}

typedef enum {
    PAIR_CRC_MATCH = 0,
    PAIR_CRC_DIFFER = 1,
    PAIR_CRC_ERROR = 2,  /* Read failure; never guess. */
} pair_crc_result_t;

static pair_crc_result_t pair_crc_compare(const char *path, uintmax_t bytes, uint32_t crc)
{
    uint32_t actual = 0;
    switch (pair_read_crc(path, bytes, &actual)) {
    case PAIR_READ_OK:
        return actual == crc ? PAIR_CRC_MATCH : PAIR_CRC_DIFFER;
    case PAIR_READ_ERROR:
        return PAIR_CRC_ERROR;
    case PAIR_READ_ABSENT:
    case PAIR_READ_SIZE_MISMATCH:
    default:
        return PAIR_CRC_DIFFER;
    }
}

static bool pair_member_existed(const pair_recover_ctx_t *ctx, unsigned index)
{
    return index == 0
               ? (ctx->parsed.flags & CLAW_UTILS_PAIR_FLAG_FIRST_EXISTED) != 0
               : (ctx->parsed.flags & CLAW_UTILS_PAIR_FLAG_SECOND_EXISTED) != 0;
}

/* How a live target relates to the journal.  PRIOR means the exact prior
 * content (or the proven prior absence) is present; REPLACEMENT means the
 * exact staged replacement is present.  Anything else is UNPROVEN/ERROR and
 * must never be modified or deleted. */
typedef enum {
    PAIR_TARGET_PRIOR = 0,
    PAIR_TARGET_REPLACEMENT,
    PAIR_TARGET_ABSENT,
    PAIR_TARGET_UNPROVEN,
    PAIR_TARGET_ERROR,
} pair_target_t;

static pair_target_t pair_target_classify(const pair_recover_ctx_t *ctx, unsigned index)
{
    const bool existed = pair_member_existed(ctx, index);
    const pair_entry_state_t target = pair_state(ctx->target[index]);
    if (target.state < 0) return PAIR_TARGET_ERROR;

    if (!existed) {
        if (target.state == 0) return PAIR_TARGET_PRIOR;
        switch (pair_crc_compare(ctx->target[index],
                                 ctx->parsed.new_size[index],
                                 ctx->parsed.new_crc[index])) {
        case PAIR_CRC_MATCH:
            return PAIR_TARGET_REPLACEMENT;
        case PAIR_CRC_ERROR:
            return PAIR_TARGET_ERROR;
        default:
            return PAIR_TARGET_UNPROVEN;
        }
    }
    if (target.state == 0) return PAIR_TARGET_ABSENT;

    if (claw_utils_file_pair_journal_has_old_crc(&ctx->parsed)) {
        /* v2: distinguish same-size old and new content by reading once and
         * comparing against both recorded CRCs.  "Not new" is not prior. */
        if (target.size == ctx->parsed.old_size[index] ||
            target.size == ctx->parsed.new_size[index]) {
            uint32_t actual = 0;
            const pair_read_result_t read =
                pair_read_crc(ctx->target[index], target.size, &actual);
            if (read == PAIR_READ_ERROR) return PAIR_TARGET_ERROR;
            if (read == PAIR_READ_OK) {
                if (target.size == ctx->parsed.old_size[index] &&
                    actual == ctx->parsed.old_crc[index]) {
                    return PAIR_TARGET_PRIOR;
                }
                if (target.size == ctx->parsed.new_size[index] &&
                    actual == ctx->parsed.new_crc[index]) {
                    return PAIR_TARGET_REPLACEMENT;
                }
            }
        }
        return PAIR_TARGET_UNPROVEN;
    }

    /* v1 carries only the staged CRC.  It can prove a replacement, but never
     * that arbitrary bytes are the prior ones; size alone is not evidence. */
    switch (pair_crc_compare(ctx->target[index],
                             ctx->parsed.new_size[index],
                             ctx->parsed.new_crc[index])) {
    case PAIR_CRC_MATCH:
        return PAIR_TARGET_REPLACEMENT;
    case PAIR_CRC_ERROR:
        return PAIR_TARGET_ERROR;
    default:
        return PAIR_TARGET_UNPROVEN;
    }
}

typedef enum {
    PAIR_BACKUP_ABSENT = 0,
    PAIR_BACKUP_VERIFIED,    /* v2: size and prior CRC both match. */
    PAIR_BACKUP_UNPROVEN,    /* Present, but not proved to be the prior bytes. */
    PAIR_BACKUP_ERROR,
} pair_backup_t;

static pair_backup_t pair_backup_classify(const pair_recover_ctx_t *ctx, unsigned index)
{
    const pair_entry_state_t backup = pair_state(ctx->backup[index]);
    if (backup.state < 0) return PAIR_BACKUP_ERROR;
    if (backup.state == 0) return PAIR_BACKUP_ABSENT;
    /* A prior member that did not exist has no legitimate backup. */
    if (!pair_member_existed(ctx, index)) return PAIR_BACKUP_UNPROVEN;
    if (!claw_utils_file_pair_journal_has_old_crc(&ctx->parsed)) {
        return PAIR_BACKUP_UNPROVEN;
    }
    switch (pair_crc_compare(ctx->backup[index],
                             ctx->parsed.old_size[index],
                             ctx->parsed.old_crc[index])) {
    case PAIR_CRC_MATCH:
        return PAIR_BACKUP_VERIFIED;
    case PAIR_CRC_ERROR:
        return PAIR_BACKUP_ERROR;
    default:
        return PAIR_BACKUP_UNPROVEN;
    }
}

/* The backup shape required while both renames are not yet known complete:
 * an existing prior member needs a content-verified backup, an absent prior
 * member needs no backup. */
static bool pair_backup_required_ok(const pair_recover_ctx_t *ctx, unsigned index,
                                    pair_backup_t state)
{
    return pair_member_existed(ctx, index) ? state == PAIR_BACKUP_VERIFIED
                                           : state == PAIR_BACKUP_ABSENT;
}

/* A committed transaction may already have lost backups during interrupted
 * cleanup; any backup that is still present must be content-verified. */
static bool pair_backup_acceptable(pair_backup_t state)
{
    return state == PAIR_BACKUP_ABSENT || state == PAIR_BACKUP_VERIFIED;
}

/* Prove both members can be restored before touching either live name. */
static bool pair_restore_preflight(const pair_recover_ctx_t *ctx,
                                   const pair_target_t targets[2])
{
    for (unsigned index = 0; index < 2; ++index) {
        const pair_backup_t backup = pair_backup_classify(ctx, index);
        switch (targets[index]) {
        case PAIR_TARGET_PRIOR:
            break;
        case PAIR_TARGET_REPLACEMENT:
            if (pair_member_existed(ctx, index)) {
                if (backup != PAIR_BACKUP_VERIFIED) return false;
            } else if (backup != PAIR_BACKUP_ABSENT ||
                       pair_state(ctx->stage[index]).state != 0) {
                /* Both a stage and a live target exist, or an unexpected
                 * backup does: do not guess which one produced the target. */
                return false;
            }
            break;
        case PAIR_TARGET_ABSENT:
            if (!pair_member_existed(ctx, index) ||
                backup != PAIR_BACKUP_VERIFIED) {
                return false;
            }
            break;
        default:
            return false;
        }
    }
    return true;
}

/* Restore one target.  A live replacement is removed only after its prior
 * bytes are content-verified in the backup; the backup is re-verified right
 * before it becomes the only live copy. */
static bool pair_restore_member(const pair_recover_ctx_t *ctx,
                                const pair_target_t targets[2], unsigned index)
{
    switch (targets[index]) {
    case PAIR_TARGET_PRIOR:
        return true;
    case PAIR_TARGET_REPLACEMENT:
        if (pair_state(ctx->target[index]).state != 1) return false;
        if (pair_member_existed(ctx, index)) {
            if (pair_backup_classify(ctx, index) != PAIR_BACKUP_VERIFIED) return false;
        } else if (pair_state(ctx->stage[index]).state != 0) {
            return false;
        }
        if (unlink(ctx->target[index]) != 0) return false;
        if (!pair_member_existed(ctx, index)) return true;
        if (pair_backup_classify(ctx, index) != PAIR_BACKUP_VERIFIED) return false;
        if (rename(ctx->backup[index], ctx->target[index]) != 0) return false;
        {
            const pair_entry_state_t restored = pair_state(ctx->target[index]);
            return restored.state == 1 &&
                   restored.size == ctx->parsed.old_size[index];
        }
    case PAIR_TARGET_ABSENT:
        if (!pair_member_existed(ctx, index) ||
            pair_backup_classify(ctx, index) != PAIR_BACKUP_VERIFIED) {
            return false;
        }
        if (rename(ctx->backup[index], ctx->target[index]) != 0) return false;
        {
            const pair_entry_state_t restored = pair_state(ctx->target[index]);
            return restored.state == 1 &&
                   restored.size == ctx->parsed.old_size[index];
        }
    default:
        return false;
    }
}

static bool pair_restore_prior(const pair_recover_ctx_t *ctx,
                               const pair_target_t targets[2])
{
    if (!pair_restore_preflight(ctx, targets)) {
        ESP_LOGE(TAG, "Prior pair cannot be restored from verified backups");
        return false;
    }
    for (int index = 1; index >= 0; --index) {
        if (!pair_restore_member(ctx, targets, (unsigned)index)) {
            ESP_LOGE(TAG, "Cannot restore prior pair member %u", (unsigned)index);
            return false;
        }
    }
    /* The restored names must now hash to the recorded prior content. */
    return pair_target_classify(ctx, 0) == PAIR_TARGET_PRIOR &&
           pair_target_classify(ctx, 1) == PAIR_TARGET_PRIOR;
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
    if (journal.state != 1) return false;
    /* Both wire versions are accepted, but each only at its exact length. */
    if (journal.size != (uintmax_t)CLAW_UTILS_PAIR_JOURNAL_V1_RECORD_SIZE &&
        journal.size != (uintmax_t)CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE) {
        return false;
    }
    FILE *file = fopen(ctx->journal, "rb");
    if (!file) return false;
    const size_t size = (size_t)journal.size;
    const size_t read = fread(ctx->record, 1, size, file);
    bool ok = read == size && ferror(file) == 0;
    if (ok) ok = fgetc(file) == EOF && ferror(file) == 0;
    if (fclose(file) != 0) ok = false;
    return ok && claw_utils_file_pair_journal_decode(ctx->record, size, &ctx->parsed);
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
    /* A v1 journal has no prior CRC, so a v1 backup can never be deleted as
     * if it were proven prior content: retain it (and the journal) instead. */
    if (remove_backups && !claw_utils_file_pair_journal_has_old_crc(&ctx->parsed)) {
        return ESP_FAIL;
    }
    /* Never delete a backup that does not prove the recorded prior size+CRC. */
    if (remove_backups &&
        (!pair_backup_acceptable(pair_backup_classify(ctx, 0)) ||
         !pair_backup_acceptable(pair_backup_classify(ctx, 1)))) {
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
    const bool old_crc_known = claw_utils_file_pair_journal_has_old_crc(&ctx->parsed);
    const pair_target_t targets[2] = {
        pair_target_classify(ctx, 0),
        pair_target_classify(ctx, 1),
    };
    const pair_backup_t backups[2] = {
        pair_backup_classify(ctx, 0),
        pair_backup_classify(ctx, 1),
    };
    const bool both_new = targets[0] == PAIR_TARGET_REPLACEMENT &&
                          targets[1] == PAIR_TARGET_REPLACEMENT;
    const bool both_prior = targets[0] == PAIR_TARGET_PRIOR &&
                            targets[1] == PAIR_TARGET_PRIOR;
    const bool backups_required_ok =
        pair_backup_required_ok(ctx, 0, backups[0]) &&
        pair_backup_required_ok(ctx, 1, backups[1]);
    const bool backups_acceptable =
        pair_backup_acceptable(backups[0]) && pair_backup_acceptable(backups[1]);
    const bool no_backups = backups[0] == PAIR_BACKUP_ABSENT &&
                            backups[1] == PAIR_BACKUP_ABSENT;

    /* STAGING proves this transaction has not renamed anything yet: PREPARED
     * is always journaled before the first rename.  Discard only our own
     * stage files and metadata; any backup already present is ambiguous. */
    if (phase == CLAW_UTILS_PAIR_PHASE_STAGING) {
        if (!no_backups) {
            free(ctx);
            return pair_recover_retained(out_action);
        }
        err = pair_remove_metadata(ctx, false, out_action,
                                   CLAW_UTILS_FILE_PAIR_CLEANED_ABORTED);
        free(ctx);
        return err;
    }

    /* Both names hold the staged replacement.  Before COMMITTED this is only
     * accepted when every existing prior member is still content-verified in
     * its backup; a committed journal may already have lost backups during an
     * interrupted cleanup. */
    if (both_new) {
        bool resolved;
        if (old_crc_known) {
            resolved = backups_required_ok ||
                       (phase == CLAW_UTILS_PAIR_PHASE_COMMITTED && backups_acceptable);
        } else {
            /* v1 can prove the new pair but not any prior backup.  Clean only
             * when no backup exists at all, so no v1 artifact is deleted. */
            const bool no_prior_member = !pair_member_existed(ctx, 0) &&
                                         !pair_member_existed(ctx, 1);
            resolved = no_backups &&
                       (phase == CLAW_UTILS_PAIR_PHASE_COMMITTED || no_prior_member);
        }
        if (resolved) {
            err = pair_remove_metadata(ctx, old_crc_known, out_action,
                                       CLAW_UTILS_FILE_PAIR_CLEANED_COMMITTED);
            free(ctx);
            return err;
        }
    }

    if (both_prior && phase != CLAW_UTILS_PAIR_PHASE_COMMITTED) {
        /* Nothing of the replacement is live.  For a v2 journal leftover
         * backups may be discarded only when each verifies the recorded prior
         * content; for v1 nothing is deleted unless no backup exists. */
        const bool cleanup_ok = old_crc_known ? backups_acceptable : no_backups;
        if (cleanup_ok) {
            err = pair_remove_metadata(ctx, old_crc_known, out_action,
                                       CLAW_UTILS_FILE_PAIR_CLEANED_ABORTED);
            free(ctx);
            return err;
        }
    }

    /* Any earlier phase may still carry a rename that happened before its
     * journal update (the journal is advanced after each destructive step).
     * Restoring prior bytes needs a content-verified backup, which only a v2
     * journal can provide.  v1 therefore stays RETAINED here, with every
     * artifact untouched, instead of guessing from size. */
    if (!old_crc_known) {
        free(ctx);
        return pair_recover_retained(out_action);
    }
    if (!pair_restore_prior(ctx, targets)) {
        free(ctx);
        return pair_recover_retained(out_action);
    }
    err = pair_remove_metadata(ctx, true, out_action, CLAW_UTILS_FILE_PAIR_RESTORED);
    free(ctx);
    return err;
}
