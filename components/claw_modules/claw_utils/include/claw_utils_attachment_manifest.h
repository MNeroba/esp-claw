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

/* Bounded, versioned durable manifest for accepted attachment identities
 * (STO-03 follow-up). It lives in one regular file under the DATA root and is
 * independent of NVS. A record binds a DATA-relative path to the exact size
 * and SHA-256 observed when the consumer accepted it, plus a bounded owner and
 * reference label.
 *
 * Semantics:
 * - The file is line oriented and versioned by its first line. It is published
 *   through the shared staged file transaction helper, never by truncating the
 *   live file. An interrupted publication leaves the previous manifest
 *   readable (or the transaction evidence for explicit recovery).
 * - A corrupt, partial, oversized or unknown-version manifest is never
 *   interpreted partially: it is moved aside to a ".corrupt" name when that
 *   name is available and the handle starts empty. If it cannot be moved, the
 *   handle becomes read-only and refuses to overwrite it.
 * - A record is never deleted because its file is missing, its bytes changed,
 *   its owner is unknown or its age passed. Startup reconciliation only
 *   reports. Only cleanup() may remove a record for age, and only for a record
 *   that is positively owned, explicitly temporary, unreferenced, old enough
 *   and whose current bytes still match the recorded identity.
 * - The table is a bounded recent window. When it is full, metadata is
 *   released in a fixed order: first the oldest unreferenced temporary WebIM
 *   record (owner "webim" under /inbox/webim/), then the oldest accepted
 *   (non-temporary) known-owner record. The file is never touched and an
 *   unknown/ambiguous owner is never evicted, so a table containing only
 *   unknown owners (or only temporary records that are not eligible) fails
 *   the new add with ESP_ERR_NO_MEM instead of discarding evidence.
 * - Eviction is loss of ownership evidence, not deletion: the file remains,
 *   but read-time verification reports NOT_TRACKED, the mutation fence no
 *   longer protects the path, and cleanup will not consider it. A later add
 *   for the same path can only measure the then-current bytes, so a
 *   replacement that happened while the record was absent is no longer
 *   detectable. Evicting an unreferenced temporary also removes its only
 *   cleanup candidate, so its file may remain as an untracked orphan; eviction
 *   is not cleanup. The same evidence loss applies to a quarantined/missing
 *   manifest and to an explicit remove; replacing tracked bytes keeps the
 *   record and is reported as CHANGED at read time. Raw history references
 *   are never rewritten.
 * - Manifest entries describe paths relative to the configured DATA root
 *   (leading '/'), so a root move between boots does not silently re-point an
 *   absolute path at different bytes.
 *
 * The module performs no file write on load/reconcile. It starts no task and
 * is not internally synchronized: the process-wide attachment store
 * (claw_utils_attachment_store.h) serializes handle access across tasks.
 */

/* Capacity budget: 48 records, 424 bytes per row on the host (no pointers) =
 * a 20,352-byte table, about 20.1 KiB of internal heap with the handle. The
 * production source asserts a 448-byte per-row and 21 KiB loaded-structure
 * ceiling. Worst-case serialization is 48 x 600 + 76 = 28,876 bytes, below the
 * 32 KiB load bound; no file-format or flash growth is required. */
#define CLAW_ATTACHMENT_MANIFEST_MAX_RECORDS    48U
#define CLAW_ATTACHMENT_MANIFEST_PATH_MAX       208U
#define CLAW_ATTACHMENT_MANIFEST_OWNER_MAX      24U
#define CLAW_ATTACHMENT_MANIFEST_REF_MAX        48U
#define CLAW_ATTACHMENT_MANIFEST_MESSAGE_MAX    80U
#define CLAW_ATTACHMENT_MANIFEST_ROOT_MAX       64U
/* Refuse to load a manifest or hash an object above these bounds. */
#define CLAW_ATTACHMENT_MANIFEST_MAX_FILE_BYTES 32768U
#define CLAW_ATTACHMENT_MANIFEST_MAX_OBJECT_BYTES (1024U * 1024U)

