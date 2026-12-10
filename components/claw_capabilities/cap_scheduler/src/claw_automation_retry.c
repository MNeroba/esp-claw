/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Pure retry and outcome policy for Agent automation attempts. Keeping this
 * translation unit free of ESP-IDF includes lets host tests compile the exact
 * production policy without stubs.
 */
#include "claw_automation_retry.h"

#include <stddef.h>

claw_automation_attempt_outcome_t claw_automation_attempt_outcome_classify(
    const claw_automation_core_outcome_t *core)
{
    if (!core || !core->response_received) {
        /* No confirmed response: fail closed, a capability may have run. */
        return CLAW_AUTOMATION_ATTEMPT_UNKNOWN;
    }
    if (core->tool_effects_uncertain) {
        /* Explicit uncertainty dominates the dispatch count: the core could
         * not build or persist at least one dispatched tool result. */
        return CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNCERTAIN;
    }
    if (core->tool_calls_dispatched > 0) {
        return core->context_persisted ? CLAW_AUTOMATION_ATTEMPT_EFFECTS_CONFIRMED :
               CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNSAVED;
    }
    /* Nothing was dispatched, so an unpersisted context cannot replay an
     * external side effect. It is still stored explicitly for observability. */
    return CLAW_AUTOMATION_ATTEMPT_PRE_DISPATCH;
}

bool claw_automation_attempt_outcome_may_succeed(
    claw_automation_attempt_outcome_t outcome)
{
    return outcome == CLAW_AUTOMATION_ATTEMPT_PRE_DISPATCH ||
           outcome == CLAW_AUTOMATION_ATTEMPT_EFFECTS_CONFIRMED;
}

const char *claw_automation_attempt_outcome_name(
    claw_automation_attempt_outcome_t outcome)
{
    switch (outcome) {
    case CLAW_AUTOMATION_ATTEMPT_PRE_DISPATCH:
        return "pre_dispatch";
    case CLAW_AUTOMATION_ATTEMPT_EFFECTS_CONFIRMED:
        return "effects_confirmed";
    case CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNSAVED:
        return "effects_unsaved";
    case CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNCERTAIN:
        return "effects_uncertain";
    case CLAW_AUTOMATION_ATTEMPT_UNKNOWN:
    default:
        return "unknown";
    }
}

claw_automation_retry_decision_t claw_automation_retry_decide(
    const claw_automation_retry_state_t *state)
{
    if (!state) {
        /* Caller bug or missing accounting: never retry by default. */
        return CLAW_AUTOMATION_RETRY_DENIED_OUTCOME_UNKNOWN;
    }
    if (!state->agent_task) {
        /* Legacy reminder/capability paths keep their no-retry behavior. */
        return CLAW_AUTOMATION_RETRY_DENIED_NOT_AGENT;
    }
    if (state->cancelled) {
        return CLAW_AUTOMATION_RETRY_DENIED_CANCELLED;
    }
    if (!state->transient) {
        return CLAW_AUTOMATION_RETRY_DENIED_NOT_TRANSIENT;
    }
    if (state->attempts_done >= state->max_retries) {
        return CLAW_AUTOMATION_RETRY_DENIED_ATTEMPTS_EXHAUSTED;
    }
    if (!state->core.response_received) {
        /* Pre-dispatch eligibility is unproven: fail closed. */
        return CLAW_AUTOMATION_RETRY_DENIED_OUTCOME_UNKNOWN;
    }
    if (state->core.tool_calls_dispatched > 0) {
        /* The whole run may be replayed by a fresh Agent request. Any dispatch
         * attempt is enough to forbid that without an idempotency guarantee. */
        return CLAW_AUTOMATION_RETRY_DENIED_DISPATCHED;
    }
    if (state->core.tool_effects_uncertain) {
        return CLAW_AUTOMATION_RETRY_DENIED_EFFECTS_UNCERTAIN;
    }
    return CLAW_AUTOMATION_RETRY_ALLOWED;
}

bool claw_automation_retry_is_allowed(const claw_automation_retry_state_t *state)
{
    return claw_automation_retry_decide(state) == CLAW_AUTOMATION_RETRY_ALLOWED;
}

const char *claw_automation_retry_decision_name(
    claw_automation_retry_decision_t decision)
{
    switch (decision) {
    case CLAW_AUTOMATION_RETRY_ALLOWED:
        return "allowed";
    case CLAW_AUTOMATION_RETRY_DENIED_NOT_AGENT:
        return "not_agent";
    case CLAW_AUTOMATION_RETRY_DENIED_CANCELLED:
        return "cancelled";
    case CLAW_AUTOMATION_RETRY_DENIED_NOT_TRANSIENT:
        return "not_transient";
    case CLAW_AUTOMATION_RETRY_DENIED_ATTEMPTS_EXHAUSTED:
        return "attempts_exhausted";
    case CLAW_AUTOMATION_RETRY_DENIED_OUTCOME_UNKNOWN:
        return "outcome_unknown";
    case CLAW_AUTOMATION_RETRY_DENIED_DISPATCHED:
        return "dispatched";
    case CLAW_AUTOMATION_RETRY_DENIED_EFFECTS_UNCERTAIN:
        return "effects_uncertain";
    default:
        return "invalid";
    }
}
