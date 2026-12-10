/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <stdio.h>
#include "claw_memory_history_window.h"

#define CLAW_CHECKPOINT_TEXT_MAX 2048U
#define CLAW_CHECKPOINT_HASH_SIZE 32U

typedef struct {
    uint32_t revision;
    uint32_t covered;
    unsigned char hash[CLAW_CHECKPOINT_HASH_SIZE];
    char text[CLAW_CHECKPOINT_TEXT_MAX + 1];
    int slot;
} claw_history_checkpoint_t;

/* Caller serializes history access. Return 1 for verified, 0 for absent or
 * stale, -1 for I/O/allocation failure. Never interpret a legacy skip marker. */
int claw_checkpoint_load(const char *data_path, FILE *data,
                         const claw_memory_session_index_entry_t *entries, size_t count,
                         claw_history_checkpoint_t *out);
bool claw_checkpoint_hash(FILE *data, const claw_memory_session_index_entry_t *entries,
                          size_t covered, unsigned char out[CLAW_CHECKPOINT_HASH_SIZE]);
/* Select a complete-turn boundary. Keep at least keep visible messages,
 * and process at most byte_limit new raw bytes in one incremental request. */
size_t claw_checkpoint_select(const claw_memory_session_index_entry_t *entries,
                              size_t count, size_t floor, size_t keep, size_t byte_limit);
bool claw_checkpoint_text_valid(const char *text);
/* prior must be the result of a fresh load, or a zero state with slot -1.
 * Writes only the inactive slot. The other verified slot is untouched. */
bool claw_checkpoint_save(const char *data_path, const claw_history_checkpoint_t *prior,
                          size_t covered, const unsigned char hash[CLAW_CHECKPOINT_HASH_SIZE],
                          const char *text);
bool claw_checkpoint_clear(const char *data_path);
