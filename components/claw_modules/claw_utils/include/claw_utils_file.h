/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct claw_utils_file_txn *claw_utils_file_txn_t;

/* Same-directory staged replacement for regular files. An exclusive
 * <path>.claw-txn directory serializes users of this API for that target.
 * The helper creates a fixed-format ownership journal (magic/version/phase/
 * target basename/old and new sizes/CRC) exclusively inside the directory
 * before the stage file. Existing directories (including interrupted
 * transactions) are never reused, inspected or deleted by begin; boot-time
 * explicit recovery or an operator must resolve them first. The caller must
 * enforce path authorization and coordinate other writers. This is not a FATFS
 * power-loss atomicity guarantee. */
esp_err_t claw_utils_file_txn_begin(const char *path, claw_utils_file_txn_t *out);

/* Create a new regular file, never replace an existing destination. Check
 * absence after acquiring the transaction and again at publication. The last
 * rename relies on non-replacing FATFS rename or cooperating writers; this
 * is not a portable no-clobber primitive against arbitrary POSIX writers. */
esp_err_t claw_utils_file_txn_begin_new(const char *path, claw_utils_file_txn_t *out);
esp_err_t claw_utils_file_txn_write(claw_utils_file_txn_t txn, const void *data, size_t size);

/* Commit and abort consume txn on every outcome. Commit updates the journal
 * to PREPARED before the first rename and refuses to publish if journal
 * creation or update fails. On an uncertain publication or failed rollback,
 * retain the transaction directory and its old/new files for explicit
 * recovery; a subsequent begin returns ESP_ERR_INVALID_STATE. Success means
 * the new file was published and its size checked. Cleanup failure after
 * publication is logged and retained, not reported as a failed write that
 * could trigger a blind replay. */
esp_err_t claw_utils_file_txn_commit(claw_utils_file_txn_t txn);
void claw_utils_file_txn_abort(claw_utils_file_txn_t txn);

esp_err_t claw_utils_file_write_atomic(const char *path, const void *data, size_t size);

/* Two bounded staged replacements that form one logical document: for example
 * a derived index and its human-readable rendering. Both targets must be
 * distinct regular-file names in the same directory. The helper creates an
 * exclusive "<first>.claw-pair" directory with a fixed-format journal, stages
 * both replacements, then renames the first and second target in a journaled,
 * recoverable order. The current journal (v2) records both prior sizes, the
 * CRC of each prior file, the staged sizes and the staged CRCs; recovery
 * verifies a prior backup's size and CRC before restoring or deleting it, so
 * a same-size stale/corrupt backup can never be accepted as prior bytes.
 * Journals written by the previous v1 helper are still decoded, but v1 has no
 * prior CRC: recovery resolves only states that need no prior-content proof
 * and never restores or deletes a v1 backup. A v1 transaction that needs the
 * prior bytes stays retained for an operator.
 *
 * A fault between the renames leaves enough evidence for
 * claw_utils_file_pair_txn_recover() to restore the prior pair or keep a
 * fully verified new pair; it never publishes the staged second file from
 * recovery. Existing transaction directories are never adopted. The caller
 * must coordinate writers and enforce path authorization. This is not a FATFS
 * power-loss atomicity guarantee. Recovery must run while writers are
 * quiesced (boot/startup): a live reader and a writer are not serialized by
 * the transaction directory, so a reader can observe the two renames in
 * sequence and must not treat one member as proof that the other belongs to
 * the same generation. Interrupted cleanup is resolved by recovery: verified
 * leftovers are removed, while unverifiable leftovers keep the names blocked
 * until an operator resolves them. */
typedef struct claw_utils_file_pair_txn *claw_utils_file_pair_txn_t;

/* Owned transaction-directory suffix. The helper creates exactly
 * "<first_path><suffix>" in the first target's directory; callers that scan
 * for interrupted pairs use this suffix and then pass both live paths to
 * claw_utils_file_pair_txn_recover(). */
#define CLAW_UTILS_FILE_PAIR_TXN_SUFFIX ".claw-pair"

esp_err_t claw_utils_file_pair_txn_begin(const char *first_path,
                                         const char *second_path,
                                         claw_utils_file_pair_txn_t *out);
/* slot 0 is the first path, slot 1 the second. */
esp_err_t claw_utils_file_pair_txn_write(claw_utils_file_pair_txn_t txn,
                                         unsigned slot, const void *data, size_t size);
