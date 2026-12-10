/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host tests for the pure CORE-02 retry/outcome policy. The production
 * translation unit (src/claw_automation_retry.c) is compiled directly; the
 * Agent Core response is represented only by the three new accounting fields,
 * exactly as claw_automation.c copies them.
 */
#include "claw_automation_retry.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,             \
                    #condition);                                                \
            return 1;                                                           \
        }                                                                       \
    } while (0)

/* Stand-in for the accounting subset of claw_core_response_t. Production
 * copies the fields verbatim in record_core_outcome(); the predicate must not
 * depend on any ESP-IDF type. */
typedef struct {
    uint32_t tool_calls_dispatched;
    bool tool_effects_uncertain;
    bool context_persisted;
} mock_core_response_t;

static claw_automation_core_outcome_t outcome_from_mock(
    const mock_core_response_t *response, bool response_received)
{
    claw_automation_core_outcome_t core = {
        .response_received = response_received,
        .tool_calls_dispatched = response->tool_calls_dispatched,
        .tool_effects_uncertain = response->tool_effects_uncertain,
        .context_persisted = response->context_persisted,
    };

    return core;
}

typedef struct {
    const char *name;
    bool agent_task;
    bool transient;
    bool cancelled;
    uint32_t attempts_done;
    uint32_t max_retries;
    bool response_received;
    mock_core_response_t core;
    claw_automation_retry_decision_t expected;
} retry_case_t;

static const retry_case_t RETRY_CASES[] = {
    {
        .name = "clean timeout before dispatch retries",
        .agent_task = true, .transient = true,
        .attempts_done = 0, .max_retries = 3,
        .response_received = true,
        .core = { .tool_calls_dispatched = 0 },
        .expected = CLAW_AUTOMATION_RETRY_ALLOWED,
    },
    {
        .name = "second attempt within retry count",
        .agent_task = true, .transient = true,
        .attempts_done = 1, .max_retries = 2,
        .response_received = true,
        .core = { .tool_calls_dispatched = 0 },
        .expected = CLAW_AUTOMATION_RETRY_ALLOWED,
    },
    {
        .name = "unpersisted context does not block a pre-dispatch retry",
        .agent_task = true, .transient = true,
        .attempts_done = 0, .max_retries = 1,
        .response_received = true,
        .core = { .tool_calls_dispatched = 0, .context_persisted = false },
        .expected = CLAW_AUTOMATION_RETRY_ALLOWED,
    },
    {
        .name = "one dispatched capability forbids retry",
        .agent_task = true, .transient = true,
        .attempts_done = 0, .max_retries = 3,
        .response_received = true,
        .core = { .tool_calls_dispatched = 1, .context_persisted = true },
        .expected = CLAW_AUTOMATION_RETRY_DENIED_DISPATCHED,
    },
    {
        .name = "several dispatched capabilities forbid retry",
        .agent_task = true, .transient = true,
        .attempts_done = 1, .max_retries = 5,
        .response_received = true,
        .core = { .tool_calls_dispatched = 7, .context_persisted = true },
        .expected = CLAW_AUTOMATION_RETRY_DENIED_DISPATCHED,
    },
    {
        .name = "saturated dispatch counter still forbids retry",
        .agent_task = true, .transient = true,
        .attempts_done = 0, .max_retries = 1,
        .response_received = true,
        .core = { .tool_calls_dispatched = UINT32_MAX },
        .expected = CLAW_AUTOMATION_RETRY_DENIED_DISPATCHED,
    },
    {
        .name = "uncertain effects with zero dispatch forbid retry",
        .agent_task = true, .transient = true,
        .attempts_done = 0, .max_retries = 3,
        .response_received = true,
        .core = { .tool_effects_uncertain = true },
        .expected = CLAW_AUTOMATION_RETRY_DENIED_EFFECTS_UNCERTAIN,
    },
    {
        .name = "dispatch takes precedence over uncertainty",
        .agent_task = true, .transient = true,
        .attempts_done = 0, .max_retries = 3,
        .response_received = true,
        .core = { .tool_calls_dispatched = 2, .tool_effects_uncertain = true },
        .expected = CLAW_AUTOMATION_RETRY_DENIED_DISPATCHED,
    },
    {
        .name = "missing response is unknown and fails closed",
        .agent_task = true, .transient = true,
        .attempts_done = 0, .max_retries = 3,
        .response_received = false,
        .core = { 0 },
        .expected = CLAW_AUTOMATION_RETRY_DENIED_OUTCOME_UNKNOWN,
    },
    {
        .name = "stale dispatch data without a response still fails closed",
        .agent_task = true, .transient = true,
        .attempts_done = 0, .max_retries = 3,
        .response_received = false,
        .core = { .tool_calls_dispatched = 4, .tool_effects_uncertain = true },
        .expected = CLAW_AUTOMATION_RETRY_DENIED_OUTCOME_UNKNOWN,
    },
    {
        .name = "cancellation forbids retry",
        .agent_task = true, .transient = true, .cancelled = true,
        .attempts_done = 0, .max_retries = 3,
        .response_received = true,
        .core = { 0 },
        .expected = CLAW_AUTOMATION_RETRY_DENIED_CANCELLED,
    },
    {
        .name = "cancellation wins over dispatch",
        .agent_task = true, .transient = true, .cancelled = true,
        .attempts_done = 0, .max_retries = 3,
        .response_received = true,
        .core = { .tool_calls_dispatched = 1 },
        .expected = CLAW_AUTOMATION_RETRY_DENIED_CANCELLED,
    },
    {
        .name = "non-transient failure forbids retry",
        .agent_task = true, .transient = false,
        .attempts_done = 0, .max_retries = 3,
        .response_received = true,
        .core = { 0 },
        .expected = CLAW_AUTOMATION_RETRY_DENIED_NOT_TRANSIENT,
    },
    {
        .name = "retry budget exhausted",
        .agent_task = true, .transient = true,
        .attempts_done = 2, .max_retries = 2,
        .response_received = true,
        .core = { 0 },
        .expected = CLAW_AUTOMATION_RETRY_DENIED_ATTEMPTS_EXHAUSTED,
    },
    {
        .name = "zero retries configured",
        .agent_task = true, .transient = true,
        .attempts_done = 0, .max_retries = 0,
        .response_received = true,
        .core = { 0 },
        .expected = CLAW_AUTOMATION_RETRY_DENIED_ATTEMPTS_EXHAUSTED,
    },
    {
        .name = "non-agent task keeps legacy no-retry behavior",
        .agent_task = false, .transient = true,
        .attempts_done = 0, .max_retries = 3,
        .response_received = true,
        .core = { .tool_calls_dispatched = 1, .tool_effects_uncertain = true },
        .expected = CLAW_AUTOMATION_RETRY_DENIED_NOT_AGENT,
    },
};

