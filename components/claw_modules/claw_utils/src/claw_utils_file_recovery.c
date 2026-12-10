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

#include "claw_utils_file_txn_journal.h"

#define TXN_PATH_MAX 512


typedef enum {
    FILE_STATE_ABSENT = 0,
    FILE_STATE_REGULAR = 1,
    FILE_STATE_AMBIGUOUS = -1,
} file_state_t;

typedef struct {
    char dir[TXN_PATH_MAX];
    char target[TXN_PATH_MAX];
    char stage[TXN_PATH_MAX];
    char backup[TXN_PATH_MAX];
    char journal[TXN_PATH_MAX];
    uint8_t record[CLAW_UTILS_TXN_JOURNAL_RECORD_SIZE];
} recover_ctx_t;

static file_state_t file_state(const char *path, uintmax_t *size)
{
    struct stat st;
    if (stat(path, &st) != 0) {
        return errno == ENOENT ? FILE_STATE_ABSENT : FILE_STATE_AMBIGUOUS;
    }
    if (!S_ISREG(st.st_mode) || st.st_size < 0) return FILE_STATE_AMBIGUOUS;
    if (size) *size = (uintmax_t)st.st_size;
    return FILE_STATE_REGULAR;
}

static bool join_path(char *out, size_t out_size, const char *prefix, const char *suffix)
{
    const int written = snprintf(out, out_size, "%s/%s", prefix, suffix);
    return written > 0 && (size_t)written < out_size;
}

static bool name_ends_with(const char *name, const char *suffix)
{
    const size_t name_len = strlen(name);
    const size_t suffix_len = strlen(suffix);
    return name_len > suffix_len && strcmp(name + name_len - suffix_len, suffix) == 0;
}

/* Derive the only target this transaction directory is allowed to act on.
 * The target basename must be the directory name without ".claw-txn". */
static bool derive_paths(recover_ctx_t *ctx, const char *transaction_dir)
{
    const size_t dir_len = strlen(transaction_dir);
    const size_t suffix_len = strlen(CLAW_UTILS_TXN_DIR_SUFFIX);
    if (!transaction_dir[0] || dir_len <= suffix_len ||
        strcmp(transaction_dir + dir_len - suffix_len, CLAW_UTILS_TXN_DIR_SUFFIX) != 0 ||
        dir_len >= sizeof(ctx->dir)) {
        return false;
    }
    memcpy(ctx->dir, transaction_dir, dir_len + 1);

    const char *name_start = strrchr(transaction_dir, '/');
    name_start = name_start ? name_start + 1 : transaction_dir;
    const size_t base_len = dir_len - suffix_len - (size_t)(name_start - transaction_dir);
    if (base_len == 0 || base_len > CLAW_UTILS_TXN_JOURNAL_NAME_MAX ||
        (base_len == 1 && name_start[0] == '.') ||
        (base_len == 2 && name_start[0] == '.' && name_start[1] == '.')) {
        return false;
    }

    const char *slash = strrchr(transaction_dir, '/');
    size_t out = 0;
    if (slash) {
        const size_t parent_len = (size_t)(slash - transaction_dir);
        if (parent_len + 1 + base_len + 1 > sizeof(ctx->target)) return false;
        memcpy(ctx->target, transaction_dir, parent_len);
        out = parent_len;
        ctx->target[out++] = '/';
    } else if (base_len + 1 > sizeof(ctx->target)) {
        return false;
    }
    if (out + base_len + 1 > sizeof(ctx->target)) return false;
    memcpy(ctx->target + out, name_start, base_len);
    ctx->target[out + base_len] = '\0';

    return join_path(ctx->stage, sizeof(ctx->stage), ctx->dir, CLAW_UTILS_TXN_STAGE_NAME) &&
           join_path(ctx->backup, sizeof(ctx->backup), ctx->dir, CLAW_UTILS_TXN_BACKUP_NAME) &&
           join_path(ctx->journal, sizeof(ctx->journal), ctx->dir, CLAW_UTILS_TXN_JOURNAL_NAME);
}

typedef struct {
    bool journal;
    bool stage;
    bool backup;
    bool unexpected;
} entries_t;

/* Enumerate the transaction directory once.  Anything outside the three
 * expected names, including subdirectories with an expected name, makes the
 * whole directory foreign and therefore ineligible for automatic action. */
