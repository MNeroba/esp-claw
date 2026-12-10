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

/* Committed history generation support.
 *
 * The legacy session pair is <data_path> + <data_path>.idx. A physical
 * compaction writes a complete new pair and only then publishes a small
 * commit marker. Markers live in two alternating fixed slots, so a reader
 * always sees either the previous marker or the fully written new one; no
 * rename-over-existing operation is needed for publication.
 *
 * The caller must serialize access (claw_memory history_lock) and validate
 * the returned pair with the session index parser. No function here changes
 * the active pair except marker_publish (after the caller verified the new
 * generation) and delete_artifacts (session deletion). */

#define CLAW_MEMORY_SESSION_GEN_MAGIC   0x31474843u /* "CHG1" */
#define CLAW_MEMORY_SESSION_GEN_VERSION 1
#define CLAW_MEMORY_SESSION_GEN_SLOTS   2
#define CLAW_MEMORY_SESSION_CHECKSUM_SEED 2166136261u /* FNV-1a */

/* Per-pair write-ahead marker for one interrupted append transaction. It is a
 * sibling artifact, not part of the data/index format, and is removed with
 * the pair/generation it belongs to. */
#define CLAW_MEMORY_SESSION_ROUND_SUFFIX     ".round"
#define CLAW_MEMORY_SESSION_ROUND_TMP_SUFFIX ".round.tmp"

/* Internal marker-slot read outcomes. */
enum {
    SESSION_GEN_SLOT_ABSENT = 0,
    SESSION_GEN_SLOT_VALID = 1,
    SESSION_GEN_SLOT_INVALID = -1,
};

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t header_size;
    uint32_t generation;
    /* Generation that was active before this marker. It may be removed once
     * this marker is verified; it is a cleanup hint for interrupted commits. */
    uint32_t obsolete_generation;
    /* Bytes present when the marker was published. Later appends may only
     * grow the pair; a smaller file proves truncation and fails closed. */
    uint32_t data_size;
    uint32_t idx_size;
    uint32_t entry_count;
    uint32_t checksum;
} __attribute__((packed)) claw_memory_session_gen_marker_t;

_Static_assert(sizeof(claw_memory_session_gen_marker_t) == 32,
               "session history commit marker size must remain fixed");

typedef struct {
    /* 0 selects the legacy pair (data_path and data_path.idx). */
    uint32_t generation;
    char *data_path;
    char *idx_path;
} claw_memory_session_pair_t;

/* Resolve the active committed pair without creating, deleting or modifying
 * anything. No marker artifact selects the legacy pair. A present but invalid
 * marker, a marked generation with missing files or a size mismatch fails
 * closed with ESP_ERR_INVALID_STATE so the caller never silently falls back
 * to an older pair or recreates empty history. */
esp_err_t claw_memory_session_pair_resolve(const char *data_path,
                                           claw_memory_session_pair_t *out_pair);

void claw_memory_session_pair_free(claw_memory_session_pair_t *pair);

/* Build the staged data/idx paths for a generation. The caller owns both
 * strings. This does not touch the filesystem or any marker. */
esp_err_t claw_memory_session_gen_paths(const char *data_path, uint32_t generation,
                                        char **out_data_path, char **out_idx_path);

/* Report whether an unmarked generation artifact exists. Used only when no
 * marker was found, to prevent empty-history creation after marker loss. */
bool claw_memory_session_gen_unmarked_artifacts_exist(const char *data_path);

/* Publish a marker for a fully written and verified generation. The marker is
 * staged, flushed, synced and renamed into the slot not holding the active
 * marker, then re-read and compared. On ESP_ERR_INVALID_STATE publication may
 * have happened; the caller must retain the generation files. Other errors
 * leave the active marker pair unchanged. */
esp_err_t claw_memory_session_gen_marker_publish(const char *data_path,
                                                 uint32_t generation,
                                                 uint32_t data_size,
                                                 uint32_t idx_size,
                                                 uint32_t entry_count);

/* Remove generation files superseded by the active pair plus any uncommitted
 * next_generation files. The active pair itself is never removed. */
esp_err_t claw_memory_session_gen_cleanup_stale(const char *data_path,
                                                const claw_memory_session_pair_t *active,
                                                uint32_t next_generation);

/* Remove every artifact derivable from the marker slots (legacy pair, marked
 * generations, one uncommitted neighbor, marker slots and marker temp file).
 * Corrupt markers are not trusted to select files. */
esp_err_t claw_memory_session_gen_delete_artifacts(const char *data_path,
                                                   bool *out_deleted_any);
