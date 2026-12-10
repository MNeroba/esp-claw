/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Deterministic host tests for the AUTO-05 delivery journal policy. The
 * production translation unit (src/claw_automation_delivery.c) is compiled
 * as-is; no ESP-IDF, FreeRTOS or cJSON headers are required.
 */
#include "claw_automation_delivery.h"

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

typedef struct {
    const char *name;
    bool notify;
    claw_automation_delivery_source_t source;
    bool transport_available;
    claw_automation_delivery_plan_t expected;
} plan_case_t;

static const plan_case_t PLAN_CASES[] = {
    {
        .name = "policy does not request a notification",
        .notify = false, .source = CLAW_AUTOMATION_DELIVERY_SOURCE_EXTERNAL,
        .transport_available = true,
        .expected = CLAW_AUTOMATION_DELIVERY_PLAN_SKIP,
    },
    {
        .name = "channel none needs no delivery",
        .notify = true, .source = CLAW_AUTOMATION_DELIVERY_SOURCE_NONE,
        .transport_available = true,
        .expected = CLAW_AUTOMATION_DELIVERY_PLAN_SKIP,
    },
    {
        .name = "web delivery is stored locally",
        .notify = true, .source = CLAW_AUTOMATION_DELIVERY_SOURCE_WEB,
        .transport_available = false,
        .expected = CLAW_AUTOMATION_DELIVERY_PLAN_STORE,
    },
    {
        .name = "external transport is available",
        .notify = true, .source = CLAW_AUTOMATION_DELIVERY_SOURCE_EXTERNAL,
        .transport_available = true,
        .expected = CLAW_AUTOMATION_DELIVERY_PLAN_SEND,
    },
    {
        .name = "external transport is not configured",
        .notify = true, .source = CLAW_AUTOMATION_DELIVERY_SOURCE_EXTERNAL,
        .transport_available = false,
        .expected = CLAW_AUTOMATION_DELIVERY_PLAN_NOT_SENT,
    },
};

typedef struct {
    claw_automation_delivery_plan_t plan;
    claw_automation_delivery_state_t expected;
} initial_state_case_t;

static const initial_state_case_t INITIAL_STATE_CASES[] = {
    { CLAW_AUTOMATION_DELIVERY_PLAN_SKIP, CLAW_AUTOMATION_DELIVERY_STATE_SKIPPED },
    { CLAW_AUTOMATION_DELIVERY_PLAN_STORE, CLAW_AUTOMATION_DELIVERY_STATE_STORED },
    { CLAW_AUTOMATION_DELIVERY_PLAN_SEND, CLAW_AUTOMATION_DELIVERY_STATE_PENDING },
    { CLAW_AUTOMATION_DELIVERY_PLAN_NOT_SENT, CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT },
};

typedef struct {
    const char *name;
    claw_automation_delivery_plan_t plan;
    claw_automation_delivery_transport_t transport;
    claw_automation_delivery_state_t expected;
} settle_case_t;