static esp_err_t inspect_entries(const recover_ctx_t *ctx, entries_t *entries)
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
        if (strcmp(entry->d_name, CLAW_UTILS_TXN_JOURNAL_NAME) == 0) {
            entries->journal = true;
        } else if (strcmp(entry->d_name, CLAW_UTILS_TXN_STAGE_NAME) == 0) {
            entries->stage = true;
        } else if (strcmp(entry->d_name, CLAW_UTILS_TXN_BACKUP_NAME) == 0) {
            entries->backup = true;
        } else {
            bad = true;
        }
    }
    if (closedir(dir) != 0) bad = true;
    entries->unexpected = bad;
    return ESP_OK;
}

static bool read_journal(recover_ctx_t *ctx, claw_utils_file_txn_journal_t *journal)
{
    struct stat st;
    if (stat(ctx->journal, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size != (off_t)sizeof(ctx->record)) {
        return false;
    }
    FILE *file = fopen(ctx->journal, "rb");
    if (!file) return false;
    const size_t read = fread(ctx->record, 1, sizeof(ctx->record), file);
    const bool read_ok = read == sizeof(ctx->record) && ferror(file) == 0;
    bool extra = false;
    bool error = false;
    if (read_ok) {
        extra = fgetc(file) != EOF;
        error = ferror(file) != 0;
    }
    if (fclose(file) != 0 || !read_ok || extra || error) return false;
    if (!claw_utils_file_txn_journal_decode(ctx->record, sizeof(ctx->record), journal)) {
        return false;
    }

    const char *name_start = strrchr(ctx->dir, '/');
    name_start = name_start ? name_start + 1 : ctx->dir;
    const size_t base_len = strlen(name_start) - strlen(CLAW_UTILS_TXN_DIR_SUFFIX);
    return journal->name_len == base_len &&
           memcmp(journal->target_name, name_start, base_len) == 0;
}

static bool unlink_ok(const char *path)
{
    return unlink(path) == 0 || errno == ENOENT;
}

/* Remove only entries already proven to be owned and safe to discard.  The
 * journal is deleted last; if any step fails, the remaining metadata stays for
 * the next explicit inspection. */
static esp_err_t cleanup_txn(const recover_ctx_t *ctx, bool remove_stage, bool remove_backup,
                             claw_utils_file_txn_recovery_t result,
                             claw_utils_file_txn_recovery_t *out_action)
{
    if (remove_stage && !unlink_ok(ctx->stage)) return ESP_FAIL;
    if (remove_backup && !unlink_ok(ctx->backup)) return ESP_FAIL;
    if (!unlink_ok(ctx->journal)) return ESP_FAIL;
    if (rmdir(ctx->dir) != 0 && errno != ENOENT) return ESP_FAIL;
    if (out_action) *out_action = result;
    return ESP_OK;
}

static esp_err_t restore_old(const recover_ctx_t *ctx, uintmax_t old_size,
                             claw_utils_file_txn_recovery_t *out_action)
{
    if (rename(ctx->backup, ctx->target) != 0) return ESP_FAIL;
    uintmax_t restored_size = 0;
    if (file_state(ctx->target, &restored_size) != FILE_STATE_REGULAR ||
        restored_size != old_size) {
        return ESP_FAIL;
    }
    return cleanup_txn(ctx, false, false, CLAW_UTILS_FILE_TXN_RECOVER_RESTORED, out_action);
}

/* Decide one directory from its journal phase and the exact set of surviving
 * names.  The helper never renames "new" into place: an unpublished stage is
 * only discarded in states where the live target and/or original cannot be
 * affected.  Ambiguous combinations retain every artifact untouched. */
esp_err_t claw_utils_file_txn_recover_dir(const char *transaction_dir,
                                          claw_utils_file_txn_recovery_t *out_action)
{
    if (out_action) *out_action = CLAW_UTILS_FILE_TXN_RECOVER_RETAINED;
    if (!transaction_dir) return ESP_ERR_INVALID_ARG;

    recover_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return ESP_ERR_NO_MEM;
    if (!derive_paths(ctx, transaction_dir)) {
        free(ctx);
        return ESP_ERR_INVALID_ARG;
    }

    struct stat dir_st;
    if (stat(ctx->dir, &dir_st) != 0 || !S_ISDIR(dir_st.st_mode)) {
        free(ctx);
        return ESP_FAIL;
    }

    entries_t entries;
    esp_err_t err = inspect_entries(ctx, &entries);
    if (err != ESP_OK || entries.unexpected || !entries.journal) {
        free(ctx);
        return err;
    }

    claw_utils_file_txn_journal_t journal;
    if (!read_journal(ctx, &journal)) {
        free(ctx);
        return ESP_OK;  /* invalid or mismatched journal: retain everything */
    }

    uintmax_t target_size = 0, stage_size = 0, backup_size = 0;
    const file_state_t target_state = file_state(ctx->target, &target_size);
    const file_state_t stage_state = entries.stage ? file_state(ctx->stage, &stage_size)
                                                   : FILE_STATE_ABSENT;
    const file_state_t backup_state = entries.backup ? file_state(ctx->backup, &backup_size)
                                                     : FILE_STATE_ABSENT;
    if (target_state == FILE_STATE_AMBIGUOUS || stage_state == FILE_STATE_AMBIGUOUS ||
        backup_state == FILE_STATE_AMBIGUOUS) {
        free(ctx);
        return ESP_OK;
    }
    const bool has_target = target_state == FILE_STATE_REGULAR;
    const bool has_stage = stage_state == FILE_STATE_REGULAR;
    const bool has_backup = backup_state == FILE_STATE_REGULAR;

    if (journal.phase == CLAW_UTILS_TXN_PHASE_COMMITTED) {
        if (has_target && !has_stage && target_size == journal.new_size &&
            (!has_backup || backup_size == journal.old_size)) {
            err = cleanup_txn(ctx, false, has_backup,
                              CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_COMMITTED, out_action);
            free(ctx);
            return err;
        }
        free(ctx);
        return ESP_OK;
    }

    if (has_stage) {
        const bool staging = journal.phase == CLAW_UTILS_TXN_PHASE_STAGING;
        /* While STAGING the journal has not recorded the expected new size yet;
         * any stage bytes are still an unpublished, unverified prefix. */
        if (!staging && stage_size != journal.new_size) {
            free(ctx);
            return ESP_OK;
        }
        if (!has_target && !has_backup && journal.old_size == 0) {
            /* No previous target existed; the unpublished stage is the only
             * artifact.  Discard it rather than publishing an unverified new. */
            err = cleanup_txn(ctx, true, false,
                              CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_ABORTED, out_action);
            free(ctx);
            return err;
        }
        if (has_target && !has_backup &&
            (staging || target_size == journal.old_size)) {
            /* The live target is still the original file.  Abort the pending
             * stage; the old directory value is not needed.  STAGING proves no
             * rename was started, so the target size cannot have changed yet. */
            err = cleanup_txn(ctx, true, false,
                              CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_ABORTED, out_action);
            free(ctx);
            return err;
        }
        free(ctx);
        return ESP_OK;
    }

    if (has_backup) {
        if (!has_target) {
            if ((journal.phase == CLAW_UTILS_TXN_PHASE_PREPARED ||
                 journal.phase == CLAW_UTILS_TXN_PHASE_BACKED_UP) &&
                journal.old_size > 0 && backup_size == journal.old_size) {
                err = restore_old(ctx, backup_size, out_action);
                free(ctx);
                return err;
            }
            free(ctx);
            return ESP_OK;
        }
        if (target_size == journal.new_size && backup_size == journal.old_size) {
            /* Publication completed; only the old copy and metadata remain. */
            err = cleanup_txn(ctx, false, true,
                              CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_COMMITTED, out_action);
            free(ctx);
            return err;
        }
        if (target_size == journal.old_size && backup_size == journal.old_size) {
            /* The target is still the original and the backup is its duplicate;
             * the new stage never replaced it. */
            err = cleanup_txn(ctx, false, true,
                              CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_ABORTED, out_action);
            free(ctx);
            return err;
        }
        free(ctx);
        return ESP_OK;
    }

    if (!has_stage && !has_backup && journal.phase == CLAW_UTILS_TXN_PHASE_STAGING) {
        /* The directory was acquired but no stage was ever committed. This is
         * also the source lease of a move; removing only our metadata cannot
         * affect the named target. */
        err = cleanup_txn(ctx, false, false,
                          CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_ABORTED, out_action);
        free(ctx);
        return err;
    }

    if (has_target) {
        if (target_size == journal.new_size) {
            err = cleanup_txn(ctx, false, false,
                              CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_COMMITTED, out_action);
            free(ctx);
            return err;
        }
        if (journal.old_size > 0 && target_size == journal.old_size) {
            err = cleanup_txn(ctx, false, false,
                              CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_ABORTED, out_action);
            free(ctx);
            return err;
        }
        free(ctx);
        return ESP_OK;
    }

    /* No target, stage or backup.  Only an empty acquisition or a completed
     * zero-length publication can leave this metadata; anything larger may be
     * a lost stage and must not be silently forgotten. */
    if (journal.phase == CLAW_UTILS_TXN_PHASE_STAGING ||
        (journal.old_size == 0 && journal.new_size == 0)) {
        err = cleanup_txn(ctx, false, false,
                          CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_ABORTED, out_action);
        free(ctx);
        return err;
    }
    free(ctx);
    return ESP_OK;
}

typedef struct {
    claw_utils_file_txn_scan_report_t *report;
    char **pending;
    uint32_t queued;
    size_t pending_bytes;
    /* One path scratch per recursion level keeps the boot task's stack small. */
    char child_paths[CLAW_UTILS_TXN_SCAN_DEPTH_MAX + 1][TXN_PATH_MAX];
} scan_ctx_t;

static void queue_transaction(scan_ctx_t *ctx, const char *path)
{
    const size_t len = strlen(path);
    if (ctx->queued >= CLAW_UTILS_TXN_SCAN_TXN_MAX ||
        ctx->pending_bytes + len + 1 > CLAW_UTILS_TXN_SCAN_PENDING_BYTES) {
        ctx->report->truncated = true;
        return;
    }
    char *copy = malloc(len + 1);
    if (!copy) {
        ctx->report->errors++;
        ctx->report->truncated = true;
        return;
    }
    memcpy(copy, path, len + 1);
    ctx->pending[ctx->queued++] = copy;
    ctx->pending_bytes += len + 1;
}

static void scan_directory(scan_ctx_t *ctx, const char *path, unsigned depth)
{
    DIR *dir = opendir(path);
    if (!dir) {
        ctx->report->errors++;
        return;
    }
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            if (errno != 0) ctx->report->errors++;
            break;
        }
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        if (ctx->report->entries >= CLAW_UTILS_TXN_SCAN_ENTRIES_MAX) {
            ctx->report->truncated = true;
            break;
        }
        ctx->report->entries++;

        char *child = ctx->child_paths[depth];
        if (!join_path(child, sizeof(ctx->child_paths[depth]), path, entry->d_name)) {
            ctx->report->errors++;
            continue;
        }
        struct stat st;
        if (stat(child, &st) != 0) {
            ctx->report->errors++;
            continue;
        }
        if (!S_ISDIR(st.st_mode)) continue;

        if (name_ends_with(entry->d_name, CLAW_UTILS_TXN_DIR_SUFFIX)) {
            ctx->report->transactions_found++;
            /* Queue instead of recovering inside readdir: removing the current
             * directory entry while enumerating can skip its neighbours. */
            queue_transaction(ctx, child);
            continue;
        }

        if (depth >= CLAW_UTILS_TXN_SCAN_DEPTH_MAX) {
            ctx->report->truncated = true;
            continue;
        }
        scan_directory(ctx, child, depth + 1);
    }
    if (closedir(dir) != 0) ctx->report->errors++;
}