/* Commit consumes txn on every outcome. Both stages are flushed, synced and
 * closed before the first rename. On an uncertain publication or failed
 * rollback, retain the transaction directory and its old/new files; a
 * subsequent begin returns ESP_ERR_INVALID_STATE until recovery resolves it.
 * Success means both names hold content-verified replacements. */
esp_err_t claw_utils_file_pair_txn_commit(claw_utils_file_pair_txn_t txn);
void claw_utils_file_pair_txn_abort(claw_utils_file_pair_txn_t txn);

typedef enum {
    CLAW_UTILS_FILE_PAIR_RETAINED = 0,          /* Not resolved; bytes untouched. */
    CLAW_UTILS_FILE_PAIR_RESTORED,              /* Prior pair verified and restored. */
    CLAW_UTILS_FILE_PAIR_CLEANED_COMMITTED,     /* Verified new pair kept, metadata removed. */
    CLAW_UTILS_FILE_PAIR_CLEANED_ABORTED,       /* Unpublished stages removed; prior pair kept. */
    CLAW_UTILS_FILE_PAIR_CLEANED_STALE,         /* Empty transaction directory removed; no target touched. */
} claw_utils_file_pair_recovery_t;

/* Resolve the transaction directory derived from first_path for exactly this
 * pair. Returns ESP_ERR_NOT_FOUND when no transaction exists. Returns
 * ESP_ERR_INVALID_STATE with RETAINED for a corrupt/ambiguous journal, foreign
 * entries, size/content mismatches or any state that cannot be proven; every
 * file is left in place in that case. ESP_OK means out_action is one of the
 * resolved actions and the two live targets are either both the prior pair or
 * both a verified replacement. A cleanup-interrupted empty directory is
 * removed without touching a target (CLEANED_STALE). out_action may be NULL. */
esp_err_t claw_utils_file_pair_txn_recover(const char *first_path,
                                           const char *second_path,
                                           claw_utils_file_pair_recovery_t *out_action);

/* Begin, stage and commit both buffers. */
esp_err_t claw_utils_file_pair_publish(const char *first_path,
                                       const void *first_data, size_t first_size,
                                       const char *second_path,
                                       const void *second_data, size_t second_size);

/* Move a regular file by rename on the same filesystem. Both source and
 * destination transaction names must be available. Never fall back to
 * copy+delete on a rename error (including EXDEV). Preserve backup and leases
 * on uncertain publication. */
esp_err_t claw_utils_file_move_atomic(const char *source, const char *destination);

typedef enum {
    CLAW_UTILS_FILE_TXN_RECOVER_RETAINED = 0,       /* Unknown/ambiguous, nothing touched. */
    CLAW_UTILS_FILE_TXN_RECOVER_RESTORED,           /* "old" verified and moved back. */
    CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_COMMITTED,  /* Published target kept, metadata removed. */
    CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_ABORTED,    /* Unpublished stage/metadata removed. */
} claw_utils_file_txn_recovery_t;

typedef struct {
    uint32_t entries;          /* Directory entries inspected (bounded). */
    uint32_t transactions_found;
    uint32_t restored;
    uint32_t cleaned;
    uint32_t retained;
    uint32_t errors;           /* I/O or malformed-directory errors, continued past. */
    bool truncated;            /* A depth/entry/transaction cap was reached. */
} claw_utils_file_txn_scan_report_t;

/* Inspect one "<target>.claw-txn" directory and act only after validating the
 * journal, the exact target basename and the limited set of expected entries.
 * Returns ESP_OK with RETAINED for foreign or ambiguous directories, including
 * an invalid/missing/mismatched journal. Never publishes a stage file and
 * never deletes a target. Boot should quiesce writers before calling this. */
esp_err_t claw_utils_file_txn_recover_dir(const char *transaction_dir,
                                          claw_utils_file_txn_recovery_t *out_action);

/* Bounded, continue-on-error scan of root for transaction directories. Only
 * expected names within an owned directory are touched. Diagnostics are
 * aggregated in report; callers should emit at most one summary log. */
esp_err_t claw_utils_file_txn_scan(const char *root,
                                   claw_utils_file_txn_scan_report_t *report);

#ifdef __cplusplus
}
#endif
