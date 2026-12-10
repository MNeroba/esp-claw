/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Pure AUTO-01 scheduling-acceptance policy. See the header for the contract.
 */
#include "claw_automation_acceptance.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static const char *const ACCEPT_STATE_NAMES[] = {
    [CLAW_AUTOMATION_ACCEPT_NONE] = "none",
    [CLAW_AUTOMATION_ACCEPT_OWNED] = "owned",
    [CLAW_AUTOMATION_ACCEPT_PUBLISHED] = "published",
    [CLAW_AUTOMATION_ACCEPT_DISPATCHED] = "dispatched",
    [CLAW_AUTOMATION_ACCEPT_REJECTED] = "rejected",
    [CLAW_AUTOMATION_ACCEPT_UNCERTAIN] = "uncertain",
};

const char *claw_automation_accept_state_name(claw_automation_accept_state_t state)
{
    switch (state) {
    case CLAW_AUTOMATION_ACCEPT_NONE:
    case CLAW_AUTOMATION_ACCEPT_OWNED:
    case CLAW_AUTOMATION_ACCEPT_PUBLISHED:
    case CLAW_AUTOMATION_ACCEPT_DISPATCHED:
    case CLAW_AUTOMATION_ACCEPT_REJECTED:
    case CLAW_AUTOMATION_ACCEPT_UNCERTAIN:
        return ACCEPT_STATE_NAMES[state];
    default:
        return "invalid";
    }
}

bool claw_automation_accept_state_parse(const char *text,
                                        claw_automation_accept_state_t *out_state)
{
    if (!text || !text[0] || !out_state) {
        return false;
    }
    for (size_t i = 0; i < sizeof(ACCEPT_STATE_NAMES) / sizeof(ACCEPT_STATE_NAMES[0]); i++) {
        if (ACCEPT_STATE_NAMES[i] && strcmp(text, ACCEPT_STATE_NAMES[i]) == 0) {
            *out_state = (claw_automation_accept_state_t)i;
            return true;
        }
    }
    return false;
}

claw_automation_accept_state_t claw_automation_accept_prepare(bool persist_ok)
{
    /* Without a durable record there is no ownership, so no publication. */
    return persist_ok ? CLAW_AUTOMATION_ACCEPT_OWNED : CLAW_AUTOMATION_ACCEPT_NONE;
}

bool claw_automation_accept_publish_allowed(claw_automation_accept_state_t state)
{
    return state == CLAW_AUTOMATION_ACCEPT_OWNED;
}

claw_automation_accept_state_t claw_automation_accept_after_publish(
    claw_automation_accept_state_t owned_state,
    claw_automation_accept_attempt_t attempt)
{
    if (owned_state != CLAW_AUTOMATION_ACCEPT_OWNED) {
        /* A transition from any other state is not proven; fail closed. */
        return CLAW_AUTOMATION_ACCEPT_UNCERTAIN;
    }
    switch (attempt) {
    case CLAW_AUTOMATION_ACCEPT_ATTEMPT_OK:
        return CLAW_AUTOMATION_ACCEPT_PUBLISHED;
    case CLAW_AUTOMATION_ACCEPT_ATTEMPT_REJECTED:
    case CLAW_AUTOMATION_ACCEPT_ATTEMPT_TIMEOUT:
        return CLAW_AUTOMATION_ACCEPT_REJECTED;
    case CLAW_AUTOMATION_ACCEPT_ATTEMPT_AMBIGUOUS:
        return CLAW_AUTOMATION_ACCEPT_UNCERTAIN;
    default:
        return CLAW_AUTOMATION_ACCEPT_UNCERTAIN;
    }
}

