/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t offset;
    uint32_t length;
    uint8_t record_type;
    uint8_t backend_format;
} __attribute__((packed)) claw_memory_session_index_entry_t;

/* A user message inside a running turn is not a new safe cut point. */
static inline bool claw_history_turn_boundary(const claw_memory_session_index_entry_t *entries,
                                             size_t i, uint8_t user_type, uint8_t final_type)
{
    return entries[i].record_type == user_type &&
           (i == 0 || entries[i - 1].record_type == final_type);
}

/* Retain the full post-summary range if it fits. Otherwise keep a bounded
 * suffix of whole turns, counting visible user/final records only. Return
 * false rather than truncate the newest turn when even that turn is too big.
 * The caller validates the index and supplies a raw-record byte budget. */
static inline bool claw_history_window_select(const claw_memory_session_index_entry_t *entries,
                                             size_t count, size_t floor,
                                             size_t recent_messages, size_t budget,
                                             uint8_t user_type, uint8_t final_type,
                                             size_t *out_start)
{
    if (!entries || !out_start || floor >= count || !budget ||
            !claw_history_turn_boundary(entries, floor, user_type, final_type)) {
        return false;
    }
    size_t bytes = 0;
    bool fits = true;
    for (size_t i = floor; i < count; ++i) {
        if (entries[i].length > budget - bytes) {
            fits = false;
            break;
        }
        bytes += entries[i].length;
    }
    if (fits) {
        *out_start = floor;
        return true;
    }
    if (!recent_messages) recent_messages = 1;
    size_t start = count;
    size_t visible = 0;
    bytes = 0;
    for (size_t i = count; i > floor;) {
        --i;
        if (entries[i].length > budget - bytes) break;
        bytes += entries[i].length;
        if (entries[i].record_type == user_type || entries[i].record_type == final_type) {
            ++visible;
        }
        if (claw_history_turn_boundary(entries, i, user_type, final_type)) {
            start = i;
            if (visible >= recent_messages) break;
        }
    }
    if (start == count) return false;
    *out_start = start;
    return true;
}