typedef struct {
    const char *name;
    bool response_received;
    mock_core_response_t core;
    claw_automation_attempt_outcome_t expected;
    bool may_succeed;
} outcome_case_t;

static const outcome_case_t OUTCOME_CASES[] = {
    {
        .name = "no response is unknown and not successful",
        .response_received = false,
        .core = { 0 },
        .expected = CLAW_AUTOMATION_ATTEMPT_UNKNOWN,
        .may_succeed = false,
    },
    {
        .name = "pre-dispatch with unpersisted history is a clean success",
        .response_received = true,
        .core = { .context_persisted = false },
        .expected = CLAW_AUTOMATION_ATTEMPT_PRE_DISPATCH,
        .may_succeed = true,
    },
    {
        .name = "pre-dispatch with persisted history",
        .response_received = true,
        .core = { .context_persisted = true },
        .expected = CLAW_AUTOMATION_ATTEMPT_PRE_DISPATCH,
        .may_succeed = true,
    },
    {
        .name = "dispatched effects with persisted context are confirmed",
        .response_received = true,
        .core = { .tool_calls_dispatched = 2, .context_persisted = true },
        .expected = CLAW_AUTOMATION_ATTEMPT_EFFECTS_CONFIRMED,
        .may_succeed = true,
    },
    {
        .name = "dispatched effects without persisted context are unsaved",
        .response_received = true,
        .core = { .tool_calls_dispatched = 2, .context_persisted = false },
        .expected = CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNSAVED,
        .may_succeed = false,
    },
    {
        .name = "core uncertainty with zero dispatch",
        .response_received = true,
        .core = { .tool_effects_uncertain = true, .context_persisted = true },
        .expected = CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNCERTAIN,
        .may_succeed = false,
    },
    {
        .name = "core uncertainty with dispatched effects",
        .response_received = true,
        .core = { .tool_calls_dispatched = 3, .tool_effects_uncertain = true,
                  .context_persisted = true },
        .expected = CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNCERTAIN,
        .may_succeed = false,
    },
};

typedef struct {
    claw_automation_retry_decision_t decision;
    const char *expected;
} retry_name_case_t;

