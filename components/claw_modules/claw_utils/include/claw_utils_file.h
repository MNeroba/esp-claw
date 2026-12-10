/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct claw_utils_file_txn *claw_utils_file_txn_t;

/* Same-directory staged replacement for regular files. An exclusive
 * <path>.claw-txn directory serializes users of this API for that target.
 * Existing directories (including interrupted transactions) are never reused
 * or deleted. The caller must enforce path authorization and coordinate other
 * writers. This is not a FATFS power-loss atomicity guarantee. */
esp_err_t claw_utils_file_txn_begin(const char *path, claw_utils_file_txn_t *out);

/* Create a new regular file, never replace an existing destination. Check
 * absence after acquiring the transaction and again at publication. The last
 * rename relies on non-replacing FATFS rename or cooperating writers; this
 * is not a portable no-clobber primitive against arbitrary POSIX writers. */
esp_err_t claw_utils_file_txn_begin_new(const char *path, claw_utils_file_txn_t *out);
esp_err_t claw_utils_file_txn_write(claw_utils_file_txn_t txn, const void *data, size_t size);

/* Commit and abort consume txn on every outcome. On an uncertain publication
 * or failed rollback, retain the transaction directory and its old/new files
 * for explicit recovery; a subsequent begin returns ESP_ERR_INVALID_STATE.
 * Success means the new file was published and its size checked. Cleanup
 * failure after publication is logged and retained, not reported as a failed
 * write that could trigger a blind replay. */
esp_err_t claw_utils_file_txn_commit(claw_utils_file_txn_t txn);
void claw_utils_file_txn_abort(claw_utils_file_txn_t txn);

esp_err_t claw_utils_file_write_atomic(const char *path, const void *data, size_t size);

/* Move a regular file by rename on the same filesystem. Both source and
 * destination transaction names must be available. Never fall back to
 * copy+delete on a rename error (including EXDEV). Preserve backup and leases
 * on uncertain publication; no automatic recovery or power-loss guarantee. */
esp_err_t claw_utils_file_move_atomic(const char *source, const char *destination);

#ifdef __cplusplus
}
#endif
