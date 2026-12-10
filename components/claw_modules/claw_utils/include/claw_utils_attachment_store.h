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

#include "claw_utils_attachment_fence.h"
#include "claw_utils_attachment_manifest.h"
#include "claw_utils_file_pin.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Process-wide, serialized owner of the durable attachment manifest.
 *
 * The manifest itself is a single-owner object with no internal locking. This
 * store wraps one handle with a recursive mutex so several independent
 * consumers can share it:
 *
 * - the HTTP server owns the lifecycle (open at init, close at stop) and the
 *   Web Chat acceptance/reference transitions;
 * - core media preparation verifies the exact bytes it read before Base64;
 * - Telegram records downloaded photos/documents and later forgets a released
 *   temporary photo;
 * - session-history read paths verify stored references at read time.
 *
 * The store starts no task and performs no DATA migration. open() loads the
 * existing manifest (a missing file is an empty manifest) and never rewrites
 * history. Verification reads at most CLAW_ATTACHMENT_MANIFEST_MAX_OBJECT_BYTES
 * when a filesystem check is requested; byte verification of an in-RAM buffer
 * performs no filesystem I/O.
 *
 * A path passed to an _absolute entry point must be an absolute DATA path. A
 * path passed to a _relative entry point must be a DATA-relative path with a
 * leading '/' exactly as stored in the manifest. All functions are safe to
 * call before open(): verification reports NOT_TRACKED and mutation returns
 * ESP_ERR_INVALID_STATE.
 */

/* Largest batch accepted by track_relative_batch/mark_*_batch. Web Chat uses
 * four paths; the bound keeps a batch bounded even after a malformed caller. */
#define CLAW_ATTACHMENT_STORE_MAX_BATCH 8U

/**
 * @brief Create and load the process-wide manifest for a DATA root.
 *
 *        Idempotent while already open. A corrupt/partial manifest has the
 *        same quarantine semantics as claw_attachment_manifest_load(): the
 *        returned error is reported but the store remains open (possibly
 *        degraded/read-only) so callers can fail closed individually.
 */
esp_err_t claw_attachment_store_open(const char *data_root);

/** Drop the process-wide manifest. Never touches attachment files or DATA. */
void claw_attachment_store_close(void);

bool claw_attachment_store_is_open(void);

/**
 * @brief Compare in-RAM bytes with the recorded identity for an absolute path.
 *
 *        Performs no filesystem I/O. out_status is OK, NOT_TRACKED, CHANGED
 *        (size or SHA-256 differs) or INVALID. Returns ESP_OK even when the
 *        status is negative; an argument/state error is returned separately.
 */
esp_err_t claw_attachment_store_verify_bytes_absolute(
    const char *absolute_path, const void *bytes, size_t size,
    claw_attachment_manifest_status_t *out_status);

/**
 * @brief Verify the current file bytes for an absolute/relative path.
 *
 *        Streams the file (bounded by the manifest object cap). out_status
 *        additionally distinguishes MISSING and INVALID. Untracked paths are
 *        NOT_TRACKED and cause no filesystem access.
 */
esp_err_t claw_attachment_store_verify_absolute(
    const char *absolute_path, claw_attachment_manifest_status_t *out_status);
esp_err_t claw_attachment_store_verify_relative(
    const char *relative_path, claw_attachment_manifest_status_t *out_status);

/**
 * @brief Compare only recorded size/SHA-256 metadata, without filesystem I/O.
 *
 *        An untracked path is NOT_TRACKED; a tracked path whose recorded size
 *        or digest differs is CHANGED; matching metadata is OK. This cannot
 *        prove the current file still has those bytes.
 */
esp_err_t claw_attachment_store_check_identity_absolute(
    const char *absolute_path, uint64_t size, const uint8_t sha256[32],
    claw_attachment_manifest_status_t *out_status);

