/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Pure explicit delivery-retry policy/orchestration. See the header for the
 * contract. No ESP-IDF, FreeRTOS, cJSON or transport implementation is used.
 */
#include "claw_automation_delivery_retry.h"

#include <stddef.h>
#include <string.h>

static const char *const OUTCOME_NAMES[] = {
    [CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_ACCEPTED] = "accepted",
    [CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED] = "refused",
    [CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_EXPIRED] = "expired",
    [CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_UNKNOWN] = "unknown",
};

static const char *const REASON_NAMES[] = {
    [CLAW_AUTOMATION_DELIVERY_RETRY_REASON_ALLOWED] = "allowed",
    [CLAW_AUTOMATION_DELIVERY_RETRY_REASON_NOT_RETRYABLE] = "not_retryable",
    [CLAW_AUTOMATION_DELIVERY_RETRY_REASON_PROVENANCE_UNSAFE] = "provenance_unsafe",
    [CLAW_AUTOMATION_DELIVERY_RETRY_REASON_ATTEMPT_LIMIT] = "attempt_limit",
    [CLAW_AUTOMATION_DELIVERY_RETRY_REASON_SUPERSEDED] = "superseded",
    [CLAW_AUTOMATION_DELIVERY_RETRY_REASON_MISSING_EXECUTION] = "missing_execution",
    [CLAW_AUTOMATION_DELIVERY_RETRY_REASON_MISSING_METADATA] = "missing_metadata",
    [CLAW_AUTOMATION_DELIVERY_RETRY_REASON_TRANSPORT_UNAVAILABLE] = "transport_unavailable",
    [CLAW_AUTOMATION_DELIVERY_RETRY_REASON_JOURNAL_WRITE_FAILED] = "journal_write_failed",
    [CLAW_AUTOMATION_DELIVERY_RETRY_REASON_JOURNAL_SETTLE_FAILED] = "journal_settle_failed",
    [CLAW_AUTOMATION_DELIVERY_RETRY_REASON_TRANSPORT_REJECTED] = "transport_rejected",
    [CLAW_AUTOMATION_DELIVERY_RETRY_REASON_TRANSPORT_AMBIGUOUS] = "transport_ambiguous",
    [CLAW_AUTOMATION_DELIVERY_RETRY_REASON_TRANSPORT_UNATTEMPTED] = "transport_unattempted",
    [CLAW_AUTOMATION_DELIVERY_RETRY_REASON_UNAUTHORIZED] = "unauthorized",
    [CLAW_AUTOMATION_DELIVERY_RETRY_REASON_CONFIRMATION_REQUIRED] = "confirmation_required",
    [CLAW_AUTOMATION_DELIVERY_RETRY_REASON_INVALID_REQUEST] = "invalid_request",
};

static const char *const DECISION_NAMES[] = {
    [CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_ALLOWED] = "allowed",
    [CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_UNAUTHORIZED] = "unauthorized",
    [CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_CONFIRMATION] = "confirmation_required",
    [CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_INVALID] = "invalid",
    [CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_NOT_TERMINAL] = "not_terminal",
    [CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_STATE] = "state_not_retryable",
    [CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_PROVENANCE] = "provenance_unsafe",
    [CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_ATTEMPTS] = "attempt_limit",
    [CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_SUPERSEDED] = "superseded",
    [CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_METADATA] = "missing_metadata",
    [CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_TRANSPORT] = "transport_unavailable",
};

static uint8_t retries_after_attempt(uint8_t done)
{
    return done < CLAW_AUTOMATION_DELIVERY_RETRY_MAX_ATTEMPTS ? done + 1 : done;
}

static uint8_t retries_remaining(uint8_t done)
{
    return done < CLAW_AUTOMATION_DELIVERY_RETRY_MAX_ATTEMPTS ?
           (uint8_t)(CLAW_AUTOMATION_DELIVERY_RETRY_MAX_ATTEMPTS - done) : 0;
}

bool claw_automation_delivery_retry_execution_terminal(const char *state)
{
    static const char *const TERMINAL[] = {
        "success", "no_changes", "failed", "timeout", "cancelled",
        "skipped", "interrupted", "delivery_failed",
    };

    if (!state || !state[0]) {
        return false;
    }
    for (size_t i = 0; i < sizeof(TERMINAL) / sizeof(TERMINAL[0]); i++) {
        if (strcmp(state, TERMINAL[i]) == 0) {
            return true;
        }
    }
    return false;
}

static void copy_execution_id(claw_automation_delivery_retry_result_t *result,
                              const claw_automation_delivery_retry_record_t *record)
{
    if (record && record->execution_id[0]) {
        size_t length = strnlen(record->execution_id, sizeof(result->execution_id) - 1);

        memcpy(result->execution_id, record->execution_id, length);
        result->execution_id[length] = '\0';
    }
}

