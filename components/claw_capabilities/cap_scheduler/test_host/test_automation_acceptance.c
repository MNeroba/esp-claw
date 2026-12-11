/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Deterministic host tests for the AUTO-01 scheduling-acceptance policy. The
 * production translation unit (src/claw_automation_acceptance.c) is compiled
 * as-is; no ESP-IDF, FreeRTOS or cJSON headers are required.
 */
#include "claw_automation_acceptance.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,             \
                    #condition);                                                \
            return 1;                                                           \
        }                                                                       \
    } while (0)

static int test_state_names(void)
{
    static const struct {
        claw_automation_accept_state_t state;
        const char *name;
    } cases[] = {
        { CLAW_AUTOMATION_ACCEPT_NONE, "none" },
        { CLAW_AUTOMATION_ACCEPT_OWNED, "owned" },
        { CLAW_AUTOMATION_ACCEPT_PUBLISHED, "published" },
        { CLAW_AUTOMATION_ACCEPT_DISPATCHED, "dispatched" },
        { CLAW_AUTOMATION_ACCEPT_REJECTED, "rejected" },
        { CLAW_AUTOMATION_ACCEPT_UNCERTAIN, "uncertain" },
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        claw_automation_accept_state_t parsed = CLAW_AUTOMATION_ACCEPT_NONE;

        CHECK(strcmp(claw_automation_accept_state_name(cases[i].state),
                     cases[i].name) == 0);
        CHECK(claw_automation_accept_state_parse(cases[i].name, &parsed));
        CHECK(parsed == cases[i].state);
    }
    CHECK(strcmp(claw_automation_accept_state_name((claw_automation_accept_state_t)99),
                 "invalid") == 0);
    CHECK(!claw_automation_accept_state_parse("", NULL));
    CHECK(!claw_automation_accept_state_parse("bogus", NULL));
    return 0;
}

static int test_prepare_and_publish_gate(void)
{
    /* A failed acceptance write means the scheduler does not own the run. */
    CHECK(claw_automation_accept_prepare(false) == CLAW_AUTOMATION_ACCEPT_NONE);
    CHECK(claw_automation_accept_prepare(true) == CLAW_AUTOMATION_ACCEPT_OWNED);
    CHECK(!claw_automation_accept_publish_allowed(CLAW_AUTOMATION_ACCEPT_NONE));
    CHECK(!claw_automation_accept_publish_allowed(CLAW_AUTOMATION_ACCEPT_REJECTED));
    CHECK(claw_automation_accept_publish_allowed(CLAW_AUTOMATION_ACCEPT_OWNED));
    return 0;
}

static int test_publish_outcomes(void)
{
    /* Scheduler rejection and timeout are terminal and never look successful. */
    CHECK(claw_automation_accept_after_publish(
              CLAW_AUTOMATION_ACCEPT_OWNED,
              CLAW_AUTOMATION_ACCEPT_ATTEMPT_OK) == CLAW_AUTOMATION_ACCEPT_PUBLISHED);
    CHECK(claw_automation_accept_after_publish(
              CLAW_AUTOMATION_ACCEPT_OWNED,
              CLAW_AUTOMATION_ACCEPT_ATTEMPT_REJECTED) == CLAW_AUTOMATION_ACCEPT_REJECTED);
    CHECK(claw_automation_accept_after_publish(
              CLAW_AUTOMATION_ACCEPT_OWNED,
              CLAW_AUTOMATION_ACCEPT_ATTEMPT_TIMEOUT) == CLAW_AUTOMATION_ACCEPT_REJECTED);
    CHECK(claw_automation_accept_after_publish(
              CLAW_AUTOMATION_ACCEPT_OWNED,
              CLAW_AUTOMATION_ACCEPT_ATTEMPT_AMBIGUOUS) == CLAW_AUTOMATION_ACCEPT_UNCERTAIN);
    /* A transition from an unowned state is not proven and fails closed. */
    CHECK(claw_automation_accept_after_publish(
              CLAW_AUTOMATION_ACCEPT_NONE,
              CLAW_AUTOMATION_ACCEPT_ATTEMPT_OK) == CLAW_AUTOMATION_ACCEPT_UNCERTAIN);

    CHECK(claw_automation_accept_api_success(CLAW_AUTOMATION_ACCEPT_PUBLISHED));
    CHECK(claw_automation_accept_api_success(CLAW_AUTOMATION_ACCEPT_DISPATCHED));
    CHECK(!claw_automation_accept_api_success(CLAW_AUTOMATION_ACCEPT_NONE));
    CHECK(!claw_automation_accept_api_success(CLAW_AUTOMATION_ACCEPT_OWNED));
    CHECK(!claw_automation_accept_api_success(CLAW_AUTOMATION_ACCEPT_REJECTED));
    CHECK(!claw_automation_accept_api_success(CLAW_AUTOMATION_ACCEPT_UNCERTAIN));
    return 0;
}