/**
 * @brief Record identities already measured by the caller (Web Chat pins).
 *
 *        Adds every path in the batch, then publishes once. On an add or save
 *        failure the in-memory table is reloaded from DATA and no partial
 *        batch is left published. Paths, owner and references are bounded by
 *        the manifest schema.
 */
esp_err_t claw_attachment_store_track_relative_batch(
    const char *const *relative_paths,
    const claw_utils_file_identity_t *identities, size_t count,
    const char *owner, const char *owner_ref, const char *message_ref,
    bool temporary, bool referenced, int64_t now_ms);

/**
 * @brief Measure a bounded file and record its accepted identity.
 *
 *        Streams the file once (max manifest object size), converts its
 *        absolute path to the DATA-relative form and publishes. Returns
 *        ESP_ERR_INVALID_SIZE when the file is empty or above the manifest cap;
 *        the caller may then continue on the legacy untracked path.
 */
esp_err_t claw_attachment_store_track_file_absolute(
    const char *absolute_path, const char *owner, const char *owner_ref,
    const char *message_ref, bool temporary, bool referenced,
    int64_t now_ms, claw_utils_file_identity_t *out_identity);

/** Mark a batch accepted/unreferenced, then publish once. */
esp_err_t claw_attachment_store_mark_accepted_relative_batch(
    const char *const *relative_paths, size_t count, int64_t now_ms);
esp_err_t claw_attachment_store_mark_unreferenced_relative_batch(
    const char *const *relative_paths, size_t count, int64_t now_ms);

/** Remove metadata for one path (never the file); publish when removed. */
esp_err_t claw_attachment_store_forget_relative(const char *relative_path);
esp_err_t claw_attachment_store_forget_absolute(const char *absolute_path);

/** Remove metadata for one positive owner reference (never the files). */
esp_err_t claw_attachment_store_forget_owner_ref(const char *owner_ref);

/**
 * @brief Decide whether a Files/deletion-style mutation must conflict with a
 *        manifest-tracked accepted attachment.
 *
 *        Returns ESP_OK when the path may be mutated, ESP_ERR_INVALID_STATE
 *        when the exact absolute path is tracked or (include_descendants) when
 *        a tracked record lies below it. A DATA-root deletion or an ancestor
 *        of the DATA root conflicts while any record exists. A path outside
 *        the DATA root, or a store that is not open, does not conflict here;
 *        transient pins remain a separate registry whose check the caller
 *        must also apply. A path under DATA that is too long to compare is
 *        rejected as ESP_ERR_INVALID_STATE (fail closed) rather than assumed
 *        unpinned.
 */
esp_err_t claw_attachment_store_check_mutation_absolute(
    const char *absolute_path, bool include_descendants);

/** Persist the in-memory table. */
esp_err_t claw_attachment_store_save(void);

size_t claw_attachment_store_count(void);
bool claw_attachment_store_is_tracked_absolute(const char *absolute_path);
bool claw_attachment_store_is_degraded(void);

/**
 * @brief Promote interrupted Web Chat temporary+referenced records to accepted.
 *
 *        This is the restart reconciliation policy for the HTTP/Web Chat
 *        producer: its queued in-RAM request is gone after reboot, but the
 *        file may already be referenced by persisted history. Only positively
 *        owned webim records are promoted; every other owner is left exactly
 *        as loaded. Returns the number promoted through out_promoted and an
 *        error only when the resulting publication fails.
 */
esp_err_t claw_attachment_store_promote_interrupted_webim(
    int64_t now_ms, size_t *out_promoted);

esp_err_t claw_attachment_store_reconcile(
    claw_attachment_manifest_reconcile_report_t *report);
esp_err_t claw_attachment_store_cleanup(
    int64_t now_ms, uint32_t ttl_seconds, uint32_t max_deletes, bool dry_run,
    claw_attachment_manifest_cleanup_report_t *report);

#ifdef __cplusplus
}
#endif