/* Known owners whose records may be evicted or removed by owner reference.
 * Cleanup still additionally requires the owner-specific path prefix below,
 * so a positive owner string alone never authorizes deleting a file. */
#define CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM    "webim"
#define CLAW_ATTACHMENT_MANIFEST_OWNER_TELEGRAM "telegram"
#define CLAW_ATTACHMENT_MANIFEST_WEBIM_PREFIX   "/inbox/webim/"

typedef struct claw_attachment_manifest *claw_attachment_manifest_handle_t;

typedef struct {
    const char *data_root;  /* Absolute writable DATA root. */
} claw_attachment_manifest_config_t;

typedef struct {
    char path[CLAW_ATTACHMENT_MANIFEST_PATH_MAX];
    uint64_t size;
    uint8_t sha256[32];
    char owner[CLAW_ATTACHMENT_MANIFEST_OWNER_MAX];
    char owner_ref[CLAW_ATTACHMENT_MANIFEST_REF_MAX];
    char message_ref[CLAW_ATTACHMENT_MANIFEST_MESSAGE_MAX];
    int64_t created_at_ms;
    int64_t last_seen_ms;
    bool temporary;
    bool referenced;
} claw_attachment_manifest_record_t;

typedef enum {
    CLAW_ATTACHMENT_MANIFEST_OK = 0,        /* Tracked, recorded bytes still match. */
    CLAW_ATTACHMENT_MANIFEST_NOT_TRACKED,   /* No record; legacy reference. */
    CLAW_ATTACHMENT_MANIFEST_MISSING,       /* Recorded, file absent. */
    CLAW_ATTACHMENT_MANIFEST_CHANGED,       /* Recorded, current bytes differ. */
    CLAW_ATTACHMENT_MANIFEST_INVALID,       /* Recorded but unusable metadata. */
} claw_attachment_manifest_status_t;

typedef struct {
    uint32_t found;
    uint32_t available;
    uint32_t missing;
    uint32_t changed;
    uint32_t owner_unknown;
    uint32_t invalid;
} claw_attachment_manifest_reconcile_report_t;

typedef struct {
    uint32_t examined;
    uint32_t eligible;                  /* Temporary, unreferenced, old enough. */
    uint32_t deleted;
    uint32_t retained_referenced;
    uint32_t retained_unknown_owner;
    uint32_t retained_unverified;       /* Missing, changed or invalid identity. */
    uint32_t errors;
    bool limited;                       /* The caller's deletion limit was hit. */
} claw_attachment_manifest_cleanup_report_t;

/**
 * @brief Create an unloaded manifest handle. No DATA access is performed.
 */
esp_err_t claw_attachment_manifest_create(
    const claw_attachment_manifest_config_t *config,
    claw_attachment_manifest_handle_t *out_handle);

/** Free the handle. Never touches DATA. */
void claw_attachment_manifest_delete(claw_attachment_manifest_handle_t handle);

/**
 * @brief Load and validate the manifest.
 *
 *        A missing file is an empty, valid manifest. Corrupt/partial input is
 *        quarantined under "<path>.corrupt" (or a numbered suffix) and returns
 *        ESP_ERR_INVALID_STATE after clearing the in-memory records. A read
 *        or quarantine failure additionally makes the handle read-only.
 */
esp_err_t claw_attachment_manifest_load(claw_attachment_manifest_handle_t handle);

/**
 * @brief Re-read the manifest from DATA, discarding unsaved in-memory changes.
 */
esp_err_t claw_attachment_manifest_reload(claw_attachment_manifest_handle_t handle);

/**
 * @brief Stat every record against the current DATA root. Never writes,
 *        deletes or modifies a record. Full byte identity is checked at read
 *        time by verify_path().
 */
esp_err_t claw_attachment_manifest_reconcile(
    claw_attachment_manifest_handle_t handle,
    claw_attachment_manifest_reconcile_report_t *report);

/**
 * @brief Add an accepted attachment identity, or refresh an identical record.
 *
 *        A same-path record with different size/SHA-256 conflicts and is not
 *        adopted. A different positive owner for the same path conflicts. An
 *        existing unknown owner is retained as unknown rather than re-claimed.
 *        A path whose record was evicted from the bounded window has no prior
 *        identity, so a later add can only accept its then-current bytes.
 */