static int test_dispatch_outcomes(void)
{
    CHECK(claw_automation_accept_after_dispatch(
              CLAW_AUTOMATION_ACCEPT_PUBLISHED,
              CLAW_AUTOMATION_ACCEPT_ATTEMPT_OK) == CLAW_AUTOMATION_ACCEPT_DISPATCHED);
    CHECK(claw_automation_accept_after_dispatch(
              CLAW_AUTOMATION_ACCEPT_PUBLISHED,
              CLAW_AUTOMATION_ACCEPT_ATTEMPT_REJECTED) == CLAW_AUTOMATION_ACCEPT_REJECTED);
    CHECK(claw_automation_accept_after_dispatch(
              CLAW_AUTOMATION_ACCEPT_PUBLISHED,
              CLAW_AUTOMATION_ACCEPT_ATTEMPT_TIMEOUT) == CLAW_AUTOMATION_ACCEPT_REJECTED);
    CHECK(claw_automation_accept_after_dispatch(
              CLAW_AUTOMATION_ACCEPT_PUBLISHED,
              CLAW_AUTOMATION_ACCEPT_ATTEMPT_AMBIGUOUS) == CLAW_AUTOMATION_ACCEPT_UNCERTAIN);
    CHECK(claw_automation_accept_after_dispatch(
              CLAW_AUTOMATION_ACCEPT_UNCERTAIN,
              CLAW_AUTOMATION_ACCEPT_ATTEMPT_OK) == CLAW_AUTOMATION_ACCEPT_UNCERTAIN);
    return 0;
}

static int test_boot_reconciliation(void)
{
    /* Accepted occurrences are not replayed after a restart; ambiguity is
     * surfaced instead of being guessed as success. */
    CHECK(claw_automation_accept_reconcile_boot(CLAW_AUTOMATION_ACCEPT_OWNED) ==
          CLAW_AUTOMATION_ACCEPT_UNCERTAIN);
    CHECK(claw_automation_accept_reconcile_boot(CLAW_AUTOMATION_ACCEPT_PUBLISHED) ==
          CLAW_AUTOMATION_ACCEPT_UNCERTAIN);
    CHECK(claw_automation_accept_reconcile_boot(CLAW_AUTOMATION_ACCEPT_NONE) ==
          CLAW_AUTOMATION_ACCEPT_NONE);
    CHECK(claw_automation_accept_reconcile_boot(CLAW_AUTOMATION_ACCEPT_REJECTED) ==
          CLAW_AUTOMATION_ACCEPT_REJECTED);
    CHECK(claw_automation_accept_reconcile_boot(CLAW_AUTOMATION_ACCEPT_DISPATCHED) ==
          CLAW_AUTOMATION_ACCEPT_DISPATCHED);
    CHECK(claw_automation_accept_reconcile_boot(CLAW_AUTOMATION_ACCEPT_UNCERTAIN) ==
          CLAW_AUTOMATION_ACCEPT_UNCERTAIN);

    /* Full recovery sequence for one accepted scheduled occurrence: after the
     * restart the same planned time is a duplicate, so it is never published
     * or counted as a successful one-shot again. */
    const int64_t planned = 1767225600000LL;
    claw_automation_accept_state_t recovered =
        claw_automation_accept_reconcile_boot(CLAW_AUTOMATION_ACCEPT_PUBLISHED);

    CHECK(recovered == CLAW_AUTOMATION_ACCEPT_UNCERTAIN);
    CHECK(claw_automation_accept_duplicate(recovered, planned, planned));
    CHECK(!claw_automation_accept_api_success(recovered));
    CHECK(!claw_automation_accept_once_completed(recovered, true));
    CHECK(claw_automation_accept_counts_run(recovered));
    return 0;
}