static void recover_queued(scan_ctx_t *ctx)
{
    for (uint32_t i = 0; i < ctx->queued; ++i) {
        claw_utils_file_txn_recovery_t action = CLAW_UTILS_FILE_TXN_RECOVER_RETAINED;
        const esp_err_t err = claw_utils_file_txn_recover_dir(ctx->pending[i], &action);
        if (err != ESP_OK) {
            ctx->report->errors++;
            ctx->report->retained++;
            continue;
        }
        switch (action) {
        case CLAW_UTILS_FILE_TXN_RECOVER_RESTORED:
            ctx->report->restored++;
            break;
        case CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_COMMITTED:
        case CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_ABORTED:
            ctx->report->cleaned++;
            break;
        default:
            ctx->report->retained++;
            break;
        }
    }
}

esp_err_t claw_utils_file_txn_scan(const char *root,
                                   claw_utils_file_txn_scan_report_t *report)
{
    if (!root || !root[0] || !report) return ESP_ERR_INVALID_ARG;
    memset(report, 0, sizeof(*report));

    struct stat st;
    if (stat(root, &st) != 0 || !S_ISDIR(st.st_mode)) return ESP_ERR_NOT_FOUND;

    scan_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return ESP_ERR_NO_MEM;
    ctx->report = report;
    ctx->pending = calloc(CLAW_UTILS_TXN_SCAN_TXN_MAX, sizeof(char *));
    if (!ctx->pending) {
        free(ctx);
        return ESP_ERR_NO_MEM;
    }

    scan_directory(ctx, root, 0);
    recover_queued(ctx);
    for (uint32_t i = 0; i < ctx->queued; ++i) free(ctx->pending[i]);
    free(ctx->pending);
    free(ctx);
    return ESP_OK;
}