static void deny(claw_automation_delivery_retry_result_t *result,
                 const claw_automation_delivery_retry_record_t *record,
                 claw_automation_delivery_retry_decision_t decision)
{
    result->outcome = (decision == CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_ATTEMPTS ||
                       decision == CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_SUPERSEDED) ?
                      CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_EXPIRED :
                      CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED;
    if (record) {
        copy_execution_id(result, record);
        result->retries_used = record->retries_done;
        result->retries_remaining = retries_remaining(record->retries_done);
        (void)claw_automation_delivery_state_parse(record->delivery, &result->delivery);
    }
    switch (decision) {
    case CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_UNAUTHORIZED:
        result->reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_UNAUTHORIZED;
        break;
    case CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_CONFIRMATION:
        result->reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_CONFIRMATION_REQUIRED;
        break;
    case CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_INVALID:
        result->reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_INVALID_REQUEST;
        break;
    case CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_PROVENANCE:
        result->reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_PROVENANCE_UNSAFE;
        break;
    case CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_ATTEMPTS:
        result->reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_ATTEMPT_LIMIT;
        break;
    case CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_SUPERSEDED:
        result->reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_SUPERSEDED;
        break;
    case CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_METADATA:
        result->reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_MISSING_METADATA;
        break;
    case CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_TRANSPORT:
        result->reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_TRANSPORT_UNAVAILABLE;
        break;
    case CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_NOT_TERMINAL:
    case CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_STATE:
    default:
        result->reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_NOT_RETRYABLE;
        break;
    }
}

claw_automation_delivery_retry_decision_t
claw_automation_delivery_retry_decide(
    claw_automation_delivery_caller_t caller,
    const claw_automation_delivery_retry_record_t *record,
    const char *expected_execution_id)
{
    claw_automation_delivery_state_t delivery;

    if (caller != CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN) {
        return CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_UNAUTHORIZED;
    }
    if (!record || !record->execution_id[0] || !record->automation_id[0]) {
        return CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_INVALID;
    }
    if (!record->terminal) {
        return CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_NOT_TERMINAL;
    }
    if (expected_execution_id && expected_execution_id[0] &&
            strcmp(expected_execution_id, record->execution_id) != 0) {
        return CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_SUPERSEDED;
    }
    if (!claw_automation_delivery_state_parse(record->delivery, &delivery)) {
        return CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_STATE;
    }
    switch (delivery) {
    case CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT:
        /* Only explicit pre-send provenance proves that no request started. */
        if (!record->provenance_present || record->delivery_attempted ||
                record->notified) {
            return CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_PROVENANCE;
        }
        break;
    case CLAW_AUTOMATION_DELIVERY_STATE_FAILED:
        /* A definitive rejection is proof of no acceptance, but it still
         * requires the explicit attempted marker. */
        if (!record->provenance_present || !record->delivery_attempted ||
                record->notified) {
            return CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_PROVENANCE;
        }
        break;
    case CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN:
    case CLAW_AUTOMATION_DELIVERY_STATE_SENDING:
    case CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED:
    case CLAW_AUTOMATION_DELIVERY_STATE_STORED:
    case CLAW_AUTOMATION_DELIVERY_STATE_SKIPPED:
    case CLAW_AUTOMATION_DELIVERY_STATE_PENDING:
    case CLAW_AUTOMATION_DELIVERY_STATE_NONE:
    default:
        return CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_STATE;
    }
    if (record->retries_done >= CLAW_AUTOMATION_DELIVERY_RETRY_MAX_ATTEMPTS) {
        return CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_ATTEMPTS;
    }
    if (!record->text[0] || !record->channel[0] || !record->chat_id[0]) {
        return CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_METADATA;
    }
    /* The Web record itself and "no notification" are not external channels. */
    if (strcmp(record->channel, "web") == 0 || strcmp(record->channel, "none") == 0) {
        return CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_METADATA;
    }
    if (!record->transport_available) {
        return CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_TRANSPORT;
    }
    return CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_ALLOWED;
}