static const settle_case_t SETTLE_CASES[] = {
    {
        .name = "transport accepted",
        .plan = CLAW_AUTOMATION_DELIVERY_PLAN_SEND,
        .transport = CLAW_AUTOMATION_DELIVERY_TRANSPORT_ACCEPTED,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED,
    },
    {
        .name = "transport explicitly rejected",
        .plan = CLAW_AUTOMATION_DELIVERY_PLAN_SEND,
        .transport = CLAW_AUTOMATION_DELIVERY_TRANSPORT_REJECTED,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_FAILED,
    },
    {
        .name = "transport outcome is ambiguous",
        .plan = CLAW_AUTOMATION_DELIVERY_PLAN_SEND,
        .transport = CLAW_AUTOMATION_DELIVERY_TRANSPORT_AMBIGUOUS,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN,
    },
    {
        .name = "send was not attempted",
        .plan = CLAW_AUTOMATION_DELIVERY_PLAN_SEND,
        .transport = CLAW_AUTOMATION_DELIVERY_TRANSPORT_UNATTEMPTED,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT,
    },
    {
        .name = "web record stored",
        .plan = CLAW_AUTOMATION_DELIVERY_PLAN_STORE,
        .transport = CLAW_AUTOMATION_DELIVERY_TRANSPORT_UNATTEMPTED,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_STORED,
    },
    {
        .name = "policy skipped",
        .plan = CLAW_AUTOMATION_DELIVERY_PLAN_SKIP,
        .transport = CLAW_AUTOMATION_DELIVERY_TRANSPORT_UNATTEMPTED,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_SKIPPED,
    },
    {
        .name = "transport unavailable",
        .plan = CLAW_AUTOMATION_DELIVERY_PLAN_NOT_SENT,
        .transport = CLAW_AUTOMATION_DELIVERY_TRANSPORT_UNATTEMPTED,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT,
    },
};

typedef struct {
    const char *name;
    claw_automation_delivery_plan_t plan;
    bool provenance_write_ok;
    bool expected;
} attempt_case_t;

static const attempt_case_t ATTEMPT_CASES[] = {
    { "send with durable provenance", CLAW_AUTOMATION_DELIVERY_PLAN_SEND, true, true },
    { "send without durable provenance", CLAW_AUTOMATION_DELIVERY_PLAN_SEND, false, false },
    { "store never calls the transport", CLAW_AUTOMATION_DELIVERY_PLAN_STORE, true, false },
    { "skip never calls the transport", CLAW_AUTOMATION_DELIVERY_PLAN_SKIP, true, false },
    { "not-sent never calls the transport", CLAW_AUTOMATION_DELIVERY_PLAN_NOT_SENT, true, false },
};

typedef struct {
    const char *name;
    const char *persisted;
    claw_automation_delivery_provenance_t provenance;
    claw_automation_delivery_state_t expected;
    bool changed;
    bool retry_safe;
} reconcile_case_t;

static const reconcile_case_t RECONCILE_CASES[] = {
    {
        .name = "prepared pending proves no send started",
        .persisted = "pending",
        .provenance = CLAW_AUTOMATION_DELIVERY_PROVENANCE_PREPARED,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT,
        .changed = true, .retry_safe = true,
    },
    {
        .name = "legacy pending may follow an accepted send",
        .persisted = "pending",
        .provenance = CLAW_AUTOMATION_DELIVERY_PROVENANCE_LEGACY,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN,
        .changed = true, .retry_safe = false,
    },
    {
        .name = "pending marked attempted is ambiguous",
        .persisted = "pending",
        .provenance = CLAW_AUTOMATION_DELIVERY_PROVENANCE_ATTEMPTED,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN,
        .changed = true, .retry_safe = false,
    },
    {
        .name = "sending is always unknown",
        .persisted = "sending",
        .provenance = CLAW_AUTOMATION_DELIVERY_PROVENANCE_ATTEMPTED,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN,
        .changed = true, .retry_safe = false,
    },
    {
        .name = "sending without provenance fails closed",
        .persisted = "sending",
        .provenance = CLAW_AUTOMATION_DELIVERY_PROVENANCE_LEGACY,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN,
        .changed = true, .retry_safe = false,
    },
    {
        .name = "delivered is already terminal",
        .persisted = "delivered",
        .provenance = CLAW_AUTOMATION_DELIVERY_PROVENANCE_ATTEMPTED,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED,
        .changed = false, .retry_safe = false,
    },
    {
        .name = "rejected is already terminal",
        .persisted = "failed",
        .provenance = CLAW_AUTOMATION_DELIVERY_PROVENANCE_ATTEMPTED,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_FAILED,
        .changed = false, .retry_safe = false,
    },
    {
        .name = "unknown is already terminal",
        .persisted = "unknown",
        .provenance = CLAW_AUTOMATION_DELIVERY_PROVENANCE_LEGACY,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN,
        .changed = false, .retry_safe = false,
    },
    {
        .name = "not_sent is already terminal",
        .persisted = "not_sent",
        .provenance = CLAW_AUTOMATION_DELIVERY_PROVENANCE_PREPARED,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT,
        .changed = false, .retry_safe = false,
    },
    {
        .name = "stored is already terminal",
        .persisted = "stored",
        .provenance = CLAW_AUTOMATION_DELIVERY_PROVENANCE_LEGACY,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_STORED,
        .changed = false, .retry_safe = false,
    },
    {
        .name = "skipped is already terminal",
        .persisted = "skipped",
        .provenance = CLAW_AUTOMATION_DELIVERY_PROVENANCE_LEGACY,
        .expected = CLAW_AUTOMATION_DELIVERY_STATE_SKIPPED,
        .changed = false, .retry_safe = false,
    },
};