static const retry_name_case_t RETRY_NAME_CASES[] = {
    { CLAW_AUTOMATION_RETRY_ALLOWED, "allowed" },
    { CLAW_AUTOMATION_RETRY_DENIED_NOT_AGENT, "not_agent" },
    { CLAW_AUTOMATION_RETRY_DENIED_CANCELLED, "cancelled" },
    { CLAW_AUTOMATION_RETRY_DENIED_NOT_TRANSIENT, "not_transient" },
    { CLAW_AUTOMATION_RETRY_DENIED_ATTEMPTS_EXHAUSTED, "attempts_exhausted" },
    { CLAW_AUTOMATION_RETRY_DENIED_OUTCOME_UNKNOWN, "outcome_unknown" },
    { CLAW_AUTOMATION_RETRY_DENIED_DISPATCHED, "dispatched" },
    { CLAW_AUTOMATION_RETRY_DENIED_EFFECTS_UNCERTAIN, "effects_uncertain" },
};

typedef struct {
    claw_automation_attempt_outcome_t outcome;
    const char *expected;
} outcome_name_case_t;

static const outcome_name_case_t OUTCOME_NAME_CASES[] = {
    { CLAW_AUTOMATION_ATTEMPT_UNKNOWN, "unknown" },
    { CLAW_AUTOMATION_ATTEMPT_PRE_DISPATCH, "pre_dispatch" },
    { CLAW_AUTOMATION_ATTEMPT_EFFECTS_CONFIRMED, "effects_confirmed" },
    { CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNSAVED, "effects_unsaved" },
    { CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNCERTAIN, "effects_uncertain" },
};

static int test_retry_decisions(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(RETRY_CASES); i++) {
        const retry_case_t *tc = &RETRY_CASES[i];
        claw_automation_retry_state_t state = {
            .agent_task = tc->agent_task,
            .transient = tc->transient,
            .cancelled = tc->cancelled,
            .attempts_done = tc->attempts_done,
            .max_retries = tc->max_retries,
            .core = outcome_from_mock(&tc->core, tc->response_received),
        };
        claw_automation_retry_decision_t got = claw_automation_retry_decide(&state);

        if (got != tc->expected) {
            fprintf(stderr, "retry case '%s': expected %s, got %s\n",
                    tc->name, claw_automation_retry_decision_name(tc->expected),
                    claw_automation_retry_decision_name(got));
            return 1;
        }
        CHECK(strcmp(claw_automation_retry_decision_name(got), "invalid") != 0);
        CHECK(claw_automation_retry_is_allowed(&state) ==
              (got == CLAW_AUTOMATION_RETRY_ALLOWED));
    }
    /* A NULL state is a caller/accounting error and must fail closed. */
    CHECK(claw_automation_retry_decide(NULL) ==
          CLAW_AUTOMATION_RETRY_DENIED_OUTCOME_UNKNOWN);
    CHECK(!claw_automation_retry_is_allowed(NULL));
    return 0;
}

static int test_outcome_classification(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(OUTCOME_CASES); i++) {
        const outcome_case_t *tc = &OUTCOME_CASES[i];
        claw_automation_core_outcome_t core =
            outcome_from_mock(&tc->core, tc->response_received);

        CHECK(claw_automation_attempt_outcome_classify(&core) == tc->expected);
        CHECK(claw_automation_attempt_outcome_may_succeed(tc->expected) ==
              tc->may_succeed);
    }
    CHECK(claw_automation_attempt_outcome_classify(NULL) ==
          CLAW_AUTOMATION_ATTEMPT_UNKNOWN);
    CHECK(!claw_automation_attempt_outcome_may_succeed(
              CLAW_AUTOMATION_ATTEMPT_UNKNOWN));
    CHECK(!claw_automation_attempt_outcome_may_succeed(
              CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNSAVED));
    CHECK(!claw_automation_attempt_outcome_may_succeed(
              CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNCERTAIN));
    return 0;
}

static int test_names(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(RETRY_NAME_CASES); i++) {
        CHECK(strcmp(claw_automation_retry_decision_name(
                         RETRY_NAME_CASES[i].decision),
                     RETRY_NAME_CASES[i].expected) == 0);
    }
    for (size_t i = 0; i < ARRAY_SIZE(OUTCOME_NAME_CASES); i++) {
        CHECK(strcmp(claw_automation_attempt_outcome_name(
                         OUTCOME_NAME_CASES[i].outcome),
                     OUTCOME_NAME_CASES[i].expected) == 0);
    }
    return 0;
}

int main(void)
{
    CHECK(test_retry_decisions() == 0);
    CHECK(test_outcome_classification() == 0);
    CHECK(test_names() == 0);
    printf("automation retry policy: %zu retry cases, %zu outcome cases, "
           "%zu names passed\n",
           ARRAY_SIZE(RETRY_CASES), ARRAY_SIZE(OUTCOME_CASES),
           ARRAY_SIZE(RETRY_NAME_CASES) + ARRAY_SIZE(OUTCOME_NAME_CASES));
    return 0;
}
