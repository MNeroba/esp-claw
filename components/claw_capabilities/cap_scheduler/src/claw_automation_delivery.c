/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Pure AUTO-05 delivery journal policy. See the header for the contract.
 */
#include "claw_automation_delivery.h"

#include <string.h>

static const char *const DELIVERY_STATE_NAMES[] = {
    [CLAW_AUTOMATION_DELIVERY_STATE_NONE] = "none",
    [CLAW_AUTOMATION_DELIVERY_STATE_PENDING] = "pending",
    [CLAW_AUTOMATION_DELIVERY_STATE_SENDING] = "sending",
    [CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED] = "delivered",
    [CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT] = "not_sent",
    [CLAW_AUTOMATION_DELIVERY_STATE_FAILED] = "failed",
    [CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN] = "unknown",
    [CLAW_AUTOMATION_DELIVERY_STATE_SKIPPED] = "skipped",
    [CLAW_AUTOMATION_DELIVERY_STATE_STORED] = "stored",
};

claw_automation_delivery_plan_t claw_automation_delivery_plan(
    bool notify,
    claw_automation_delivery_source_t source,
    bool transport_available)
{
    if (!notify || source == CLAW_AUTOMATION_DELIVERY_SOURCE_NONE) {
        return CLAW_AUTOMATION_DELIVERY_PLAN_SKIP;
    }
    if (source == CLAW_AUTOMATION_DELIVERY_SOURCE_WEB) {
        return CLAW_AUTOMATION_DELIVERY_PLAN_STORE;
    }
    if (source != CLAW_AUTOMATION_DELIVERY_SOURCE_EXTERNAL ||
            !transport_available) {
        return CLAW_AUTOMATION_DELIVERY_PLAN_NOT_SENT;
    }
    return CLAW_AUTOMATION_DELIVERY_PLAN_SEND;
}

claw_automation_delivery_state_t claw_automation_delivery_initial_state(
    claw_automation_delivery_plan_t plan)
{
    switch (plan) {
    case CLAW_AUTOMATION_DELIVERY_PLAN_SKIP:
        return CLAW_AUTOMATION_DELIVERY_STATE_SKIPPED;
    case CLAW_AUTOMATION_DELIVERY_PLAN_STORE:
        return CLAW_AUTOMATION_DELIVERY_STATE_STORED;
    case CLAW_AUTOMATION_DELIVERY_PLAN_SEND:
        return CLAW_AUTOMATION_DELIVERY_STATE_PENDING;
    case CLAW_AUTOMATION_DELIVERY_PLAN_NOT_SENT:
    default:
        return CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT;
    }
}

bool claw_automation_delivery_attempt_allowed(
    claw_automation_delivery_plan_t plan,
    bool provenance_write_ok)
{
    return plan == CLAW_AUTOMATION_DELIVERY_PLAN_SEND && provenance_write_ok;
}

claw_automation_delivery_state_t claw_automation_delivery_settle(
    claw_automation_delivery_plan_t plan,
    claw_automation_delivery_transport_t transport)
{
    if (plan == CLAW_AUTOMATION_DELIVERY_PLAN_SKIP) {
        return CLAW_AUTOMATION_DELIVERY_STATE_SKIPPED;
    }
    if (plan == CLAW_AUTOMATION_DELIVERY_PLAN_STORE) {
        return CLAW_AUTOMATION_DELIVERY_STATE_STORED;
    }
    if (plan != CLAW_AUTOMATION_DELIVERY_PLAN_SEND) {
        return CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT;
    }
    switch (transport) {
    case CLAW_AUTOMATION_DELIVERY_TRANSPORT_ACCEPTED:
        return CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED;
    case CLAW_AUTOMATION_DELIVERY_TRANSPORT_REJECTED:
        return CLAW_AUTOMATION_DELIVERY_STATE_FAILED;
    case CLAW_AUTOMATION_DELIVERY_TRANSPORT_AMBIGUOUS:
        return CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN;
    case CLAW_AUTOMATION_DELIVERY_TRANSPORT_UNATTEMPTED:
        return CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT;
    default:
        /* An unknown transport classification fails closed. */
        return CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN;
    }
}