typedef struct {
    const char *name;
    claw_automation_delivery_state_t state;
    bool notify;
    bool expected;
} baseline_case_t;

static const baseline_case_t BASELINE_CASES[] = {
    { "delivered confirms the new baseline",
      CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED, true, true },
    { "stored web delivery confirms the new baseline",
      CLAW_AUTOMATION_DELIVERY_STATE_STORED, true, true },
    { "an intentionally skipped notification does not block the baseline",
      CLAW_AUTOMATION_DELIVERY_STATE_SKIPPED, true, true },
    { "rejected delivery keeps the previous baseline",
      CLAW_AUTOMATION_DELIVERY_STATE_FAILED, true, false },
    { "ambiguous delivery keeps the previous baseline",
      CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN, true, false },
    { "not-sent delivery keeps the previous baseline",
      CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT, true, false },
    { "pending is not yet confirmed",
      CLAW_AUTOMATION_DELIVERY_STATE_PENDING, true, false },
    { "sending is not yet confirmed",
      CLAW_AUTOMATION_DELIVERY_STATE_SENDING, true, false },
    { "no notification requested does not block the baseline",
      CLAW_AUTOMATION_DELIVERY_STATE_FAILED, false, true },
};

typedef struct {
    claw_automation_delivery_state_t state;
    const char *name;
    bool confirmed;
    bool missed;
} state_name_case_t;

static const state_name_case_t STATE_NAME_CASES[] = {
    { CLAW_AUTOMATION_DELIVERY_STATE_NONE, "none", false, false },
    { CLAW_AUTOMATION_DELIVERY_STATE_PENDING, "pending", false, false },
    { CLAW_AUTOMATION_DELIVERY_STATE_SENDING, "sending", false, false },
    { CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED, "delivered", true, false },
    { CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT, "not_sent", false, true },
    { CLAW_AUTOMATION_DELIVERY_STATE_FAILED, "failed", false, true },
    { CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN, "unknown", false, true },
    { CLAW_AUTOMATION_DELIVERY_STATE_SKIPPED, "skipped", false, false },
    { CLAW_AUTOMATION_DELIVERY_STATE_STORED, "stored", true, false },
};

static int test_plans(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(PLAN_CASES); i++) {
        const plan_case_t *tc = &PLAN_CASES[i];
        claw_automation_delivery_plan_t got = claw_automation_delivery_plan(
            tc->notify, tc->source, tc->transport_available);

        if (got != tc->expected) {
            fprintf(stderr, "plan case '%s': expected %d, got %d\n",
                    tc->name, (int)tc->expected, (int)got);
            return 1;
        }
    }
    for (size_t i = 0; i < ARRAY_SIZE(INITIAL_STATE_CASES); i++) {
        CHECK(claw_automation_delivery_initial_state(INITIAL_STATE_CASES[i].plan) ==
              INITIAL_STATE_CASES[i].expected);
    }
    for (size_t i = 0; i < ARRAY_SIZE(ATTEMPT_CASES); i++) {
        const attempt_case_t *tc = &ATTEMPT_CASES[i];

        CHECK(claw_automation_delivery_attempt_allowed(
                  tc->plan, tc->provenance_write_ok) == tc->expected);
    }
    return 0;
}

