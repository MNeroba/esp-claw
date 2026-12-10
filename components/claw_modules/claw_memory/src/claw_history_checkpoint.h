/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include "claw_memory_history_window.h"

#define CLAW_CHECKPOINT_TEXT_MAX 2048U
#define CLAW_CHECKPOINT_HASH_SIZE 32U

/* Maximum raw history bytes re-read to verify one checkpoint. The summary
 * text covers every record before `covered`; only the raw-byte window
 * [base, covered) is re-verified on load. Keeping the window at 512 KiB keeps
 * the history_lock hold time independent of how long retained history grows.
 * A checkpoint that would need a larger window is not extended; the caller
 * rebases the window at a complete-turn boundary instead (see the plan API). */
#define CLAW_CHECKPOINT_MAX_WINDOW_BYTES (512U * 1024U)

typedef struct {
    uint32_t revision;
    /* Complete-turn boundary: every indexed record before it is summarized. */
    uint32_t covered;
    /* First record of the re-verified raw window. Zero for a normal
     * checkpoint. A bounded rebase advances it at a complete-turn boundary
     * once [base, covered) would exceed CLAW_CHECKPOINT_MAX_WINDOW_BYTES.
     * The summary text is still cumulative from history start. */
    uint32_t base;
    unsigned char hash[CLAW_CHECKPOINT_HASH_SIZE];
    char text[CLAW_CHECKPOINT_TEXT_MAX + 1];
    int slot;
} claw_history_checkpoint_t;

/* What a summary call may do next. INVALID means the supplied position or
 * window cannot be used at all; BOUNDED means a complete turn exists but no
 * request can represent it within the delta/window limits. Both are explicit
 * "no write" outcomes: raw history and both checkpoint slots stay untouched. */
typedef enum {
    CLAW_CHECKPOINT_PLAN_INVALID = -2,
    CLAW_CHECKPOINT_PLAN_BOUNDED = -1,
    CLAW_CHECKPOINT_PLAN_NONE = 0,
    CLAW_CHECKPOINT_PLAN_ADVANCE = 1,
    CLAW_CHECKPOINT_PLAN_REBASE = 2,
} claw_checkpoint_plan_status_t;

typedef struct {
    claw_checkpoint_plan_status_t status;
    /* Window start and coverage end to persist for ADVANCE/REBASE. For
     * NONE/BOUNDED these repeat the input position. */
    size_t base;
    size_t covered;
    /* Raw bytes in [base, covered) after the planned step. */
    size_t window_bytes;
    /* New raw bytes in [prior_covered, covered). */
    size_t delta_bytes;
} claw_checkpoint_plan_t;

/* Caller serializes history access. Return 1 for a verified checkpoint (the
 * highest revision among usable slots), 0 for absent or stale, -1 when no
 * checkpoint can be trusted (shared-history read failure, allocation/path
 * failure, or a slot-local I/O failure with no verified slot). A checkpoint
 * whose stored window exceeds CLAW_CHECKPOINT_MAX_WINDOW_BYTES is stale rather
 * than unreadable: it is bounded policy, not an I/O failure. A slot-local
 * open/read/close error never discards a checkpoint verified in the other
 * slot. Output is cleared on 0/-1. Legacy CSM2 slots load with base=0. Never
 * interpret a legacy skip marker. */
int claw_checkpoint_load(const char *data_path, FILE *data,
                         const claw_memory_session_index_entry_t *entries, size_t count,
                         claw_history_checkpoint_t *out);
/* Hash raw bytes and offset/length/type/backend fields for [base, covered).
 * Fails on I/O errors, a malformed/oversized window or a record that does not
 * end in '\n'; callers distinguish a stale window before calling this. */
bool claw_checkpoint_hash_range(FILE *data,
                                const claw_memory_session_index_entry_t *entries,
                                size_t base, size_t covered,
                                unsigned char out[CLAW_CHECKPOINT_HASH_SIZE]);
/* Choose the next bounded incremental step from (base, covered):
 *  - ADVANCE: keep the window start and add <= delta_limit raw bytes ending at
 *    a complete turn, keeping at least `keep` visible messages after it.
 *  - REBASE: the window cannot grow by a complete turn but retained history
 *    can; move `base` forward to a complete-turn boundary so at most half of
 *    window_limit stays verified, then advance. The cumulative summary text is
 *    preserved. This is the recovery for histories longer than the ceiling.
 *  - NONE: no eligible complete turn (fewer than `keep` visible messages).
 *  - BOUNDED: a complete turn exists but one request cannot carry it (for
 *    example a single record larger than delta_limit).
 *  - INVALID: bad arguments/position or an already oversized window.
 * Never reads the history file; only the in-memory index is scanned. */
void claw_checkpoint_plan(const claw_memory_session_index_entry_t *entries, size_t count,
                          size_t base, size_t covered, size_t keep,
                          size_t delta_limit, size_t window_limit,
                          claw_checkpoint_plan_t *out);
bool claw_checkpoint_text_valid(const char *text);
/* prior must be the result of a fresh load, or a zero state with slot -1.
 * Writes only the inactive slot. The other verified slot is untouched.
 * `base` may stay equal to prior->base (normal advance) or move forward at a
 * complete-turn boundary (bounded rebase); `covered` must advance. */
bool claw_checkpoint_save(const char *data_path, const claw_history_checkpoint_t *prior,
                          size_t base, size_t covered,
                          const unsigned char hash[CLAW_CHECKPOINT_HASH_SIZE],
                          const char *text);
bool claw_checkpoint_clear(const char *data_path);