static int test_duplicate_occurrence(void)
{
    const int64_t planned = 1767225600000LL;

    CHECK(claw_automation_accept_duplicate(CLAW_AUTOMATION_ACCEPT_OWNED,
                                           planned, planned));
    CHECK(claw_automation_accept_duplicate(CLAW_AUTOMATION_ACCEPT_PUBLISHED,
                                           planned, planned));
    CHECK(claw_automation_accept_duplicate(CLAW_AUTOMATION_ACCEPT_DISPATCHED,
                                           planned, planned));
    CHECK(claw_automation_accept_duplicate(CLAW_AUTOMATION_ACCEPT_UNCERTAIN,
                                           planned, planned));
    CHECK(!claw_automation_accept_duplicate(CLAW_AUTOMATION_ACCEPT_REJECTED,
                                            planned, planned));
    CHECK(!claw_automation_accept_duplicate(CLAW_AUTOMATION_ACCEPT_NONE,
                                            planned, planned));
    CHECK(!claw_automation_accept_duplicate(CLAW_AUTOMATION_ACCEPT_PUBLISHED,
                                            planned, planned + 1));
    /* Run counting matches ownership: rejected occurrences do not count. */
    CHECK(claw_automation_accept_counts_run(CLAW_AUTOMATION_ACCEPT_OWNED));
    CHECK(claw_automation_accept_counts_run(CLAW_AUTOMATION_ACCEPT_UNCERTAIN));
    CHECK(!claw_automation_accept_counts_run(CLAW_AUTOMATION_ACCEPT_REJECTED));
    CHECK(!claw_automation_accept_counts_run(CLAW_AUTOMATION_ACCEPT_NONE));
    return 0;
}

static int test_once_completion(void)
{
    CHECK(claw_automation_accept_once_completed(CLAW_AUTOMATION_ACCEPT_PUBLISHED, true));
    CHECK(claw_automation_accept_once_completed(CLAW_AUTOMATION_ACCEPT_DISPATCHED, true));
    CHECK(!claw_automation_accept_once_completed(CLAW_AUTOMATION_ACCEPT_OWNED, true));
    CHECK(!claw_automation_accept_once_completed(CLAW_AUTOMATION_ACCEPT_REJECTED, true));
    CHECK(!claw_automation_accept_once_completed(CLAW_AUTOMATION_ACCEPT_UNCERTAIN, true));
    CHECK(!claw_automation_accept_once_completed(CLAW_AUTOMATION_ACCEPT_PUBLISHED, false));
    return 0;
}

static int test_occurrence_identity(void)
{
    char event_id[CLAW_AUTOMATION_ACCEPT_EVENT_ID_LEN];
    char other_id[CLAW_AUTOMATION_ACCEPT_EVENT_ID_LEN];
    char same_id[CLAW_AUTOMATION_ACCEPT_EVENT_ID_LEN];
    char key[CLAW_AUTOMATION_OCCURRENCE_KEY_LEN];
    const int64_t planned = 1767225600000LL;

    claw_automation_accept_event_id("auto_at_1", planned, event_id, sizeof(event_id));
    claw_automation_accept_event_id("auto_at_1", planned, same_id, sizeof(same_id));
    claw_automation_accept_event_id("auto_at_2", planned, other_id, sizeof(other_id));
    CHECK(strcmp(event_id, same_id) == 0);
    CHECK(strcmp(event_id, other_id) != 0);
    CHECK(strncmp(event_id, "sch-", 4) == 0);
    CHECK(strlen(event_id) == 12);

    claw_automation_accept_event_id("auto_at_1", planned + 1000,
                                    other_id, sizeof(other_id));
    CHECK(strcmp(event_id, other_id) != 0);

    claw_automation_accept_occurrence_key("auto_at_1", planned, key, sizeof(key));
    CHECK(strcmp(key, "auto_at_1:1767225600000") == 0);
    return 0;
}

int main(void)
{
    if (test_state_names() != 0) return 1;
    if (test_prepare_and_publish_gate() != 0) return 1;
    if (test_publish_outcomes() != 0) return 1;
    if (test_dispatch_outcomes() != 0) return 1;
    if (test_boot_reconciliation() != 0) return 1;
    if (test_duplicate_occurrence() != 0) return 1;
    if (test_once_completion() != 0) return 1;
    if (test_occurrence_identity() != 0) return 1;
    printf("AUTO-01 acceptance host tests: PASS\n");
    return 0;
}