static int test_settlement(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(SETTLE_CASES); i++) {
        const settle_case_t *tc = &SETTLE_CASES[i];
        claw_automation_delivery_state_t got =
            claw_automation_delivery_settle(tc->plan, tc->transport);

        if (got != tc->expected) {
            fprintf(stderr, "settle case '%s': expected %s, got %s\n",
                    tc->name,
                    claw_automation_delivery_state_name(tc->expected),
                    claw_automation_delivery_state_name(got));
            return 1;
        }
    }
    return 0;
}

/*
 * Sequence A: the transport explicitly rejects the notification. The
 * execution remains successful, delivery is terminal `failed`, and the
 * baseline is retained so the next run can surface the change again.
 */
static int test_explicit_rejection(void)
{
    claw_automation_delivery_plan_t plan = claw_automation_delivery_plan(
        true, CLAW_AUTOMATION_DELIVERY_SOURCE_EXTERNAL, true);

    CHECK(plan == CLAW_AUTOMATION_DELIVERY_PLAN_SEND);
    CHECK(claw_automation_delivery_initial_state(plan) ==
          CLAW_AUTOMATION_DELIVERY_STATE_PENDING);
    CHECK(claw_automation_delivery_attempt_allowed(plan, true));

    claw_automation_delivery_state_t terminal =
        claw_automation_delivery_settle(
            plan, CLAW_AUTOMATION_DELIVERY_TRANSPORT_REJECTED);

    CHECK(terminal == CLAW_AUTOMATION_DELIVERY_STATE_FAILED);
    CHECK(!claw_automation_delivery_state_confirmed(terminal));
    CHECK(claw_automation_delivery_state_missed(terminal));
    CHECK(!claw_automation_delivery_baseline_allowed(terminal, true));
    /* A terminal rejection is never rewritten or retried on boot. */
    claw_automation_delivery_reconcile_t reconciled =
        claw_automation_delivery_reconcile("failed",
                                           CLAW_AUTOMATION_DELIVERY_PROVENANCE_ATTEMPTED);

    CHECK(!reconciled.changed);
    CHECK(!reconciled.retry_safe);
    return 0;
}

/*
 * Sequence B: an ambiguous send failure. It must be persisted as `unknown`,
 * never as `failed`, and no retry is permitted.
 */
static int test_ambiguous_failure(void)
{
    claw_automation_delivery_plan_t plan = claw_automation_delivery_plan(
        true, CLAW_AUTOMATION_DELIVERY_SOURCE_EXTERNAL, true);
    claw_automation_delivery_state_t terminal =
        claw_automation_delivery_settle(
            plan, CLAW_AUTOMATION_DELIVERY_TRANSPORT_AMBIGUOUS);

    CHECK(terminal == CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN);
    CHECK(claw_automation_delivery_state_missed(terminal));
    CHECK(!claw_automation_delivery_state_confirmed(terminal));
    CHECK(!claw_automation_delivery_baseline_allowed(terminal, true));

    /* If the crash happened while sending, boot must not mark it retry-safe. */
    claw_automation_delivery_reconcile_t reconciled =
        claw_automation_delivery_reconcile("sending",
                                           CLAW_AUTOMATION_DELIVERY_PROVENANCE_ATTEMPTED);

    CHECK(reconciled.changed);
    CHECK(reconciled.outcome == CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN);
    CHECK(!reconciled.retry_safe);

    /* A legacy callback can only prove ESP_OK; any error is ambiguous. */
    CHECK(claw_automation_delivery_settle(
              plan, CLAW_AUTOMATION_DELIVERY_TRANSPORT_AMBIGUOUS) ==
          CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN);
    return 0;
}