claw_automation_delivery_retry_result_t claw_automation_delivery_retry_execute(
    claw_automation_delivery_caller_t caller,
    bool confirmed,
    const char *automation_id,
    const char *expected_execution_id,
    const claw_automation_delivery_retry_ops_t *ops,
    void *ctx)
{
    claw_automation_delivery_retry_result_t result = {
        .outcome = CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED,
        .reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_INVALID_REQUEST,
        .delivery = CLAW_AUTOMATION_DELIVERY_STATE_NONE,
        .retries_used = 0,
        .retries_remaining = CLAW_AUTOMATION_DELIVERY_RETRY_MAX_ATTEMPTS,
        .journal_updated = false,
    };
    claw_automation_delivery_retry_record_t record = {0};
    claw_automation_delivery_retry_decision_t decision;

    if (!automation_id || !automation_id[0] || !ops || !ops->load_latest ||
            !ops->begin_attempt || !ops->send || !ops->settle) {
        return result;
    }
    if (caller != CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN) {
        result.reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_UNAUTHORIZED;
        return result;
    }
    if (!confirmed) {
        result.reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_CONFIRMATION_REQUIRED;
        return result;
    }
    if (!ops->load_latest(ctx, &record) || !record.execution_id[0] ||
            strcmp(record.automation_id, automation_id) != 0) {
        result.reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_MISSING_EXECUTION;
        return result;
    }
    copy_execution_id(&result, &record);
    decision = claw_automation_delivery_retry_decide(caller, &record,
                                                     expected_execution_id);
    if (decision != CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_ALLOWED) {
        deny(&result, &record, decision);
        return result;
    }

    /* Durable attempt/provenance marker strictly before the transport call. */
    switch (ops->begin_attempt(ctx, &record)) {
    case CLAW_AUTOMATION_DELIVERY_RETRY_PERSIST_OK:
        break;
    case CLAW_AUTOMATION_DELIVERY_RETRY_PERSIST_SUPERSEDED:
        deny(&result, &record,
             CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_SUPERSEDED);
        return result;
    case CLAW_AUTOMATION_DELIVERY_RETRY_PERSIST_EXHAUSTED:
        deny(&result, &record,
             CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_ATTEMPTS);
        return result;
    case CLAW_AUTOMATION_DELIVERY_RETRY_PERSIST_FAILED:
    default:
        deny(&result, &record,
             CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_STATE);
        result.reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_JOURNAL_WRITE_FAILED;
        return result;
    }

    result.retries_used = retries_after_attempt(record.retries_done);
    result.retries_remaining = retries_remaining(result.retries_used);
    claw_automation_delivery_transport_t transport = ops->send(ctx, &record);
    claw_automation_delivery_state_t settled;

    switch (transport) {
    case CLAW_AUTOMATION_DELIVERY_TRANSPORT_ACCEPTED:
        settled = CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED;
        result.outcome = CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_ACCEPTED;
        result.reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_ALLOWED;
        break;
    case CLAW_AUTOMATION_DELIVERY_TRANSPORT_REJECTED:
        settled = CLAW_AUTOMATION_DELIVERY_STATE_FAILED;
        result.outcome = CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED;
        result.reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_TRANSPORT_REJECTED;
        break;
    case CLAW_AUTOMATION_DELIVERY_TRANSPORT_AMBIGUOUS:
        settled = CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN;
        result.outcome = CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_UNKNOWN;
        result.reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_TRANSPORT_AMBIGUOUS;
        break;
    case CLAW_AUTOMATION_DELIVERY_TRANSPORT_UNATTEMPTED:
    default:
        settled = CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT;
        result.outcome = CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED;
        result.reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_TRANSPORT_UNATTEMPTED;
        break;
    }
    result.delivery = settled;
    result.journal_updated = ops->settle(ctx, &record, settled);
    if (!result.journal_updated &&
            result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_ACCEPTED) {
        /* The transport accepted but the terminal journal write failed, so the
         * persisted `sending` marker fails closed as `unknown` on boot. Keep
         * the acceptance visible and flag the journal separately. */
        result.reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_JOURNAL_SETTLE_FAILED;
    }
    return result;
}

const char *claw_automation_delivery_retry_outcome_name(
    claw_automation_delivery_retry_outcome_t outcome)
{
    if ((size_t)outcome >= sizeof(OUTCOME_NAMES) / sizeof(OUTCOME_NAMES[0])) {
        return "invalid";
    }
    return OUTCOME_NAMES[outcome];
}

const char *claw_automation_delivery_retry_reason_name(
    claw_automation_delivery_retry_reason_t reason)
{
    if ((size_t)reason >= sizeof(REASON_NAMES) / sizeof(REASON_NAMES[0])) {
        return "invalid";
    }
    return REASON_NAMES[reason];
}

const char *claw_automation_delivery_retry_decision_name(
    claw_automation_delivery_retry_decision_t decision)
{
    if ((size_t)decision >= sizeof(DECISION_NAMES) / sizeof(DECISION_NAMES[0])) {
        return "invalid";
    }
    return DECISION_NAMES[decision];
}
