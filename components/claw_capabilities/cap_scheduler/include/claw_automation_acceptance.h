/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Pure scheduling-acceptance policy for AUTO-01.
 *
 * The scheduler API must never claim more than it can prove:
 *
 *   - an occurrence is `owned` only after a durable acceptance record that
 *     identifies the schedule and the planned occurrence time was written;
 *   - publication hands that owned occurrence to the event router, it does not
 *     execute it; the state becomes `published`;
 *   - the Automation Manager turns it into `dispatched` only after it persisted
 *     its own queued execution record;
 *   - a rejected publication/dispatch is terminal and keeps the occurrence
 *     visible as rejected;
 *   - an accepted occurrence whose dispatch/execution outcome cannot be proven
 *     after a restart is reported as `uncertain` and is never re-published
 *     automatically.
 *
 * `executed` and `delivered` are deliberately not scheduler states: execution
 * belongs to the Automation Manager and delivery to AUTO-05. The scheduler only
 * owns acceptance and the handoff, so a scheduler success means "durably
 * accepted", never "delivered".
 *
 * This header is independent from ESP-IDF, FreeRTOS and cJSON so the exact
 * production policy can be compiled and fault-injected by host tests.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Persisted acceptance state of one schedule entry. */
typedef enum {
    /** No acceptance record (legacy or never fired). */
    CLAW_AUTOMATION_ACCEPT_NONE = 0,
    /** Durable acceptance record written; publication not attempted yet. */
    CLAW_AUTOMATION_ACCEPT_OWNED,
    /** Handed to the event router queue; execution is not proven. */
    CLAW_AUTOMATION_ACCEPT_PUBLISHED,
    /** The Automation Manager durably queued its execution record. */
    CLAW_AUTOMATION_ACCEPT_DISPATCHED,
    /** Publication or dispatch was rejected; no execution will start. */
    CLAW_AUTOMATION_ACCEPT_REJECTED,
    /** Accepted, but handoff/execution outcome is unproven after a restart. */
    CLAW_AUTOMATION_ACCEPT_UNCERTAIN,
} claw_automation_accept_state_t;

/** Classified result of the publication or dispatch attempt. */
typedef enum {
    CLAW_AUTOMATION_ACCEPT_ATTEMPT_OK = 0,
    /** Definitively rejected (queue full, invalid state, missing target). */
    CLAW_AUTOMATION_ACCEPT_ATTEMPT_REJECTED,
    /** The attempt timed out before anything was handed off. */
    CLAW_AUTOMATION_ACCEPT_ATTEMPT_TIMEOUT,
    /** The attempt may have reached the consumer; never retry blindly. */
    CLAW_AUTOMATION_ACCEPT_ATTEMPT_AMBIGUOUS,
} claw_automation_accept_attempt_t;

#define CLAW_AUTOMATION_ACCEPT_EVENT_ID_LEN 24
#define CLAW_AUTOMATION_OCCURRENCE_KEY_LEN  96

const char *claw_automation_accept_state_name(claw_automation_accept_state_t state);
bool claw_automation_accept_state_parse(const char *text,
                                        claw_automation_accept_state_t *out_state);

/**
 * Result of writing the acceptance record before publication.
 *
 * A failed write returns NONE: the scheduler does not own the run and MUST NOT
 * publish it. Only OWNED permits publication.
 */
claw_automation_accept_state_t claw_automation_accept_prepare(bool persist_ok);

/** True only for an owned occurrence whose durable record was written. */
bool claw_automation_accept_publish_allowed(claw_automation_accept_state_t state);

/** Apply the publication attempt to an owned occurrence. Unknown prior states
 *  fail closed to UNCERTAIN instead of being treated as success. */
claw_automation_accept_state_t claw_automation_accept_after_publish(
    claw_automation_accept_state_t owned_state,
    claw_automation_accept_attempt_t attempt);

/** Apply the Automation Manager's durable-queue result to a published
 *  occurrence. A manager success is still not execution success. */
claw_automation_accept_state_t claw_automation_accept_after_dispatch(
    claw_automation_accept_state_t published_state,
    claw_automation_accept_attempt_t attempt);

/** Boot reconciliation: owned/published occurrences become uncertain. All
 *  other states are preserved. Never replays an occurrence. */
claw_automation_accept_state_t claw_automation_accept_reconcile_boot(
    claw_automation_accept_state_t persisted_state);

/** True when the scheduler API may report success: the occurrence is durably
 *  accepted and was handed off at least to the event router. */
bool claw_automation_accept_api_success(claw_automation_accept_state_t state);

/** True when the accepted occurrence already advanced the scheduler run
 *  counter and must not be accepted twice. */
bool claw_automation_accept_counts_run(claw_automation_accept_state_t state);

/**
 * Duplicate-occurrence guard. The same schedule id plus planned time is one
 * occurrence; a re-entry while that occurrence is owned/handed off is a
 * duplicate and must not publish or advance the run counter again.
 */
bool claw_automation_accept_duplicate(claw_automation_accept_state_t persisted_state,
                                      int64_t persisted_planned_ms,
                                      int64_t planned_ms);

/**
 * A one-shot entry may be reported COMPLETED only when publication succeeded.
 * An owned, rejected or uncertain occurrence stays visible as an error.
 */
bool claw_automation_accept_once_completed(claw_automation_accept_state_t state,
                                           bool once);

/** Stable, collision-resistant router event id for one occurrence. */
void claw_automation_accept_event_id(const char *schedule_id,
                                     int64_t planned_ms,
                                     char *out,
                                     size_t out_size);

/** Stable identity string ("<schedule_id>:<planned_ms>"). */
void claw_automation_accept_occurrence_key(const char *schedule_id,
                                           int64_t planned_ms,
                                           char *out,
                                           size_t out_size);

#ifdef __cplusplus
}
#endif