esp_err_t claw_attachment_manifest_add(
    claw_attachment_manifest_handle_t handle,
    const claw_attachment_manifest_record_t *record);

/** @brief Mark a record referenced and no longer temporary. */
esp_err_t claw_attachment_manifest_mark_accepted(
    claw_attachment_manifest_handle_t handle, const char *path, int64_t now_ms);

/** @brief Mark a record unreferenced but keep its temporary classification. */
esp_err_t claw_attachment_manifest_mark_unreferenced(
    claw_attachment_manifest_handle_t handle, const char *path, int64_t now_ms);

/** @brief Remove one record by path (metadata only; never the file). */
esp_err_t claw_attachment_manifest_remove(
    claw_attachment_manifest_handle_t handle, const char *path);

/** @brief Remove records for one positive owner reference (metadata only). */
esp_err_t claw_attachment_manifest_remove_owner_ref(
    claw_attachment_manifest_handle_t handle, const char *owner_ref);

/**
 * @brief Verify current bytes of a DATA-relative path against its record.
 *
 *        Streams and hashes the file (bounded by MAX_OBJECT_BYTES). A path
 *        with no record returns NOT_TRACKED without filesystem access.
 */
esp_err_t claw_attachment_manifest_verify_path(
    claw_attachment_manifest_handle_t handle, const char *path,
    claw_attachment_manifest_status_t *out_status,
    claw_attachment_manifest_record_t *out_record);

/**
 * @brief Verify a copied record against a DATA root.
 *
 *        Stats and streams the file (bounded by MAX_OBJECT_BYTES) exactly as
 *        the handle-based verify_path() does. The caller must pass a stable
 *        copy of the record and root: this entry point performs no manifest
 *        lookup or synchronization. It exists for a thread-safe owner that
 *        copies the record under its lock and hashes outside that lock.
 */
claw_attachment_manifest_status_t claw_attachment_manifest_check_record(
    const char *data_root, const claw_attachment_manifest_record_t *record);

/**
 * @brief Measure a bounded regular file for an accepted identity.
 *
 *        Streams the current bytes and returns their size and SHA-256. The
 *        file must be an absolute regular file larger than zero and no larger
 *        than MAX_OBJECT_BYTES; no manifest record is created or modified.
 *        A size change detected during the read is reported as
 *        ESP_ERR_INVALID_SIZE.
 */
esp_err_t claw_attachment_manifest_measure_path(
    const char *absolute_path, uint64_t *out_size, uint8_t out_sha256[32]);

/**
 * @brief Delete at most max_deletes positively owned temporary unreferenced
 *        files whose identity still matches, then persist the manifest.
 *
 *        dry_run reports candidates without unlinking. Unknown owners,
 *        referenced records, permanent records, missing files, changed bytes
 *        and paths outside the positive owner's prefix are retained.
 */
esp_err_t claw_attachment_manifest_cleanup(
    claw_attachment_manifest_handle_t handle, int64_t now_ms,
    uint32_t ttl_seconds, uint32_t max_deletes, bool dry_run,
    claw_attachment_manifest_cleanup_report_t *report);

/**
 * @brief Atomically publish the in-memory manifest through the staged file
 *        transaction helper. Returns an error without touching the live file
 *        when a previous unresolved transaction exists.
 */
esp_err_t claw_attachment_manifest_save(claw_attachment_manifest_handle_t handle);

/** Diagnostics and host tests. */
size_t claw_attachment_manifest_count(claw_attachment_manifest_handle_t handle);
const claw_attachment_manifest_record_t *claw_attachment_manifest_get(
    claw_attachment_manifest_handle_t handle, size_t index);
const claw_attachment_manifest_record_t *claw_attachment_manifest_find(
    claw_attachment_manifest_handle_t handle, const char *path);
const char *claw_attachment_manifest_file_path(
    claw_attachment_manifest_handle_t handle);
bool claw_attachment_manifest_is_degraded(
    claw_attachment_manifest_handle_t handle);

#ifdef __cplusplus
}
#endif