bool claw_automation_delivery_state_confirmed(
    claw_automation_delivery_state_t state)
{
    return state == CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED ||
           state == CLAW_AUTOMATION_DELIVERY_STATE_STORED;
}

bool claw_automation_delivery_state_missed(claw_automation_delivery_state_t state)
{
    return state == CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT ||
           state == CLAW_AUTOMATION_DELIVERY_STATE_FAILED ||
           state == CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN;
}

bool claw_automation_delivery_baseline_allowed(
    claw_automation_delivery_state_t state,
    bool notify)
{
    if (!notify) {
        return true;
    }
    /* A skipped plan means policy/channel requested no notification. */
    return state == CLAW_AUTOMATION_DELIVERY_STATE_SKIPPED ||
           claw_automation_delivery_state_confirmed(state);
}

claw_automation_delivery_reconcile_t claw_automation_delivery_reconcile(
    const char *persisted_state,
    claw_automation_delivery_provenance_t provenance)
{
    claw_automation_delivery_reconcile_t result = {
        .outcome = CLAW_AUTOMATION_DELIVERY_STATE_NONE,
        .changed = false,
        .retry_safe = false,
    };
    claw_automation_delivery_state_t state;

    if (!claw_automation_delivery_state_parse(persisted_state, &state)) {
        return result;
    }
    result.outcome = state;

    if (state == CLAW_AUTOMATION_DELIVERY_STATE_SENDING) {
        /* A crash while the send was in flight: the peer may have accepted it.
         * Never resend; expose the outcome as unknown. */
        result.outcome = CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN;
        result.changed = true;
        return result;
    }
    if (state != CLAW_AUTOMATION_DELIVERY_STATE_PENDING) {
        return result;
    }
    if (provenance == CLAW_AUTOMATION_DELIVERY_PROVENANCE_PREPARED) {
        /* The journal proves no send started. Boot still does not send; it
         * records a visible miss with a retry-safe marker for a future
         * explicit user action. */
        result.outcome = CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT;
        result.retry_safe = true;
    } else {
        /* Legacy pending records may follow a completed send whose final
         * write was lost. Fail closed. */
        result.outcome = CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN;
    }
    result.changed = true;
    return result;
}

const char *claw_automation_delivery_state_name(
    claw_automation_delivery_state_t state)
{
    switch (state) {
    case CLAW_AUTOMATION_DELIVERY_STATE_NONE:
    case CLAW_AUTOMATION_DELIVERY_STATE_PENDING:
    case CLAW_AUTOMATION_DELIVERY_STATE_SENDING:
    case CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED:
    case CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT:
    case CLAW_AUTOMATION_DELIVERY_STATE_FAILED:
    case CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN:
    case CLAW_AUTOMATION_DELIVERY_STATE_SKIPPED:
    case CLAW_AUTOMATION_DELIVERY_STATE_STORED:
        return DELIVERY_STATE_NAMES[state];
    default:
        return "invalid";
    }
}

bool claw_automation_delivery_state_parse(
    const char *text,
    claw_automation_delivery_state_t *out_state)
{
    if (!text || !text[0] || !out_state) {
        return false;
    }
    if (strcmp(text, "unavailable") == 0) {
        /* Legacy AUTO-05 predecessor: the callback was missing or the first
         * record could not be written, so no send occurred. */
        *out_state = CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT;
        return true;
    }
    for (size_t i = 0; i < sizeof(DELIVERY_STATE_NAMES) / sizeof(DELIVERY_STATE_NAMES[0]); i++) {
        if (DELIVERY_STATE_NAMES[i] && strcmp(text, DELIVERY_STATE_NAMES[i]) == 0) {
            *out_state = (claw_automation_delivery_state_t)i;
            return true;
        }
    }
    return false;
}
