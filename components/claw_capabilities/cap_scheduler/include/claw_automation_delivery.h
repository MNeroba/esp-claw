/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Pure notification-delivery journal and outcome policy for automations.
 *
 * Delivery is deliberately separate from execution: a run may succeed even
 * when its notification is rejected, ambiguous, skipped or never attempted.
 * The journal distinguishes what is actually proven:
 *
 *   - nothing is claimed before the result record is durable;
 *   - `pending` records that delivery was prepared but no send started;
 *   - `sending` records that the send started and its acceptance is unknown;
 *   - `delivered`/`stored` are confirmed local or remote acceptance;
 *   - `not_sent`/`failed`/`unknown` are terminal misses.
 *
 * A transport that cannot prove whether a request reached the peer MUST map to
 * `AMBIGUOUS`. Such an outcome is persisted as `unknown` and is never retried
 * automatically; only a `pending` record with explicit "prepared" provenance
 * proves that a send never started.
 *
 * This header is independent from ESP-IDF, FreeRTOS and cJSON so the exact
 * production policy can be compiled by host tests.
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Persisted delivery journal state. */
typedef enum {
    /** No delivery state was persisted (legacy/absent record). */
    CLAW_AUTOMATION_DELIVERY_STATE_NONE = 0,
    /** Result is durable, notification prepared, no send started. */
    CLAW_AUTOMATION_DELIVERY_STATE_PENDING,
    /** A send attempt started; acceptance may be unknown after a crash. */
    CLAW_AUTOMATION_DELIVERY_STATE_SENDING,
    /** The transport or local Web record confirmed acceptance. */
    CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED,
    /** Proven not sent: no transport call was made. */
    CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT,
    /** A send was attempted and definitively rejected. */
    CLAW_AUTOMATION_DELIVERY_STATE_FAILED,
    /** A send was attempted but acceptance is not proven. */
    CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN,
    /** Notification policy/channel required no delivery. */
    CLAW_AUTOMATION_DELIVERY_STATE_SKIPPED,
    /** Web delivery was persisted as part of the execution record. */
    CLAW_AUTOMATION_DELIVERY_STATE_STORED,
} claw_automation_delivery_state_t;

/** Where the notification is expected to be delivered. */
typedef enum {
    CLAW_AUTOMATION_DELIVERY_SOURCE_NONE = 0,
    CLAW_AUTOMATION_DELIVERY_SOURCE_WEB,
    CLAW_AUTOMATION_DELIVERY_SOURCE_EXTERNAL,
} claw_automation_delivery_source_t;

/** Pre-send decision for one requested notification. */
typedef enum {
    /** No notification is required by policy/channel. */
    CLAW_AUTOMATION_DELIVERY_PLAN_SKIP = 0,
    /** The durable Web record itself is the delivery. */
    CLAW_AUTOMATION_DELIVERY_PLAN_STORE,
    /** An external transport call may be attempted. */
    CLAW_AUTOMATION_DELIVERY_PLAN_SEND,
    /** A notification was requested but cannot be attempted safely. */
    CLAW_AUTOMATION_DELIVERY_PLAN_NOT_SENT,
} claw_automation_delivery_plan_t;

/**
 * Transport classification at the manager boundary.
 *
 * The legacy callback only returns esp_err_t; it cannot distinguish a local
 * pre-send rejection from a timeout after the peer accepted the message. Such
 * a callback therefore maps non-OK results to `AMBIGUOUS`, never to
 * `REJECTED`.
 */
typedef enum {
    /** No transport call was made. */
    CLAW_AUTOMATION_DELIVERY_TRANSPORT_UNATTEMPTED = 0,
    /** The transport confirmed acceptance. */
    CLAW_AUTOMATION_DELIVERY_TRANSPORT_ACCEPTED,
    /** The transport definitively rejected the request (not accepted). */
    CLAW_AUTOMATION_DELIVERY_TRANSPORT_REJECTED,
    /** The transport cannot prove whether the request was accepted. */
    CLAW_AUTOMATION_DELIVERY_TRANSPORT_AMBIGUOUS,
} claw_automation_delivery_transport_t;

/** What the persisted journal proves about a send attempt. */
typedef enum {
    /** No provenance field: a pre-AUTO-05 record, so the outcome is unknown. */
    CLAW_AUTOMATION_DELIVERY_PROVENANCE_LEGACY = 0,
    /** The journal explicitly says no send started. */
    CLAW_AUTOMATION_DELIVERY_PROVENANCE_PREPARED,
    /** The journal explicitly says a send started. */
    CLAW_AUTOMATION_DELIVERY_PROVENANCE_ATTEMPTED,
} claw_automation_delivery_provenance_t;

/** Boot reconciliation result for one terminal execution record. */
typedef struct {
    /** State to persist; only meaningful when #changed is true. */
    claw_automation_delivery_state_t outcome;
    /** The persisted record must be rewritten. */
    bool changed;
    /** Provenance proves that no send started, so a future explicit retry is
     *  safe. Boot reconciliation itself never sends. */
    bool retry_safe;
} claw_automation_delivery_reconcile_t;

/**
 * Decide what may happen for one notification after the execution result was
 * computed. `transport_available` is only consulted for an external channel.
 */
claw_automation_delivery_plan_t claw_automation_delivery_plan(
    bool notify,
    claw_automation_delivery_source_t source,
    bool transport_available);

/** Journal state written together with the terminal result. */
claw_automation_delivery_state_t claw_automation_delivery_initial_state(
    claw_automation_delivery_plan_t plan);

/**
 * True only when a send may be invoked. A `SEND` plan additionally requires
 * the `sending` provenance marker to be durable first; if that write fails the
 * caller must not send and settles with `UNATTEMPTED` instead.
 */
bool claw_automation_delivery_attempt_allowed(
    claw_automation_delivery_plan_t plan,
    bool provenance_write_ok);

/** Map the transport outcome to the terminal journal state. */
claw_automation_delivery_state_t claw_automation_delivery_settle(
    claw_automation_delivery_plan_t plan,
    claw_automation_delivery_transport_t transport);

/** Delivered or stored: the notification is confirmed. */
bool claw_automation_delivery_state_confirmed(
    claw_automation_delivery_state_t state);

/** Terminal not-delivered states that must stay visible as misses. */
bool claw_automation_delivery_state_missed(claw_automation_delivery_state_t state);

/**
 * The comparison baseline may advance only when no notification was required
 * or the notification was confirmed. A skipped plan means the policy/channel
 * intentionally requested no delivery, so it does not block the baseline.
 */
bool claw_automation_delivery_baseline_allowed(
    claw_automation_delivery_state_t state,
    bool notify);

/**
 * Conservatively reconcile a terminal execution left with `pending`/`sending`
 * delivery on boot. No send is performed here.
 *
 * `pending` is reconciled to `not_sent` only when provenance explicitly says
 * no attempt started; legacy or attempted `pending` records, and every
 * `sending` record, become `unknown` and are never retried automatically.
 */
claw_automation_delivery_reconcile_t claw_automation_delivery_reconcile(
    const char *persisted_state,
    claw_automation_delivery_provenance_t provenance);

/** Stable persisted string, e.g. "delivered" or "not_sent". */
const char *claw_automation_delivery_state_name(
    claw_automation_delivery_state_t state);

/** Parse a persisted state; legacy "unavailable" maps to `not_sent`. */
bool claw_automation_delivery_state_parse(
    const char *text,
    claw_automation_delivery_state_t *out_state);

#ifdef __cplusplus
}
#endif