/*
 * Sequence C: the send was accepted but the terminal journal write failed, so
 * the durable record stays `sending`. The execution is still a success and the
 * confirmed delivery may advance the baseline, but a restart must not resend.
 */
static int test_success_then_persistence_failure(void)
{
    claw_automation_delivery_plan_t plan = claw_automation_delivery_plan(
        true, CLAW_AUTOMATION_DELIVERY_SOURCE_EXTERNAL, true);
    claw_automation_delivery_state_t in_memory =
        claw_automation_delivery_settle(
            plan, CLAW_AUTOMATION_DELIVERY_TRANSPORT_ACCEPTED);

    CHECK(in_memory == CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED);
    CHECK(claw_automation_delivery_state_confirmed(in_memory));
    /* Confirmed delivery is enough to advance the comparison baseline even
     * though the history file still says `sending`. */
    CHECK(claw_automation_delivery_baseline_allowed(in_memory, true));

    /* Restart sees only the durable `sending` marker. */
    claw_automation_delivery_reconcile_t reconciled =
        claw_automation_delivery_reconcile("sending",
                                           CLAW_AUTOMATION_DELIVERY_PROVENANCE_ATTEMPTED);

    CHECK(reconciled.changed);
    CHECK(reconciled.outcome == CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN);
    CHECK(!reconciled.retry_safe);
    CHECK(claw_automation_delivery_state_missed(reconciled.outcome));
    return 0;
}

/*
 * Sequence D: the result record is durable but the send never started. This is
 * the only case where provenance proves a pre-send failure. Boot still does
 * not send automatically; it records `not_sent` and marks a future explicit
 * retry as safe.
 */
static int test_pre_send_pending_recovery(void)
{
    claw_automation_delivery_plan_t plan = claw_automation_delivery_plan(
        true, CLAW_AUTOMATION_DELIVERY_SOURCE_EXTERNAL, true);
    claw_automation_delivery_state_t initial =
        claw_automation_delivery_initial_state(plan);

    CHECK(initial == CLAW_AUTOMATION_DELIVERY_STATE_PENDING);

    /* The provenance write failed, so the manager must not call the transport. */
    CHECK(!claw_automation_delivery_attempt_allowed(plan, false));
    CHECK(claw_automation_delivery_settle(
              plan, CLAW_AUTOMATION_DELIVERY_TRANSPORT_UNATTEMPTED) ==
          CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT);

    claw_automation_delivery_reconcile_t prepared =
        claw_automation_delivery_reconcile("pending",
                                           CLAW_AUTOMATION_DELIVERY_PROVENANCE_PREPARED);

    CHECK(prepared.changed);
    CHECK(prepared.outcome == CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT);
    CHECK(prepared.retry_safe);
    CHECK(claw_automation_delivery_state_missed(prepared.outcome));
    CHECK(!claw_automation_delivery_baseline_allowed(prepared.outcome, true));

    /* A pre-AUTO-05 pending record may have been sent just before the crash. */
    claw_automation_delivery_reconcile_t legacy =
        claw_automation_delivery_reconcile("pending",
                                           CLAW_AUTOMATION_DELIVERY_PROVENANCE_LEGACY);

    CHECK(legacy.changed);
    CHECK(legacy.outcome == CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN);
    CHECK(!legacy.retry_safe);
    return 0;
}

