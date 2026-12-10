/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Pure retry and outcome policy for Agent automation attempts.
 *
 * The functions here are deliberately independent from ESP-IDF, FreeRTOS and
 * the Agent Core headers so the exact production policy can be compiled and
 * exercised by host tests. Callers adapt `claw_core_response_t` into
 * `claw_automation_core_outcome_t`; the predicate itself never guesses.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Side-effect accounting copied from one Agent Core response.
 *
 * `response_received` is false when the automation did not obtain a confirmed
 * response (submit, receive or drain failure). Such an attempt is unknown:
 * automatic retry is forbidden because a capability may have been dispatched
 * without any accounting reaching the automation.
 */
typedef struct {
    /** A confirmed `claw_core_response_t` was received for this attempt. */
    bool response_received;
    /** Capability dispatch attempts (not model-requested tool calls). */
    uint32_t tool_calls_dispatched;
    /** Core could not fully build or persist at least one tool result. */
    bool tool_effects_uncertain;
    /** All user messages, completed tool rounds and final text were saved. */
    bool context_persisted;
} claw_automation_core_outcome_t;

/** Terminal classification of one Agent attempt for persistence/notification. */
typedef enum {
    /** No confirmed response, so the side-effect status is unknown. */
    CLAW_AUTOMATION_ATTEMPT_UNKNOWN = 0,
    /** Confirmed response and no capability dispatch attempt. */
    CLAW_AUTOMATION_ATTEMPT_PRE_DISPATCH,
    /** Capabilities were dispatched and their context was fully persisted. */
    CLAW_AUTOMATION_ATTEMPT_EFFECTS_CONFIRMED,
    /** Capabilities were dispatched but the context was not fully persisted. */
    CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNSAVED,
    /** Core reported that a dispatched effect could not be accounted for. */
    CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNCERTAIN,
} claw_automation_attempt_outcome_t;

/** Why a retry was allowed or denied; stable for logs and host tests. */
typedef enum {
    CLAW_AUTOMATION_RETRY_ALLOWED = 0,
    /** Only Agent task automations use the transient retry path. */
    CLAW_AUTOMATION_RETRY_DENIED_NOT_AGENT,
    CLAW_AUTOMATION_RETRY_DENIED_CANCELLED,
    CLAW_AUTOMATION_RETRY_DENIED_NOT_TRANSIENT,
    /** The configured `retries` budget was already consumed. */
    CLAW_AUTOMATION_RETRY_DENIED_ATTEMPTS_EXHAUSTED,
    /** No confirmed response: the attempt cannot be proven pre-dispatch. */
    CLAW_AUTOMATION_RETRY_DENIED_OUTCOME_UNKNOWN,
    /** At least one capability dispatch attempt may have had a side effect. */
    CLAW_AUTOMATION_RETRY_DENIED_DISPATCHED,
    /** Core explicitly marked dispatched effects as uncertain. */
    CLAW_AUTOMATION_RETRY_DENIED_EFFECTS_UNCERTAIN,
} claw_automation_retry_decision_t;

/** Inputs to the automatic retry predicate. */
typedef struct {
    bool agent_task;
    /** Existing transient classification (timeout/transport wording). */
    bool transient;
    bool cancelled;
    /** Retries already consumed; 0 before the first retry. */
    uint32_t attempts_done;
    /** Configured `claw_automation_def_t.retries`. */
    uint32_t max_retries;
    claw_automation_core_outcome_t core;
} claw_automation_retry_state_t;

/**
 * Classify one Agent attempt from its core accounting.
 *
 * `context_persisted` is only relevant once something was dispatched: a
 * pre-dispatch failure with unpersisted history cannot replay an effect.
 */
claw_automation_attempt_outcome_t claw_automation_attempt_outcome_classify(
    const claw_automation_core_outcome_t *core);

/** True only for outcomes that may be stored/delivered as a clean success. */
bool claw_automation_attempt_outcome_may_succeed(
    claw_automation_attempt_outcome_t outcome);

const char *claw_automation_attempt_outcome_name(
    claw_automation_attempt_outcome_t outcome);

/**
 * Decide whether one more automatic attempt is safe.
 *
 * Retry is allowed only when the previous attempt produced a confirmed response
 * with zero capability dispatch attempts and no uncertain tool effects. A NULL
 * state, an unknown response, any dispatch, or any uncertainty fails closed.
 * Retry count, transient classification and cancellation are evaluated here;
 * the caller keeps the existing deadline/token-budget checks and backoff.
 */
claw_automation_retry_decision_t claw_automation_retry_decide(
    const claw_automation_retry_state_t *state);

/** Convenience wrapper around #claw_automation_retry_decide. */
bool claw_automation_retry_is_allowed(const claw_automation_retry_state_t *state);

const char *claw_automation_retry_decision_name(
    claw_automation_retry_decision_t decision);

#ifdef __cplusplus
}
#endif