claw_automation_accept_state_t claw_automation_accept_after_dispatch(
    claw_automation_accept_state_t published_state,
    claw_automation_accept_attempt_t attempt)
{
    if (published_state != CLAW_AUTOMATION_ACCEPT_PUBLISHED &&
            published_state != CLAW_AUTOMATION_ACCEPT_OWNED) {
        return CLAW_AUTOMATION_ACCEPT_UNCERTAIN;
    }
    switch (attempt) {
    case CLAW_AUTOMATION_ACCEPT_ATTEMPT_OK:
        return CLAW_AUTOMATION_ACCEPT_DISPATCHED;
    case CLAW_AUTOMATION_ACCEPT_ATTEMPT_REJECTED:
    case CLAW_AUTOMATION_ACCEPT_ATTEMPT_TIMEOUT:
        return CLAW_AUTOMATION_ACCEPT_REJECTED;
    case CLAW_AUTOMATION_ACCEPT_ATTEMPT_AMBIGUOUS:
        return CLAW_AUTOMATION_ACCEPT_UNCERTAIN;
    default:
        return CLAW_AUTOMATION_ACCEPT_UNCERTAIN;
    }
}

claw_automation_accept_state_t claw_automation_accept_reconcile_boot(
    claw_automation_accept_state_t persisted_state)
{
    if (persisted_state == CLAW_AUTOMATION_ACCEPT_OWNED ||
            persisted_state == CLAW_AUTOMATION_ACCEPT_PUBLISHED) {
        /* The RAM queue and the router queue did not survive the restart. The
         * occurrence may or may not have executed before the restart; report
         * it as uncertain and never re-publish it. */
        return CLAW_AUTOMATION_ACCEPT_UNCERTAIN;
    }
    return persisted_state;
}

bool claw_automation_accept_api_success(claw_automation_accept_state_t state)
{
    return state == CLAW_AUTOMATION_ACCEPT_PUBLISHED ||
           state == CLAW_AUTOMATION_ACCEPT_DISPATCHED;
}

bool claw_automation_accept_counts_run(claw_automation_accept_state_t state)
{
    return state == CLAW_AUTOMATION_ACCEPT_OWNED ||
           state == CLAW_AUTOMATION_ACCEPT_PUBLISHED ||
           state == CLAW_AUTOMATION_ACCEPT_DISPATCHED ||
           state == CLAW_AUTOMATION_ACCEPT_UNCERTAIN;
}

bool claw_automation_accept_duplicate(claw_automation_accept_state_t persisted_state,
                                      int64_t persisted_planned_ms,
                                      int64_t planned_ms)
{
    if (persisted_planned_ms != planned_ms) {
        return false;
    }
    switch (persisted_state) {
    case CLAW_AUTOMATION_ACCEPT_OWNED:
    case CLAW_AUTOMATION_ACCEPT_PUBLISHED:
    case CLAW_AUTOMATION_ACCEPT_DISPATCHED:
    case CLAW_AUTOMATION_ACCEPT_UNCERTAIN:
        return true;
    case CLAW_AUTOMATION_ACCEPT_NONE:
    case CLAW_AUTOMATION_ACCEPT_REJECTED:
    default:
        return false;
    }
}

bool claw_automation_accept_once_completed(claw_automation_accept_state_t state,
                                           bool once)
{
    return once && (state == CLAW_AUTOMATION_ACCEPT_PUBLISHED ||
                    state == CLAW_AUTOMATION_ACCEPT_DISPATCHED);
}

void claw_automation_accept_event_id(const char *schedule_id,
                                     int64_t planned_ms,
                                     char *out,
                                     size_t out_size)
{
    uint32_t hash = 2166136261u;

    if (!out || out_size == 0) {
        return;
    }
    /* FNV-1a over the stable occurrence identity. Unlike the old timestamp-only
     * id this cannot collide between two schedules firing in the same tick. */
    for (const unsigned char *cursor = (const unsigned char *)(schedule_id ? schedule_id : "");
            *cursor; cursor++) {
        hash ^= *cursor;
        hash *= 16777619u;
    }
    hash ^= (unsigned char)':';
    hash *= 16777619u;
    for (int shift = 56; shift >= 0; shift -= 8) {
        hash ^= (uint32_t)((uint64_t)planned_ms >> shift) & 0xffu;
        hash *= 16777619u;
    }
    snprintf(out, out_size, "sch-%08" PRIx32, hash);
}

void claw_automation_accept_occurrence_key(const char *schedule_id,
                                           int64_t planned_ms,
                                           char *out,
                                           size_t out_size)
{
    if (!out || out_size == 0) {
        return;
    }
    snprintf(out, out_size, "%s:%" PRId64, schedule_id ? schedule_id : "", planned_ms);
}