static int test_restart_reconciliation(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(RECONCILE_CASES); i++) {
        const reconcile_case_t *tc = &RECONCILE_CASES[i];
        claw_automation_delivery_reconcile_t got =
            claw_automation_delivery_reconcile(tc->persisted, tc->provenance);

        if (got.outcome != tc->expected || got.changed != tc->changed ||
                got.retry_safe != tc->retry_safe) {
            fprintf(stderr,
                    "reconcile case '%s': expected %s changed=%d retry_safe=%d, "
                    "got %s changed=%d retry_safe=%d\n",
                    tc->name,
                    claw_automation_delivery_state_name(tc->expected),
                    tc->changed, tc->retry_safe,
                    claw_automation_delivery_state_name(got.outcome),
                    got.changed, got.retry_safe);
            return 1;
        }
    }
    /* Missing/unparseable journal entries are left alone. */
    claw_automation_delivery_reconcile_t missing =
        claw_automation_delivery_reconcile(NULL,
                                           CLAW_AUTOMATION_DELIVERY_PROVENANCE_LEGACY);

    CHECK(!missing.changed);
    CHECK(missing.outcome == CLAW_AUTOMATION_DELIVERY_STATE_NONE);
    CHECK(!claw_automation_delivery_reconcile(
              "not-a-state",
              CLAW_AUTOMATION_DELIVERY_PROVENANCE_PREPARED).changed);
    return 0;
}

static int test_baseline_policy(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(BASELINE_CASES); i++) {
        const baseline_case_t *tc = &BASELINE_CASES[i];

        if (claw_automation_delivery_baseline_allowed(tc->state, tc->notify) !=
                tc->expected) {
            fprintf(stderr, "baseline case '%s' failed\n", tc->name);
            return 1;
        }
    }
    /* Failed executions never reach the baseline update even when delivery
     * was confirmed; callers gate on execution success separately. */
    CHECK(claw_automation_delivery_baseline_allowed(
              CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED, true));
    return 0;
}

static int test_names(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(STATE_NAME_CASES); i++) {
        const state_name_case_t *tc = &STATE_NAME_CASES[i];
        claw_automation_delivery_state_t parsed = CLAW_AUTOMATION_DELIVERY_STATE_NONE;

        CHECK(strcmp(claw_automation_delivery_state_name(tc->state), tc->name) == 0);
        CHECK(claw_automation_delivery_state_parse(tc->name, &parsed));
        CHECK(parsed == tc->state);
        CHECK(claw_automation_delivery_state_confirmed(tc->state) == tc->confirmed);
        CHECK(claw_automation_delivery_state_missed(tc->state) == tc->missed);
    }
    /* Legacy persisted state maps to the new explicit not-sent state. */
    claw_automation_delivery_state_t legacy = CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN;

    CHECK(claw_automation_delivery_state_parse("unavailable", &legacy));
    CHECK(legacy == CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT);
    CHECK(!claw_automation_delivery_state_parse(NULL, &legacy));
    CHECK(!claw_automation_delivery_state_parse("", &legacy));
    CHECK(!claw_automation_delivery_state_parse("pending", NULL));
    CHECK(strcmp(claw_automation_delivery_state_name(
                     (claw_automation_delivery_state_t)999), "invalid") == 0);
    return 0;
}

int main(void)
{
    CHECK(test_plans() == 0);
    CHECK(test_settlement() == 0);
    CHECK(test_explicit_rejection() == 0);
    CHECK(test_ambiguous_failure() == 0);
    CHECK(test_success_then_persistence_failure() == 0);
    CHECK(test_pre_send_pending_recovery() == 0);
    CHECK(test_restart_reconciliation() == 0);
    CHECK(test_baseline_policy() == 0);
    CHECK(test_names() == 0);
    printf("automation delivery policy: %zu plan, %zu settle, %zu attempt, "
           "%zu reconcile, %zu baseline, %zu state cases passed\n",
           ARRAY_SIZE(PLAN_CASES) + ARRAY_SIZE(INITIAL_STATE_CASES),
           ARRAY_SIZE(SETTLE_CASES), ARRAY_SIZE(ATTEMPT_CASES),
           ARRAY_SIZE(RECONCILE_CASES), ARRAY_SIZE(BASELINE_CASES),
           ARRAY_SIZE(STATE_NAME_CASES));
    return 0;
}
