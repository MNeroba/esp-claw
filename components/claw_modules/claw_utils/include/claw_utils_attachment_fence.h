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

/* Durable attachment mutation predicate (STO-03 follow-up).
 *
 * The durable manifest is owned and serialized by the process-wide attachment
 * store (claw_utils_attachment_store.h). This module is the pure, allocation
 * free path predicate used by that store's mutation check and by call sites
 * that still have to protect the manifest self-paths while the store is closed
 * (for example the HTTP Files API during startup or after a failed open).
 *
 * Classification:
 * - TRACKED: the absolute target equals an accepted DATA-relative path, or
 *   (with include_descendants) contains one below it. Callers must not replace
 *   or delete those bytes.
 * - RESERVED: the target is the manifest file itself
 *   (<DATA>/attachment_manifest.txt), a quarantine sibling
 *   (<...>.corrupt, <...>.corrupt.N) or a staged-transaction sibling
 *   (<...>.claw-txn and anything below it). This classification does not
 *   depend on records or on whether the manifest could be loaded, so the
 *   evidence is never destroyed through these writers.
 * - UNVERIFIABLE: the target is relative, too long or cannot be normalized, so
 *   it cannot be proven safe; callers must treat it as a conflict (fail
 *   closed).
 *
 * Matching is ASCII case-insensitive because the DATA volume may be FATFS,
 * whose name lookup is case-insensitive. It is deliberately conservative on
 * case-sensitive volumes.
 *
 * Policy for a missing or corrupt manifest: the store stays open with an
 * empty/degraded record set, so this predicate still protects the manifest
 * self-paths but cannot recognize tracked files. Ordinary writes stay allowed
 * (the device is not bricked); see docs/development/attachment-lifecycle.md.
 */
#define CLAW_UTILS_ATTACHMENT_FENCE_MAX_PATHS  24U
#define CLAW_UTILS_ATTACHMENT_FENCE_PATH_MAX   208U
#define CLAW_UTILS_ATTACHMENT_FENCE_ROOT_MAX   96U
/* Absolute targets longer than this are refused as UNVERIFIABLE. This matches
 * the existing pin registry bound and the HTTP/cap_files path buffers. */
#define CLAW_UTILS_ATTACHMENT_FENCE_TARGET_MAX 256U
#define CLAW_UTILS_ATTACHMENT_FENCE_RESERVED_RELATIVE "/attachment_manifest.txt"

typedef enum {
    CLAW_ATTACHMENT_MUTATION_ALLOWED = 0,   /* No durable record or self-path. */
    CLAW_ATTACHMENT_MUTATION_TRACKED,       /* Accepted record, exact or below. */
    CLAW_ATTACHMENT_MUTATION_RESERVED,      /* Manifest file/quarantine/txn. */
    CLAW_ATTACHMENT_MUTATION_UNVERIFIABLE,  /* Too long/unrepresentable. */
} claw_attachment_mutation_t;

/**
 * @brief Pure mutation predicate over an explicit DATA root and path set.
 *
 * @param[in] data_root          Normalized absolute DATA root (no trailing '/',
 *                               except "/").
 * @param[in] relative_paths     Accepted DATA-relative paths (leading '/');
 *                               may be NULL when count is 0.
 * @param[in] count              Number of entries, bounded by
 *                               CLAW_UTILS_ATTACHMENT_FENCE_MAX_PATHS.
 * @param[in] absolute_path      Absolute path about to be mutated.
 * @param[in] include_descendants Also conflict when a record or the manifest
 *                               self-path lies below the target (recursive
 *                               directory delete/rename).
 *
 * @return conflict classification; never ALLOWED for RESERVED self-paths.
 */
claw_attachment_mutation_t claw_utils_attachment_fence_check_paths(
    const char *data_root, const char *const *relative_paths, size_t count,
    const char *absolute_path, bool include_descendants);

#ifdef __cplusplus
}
#endif
