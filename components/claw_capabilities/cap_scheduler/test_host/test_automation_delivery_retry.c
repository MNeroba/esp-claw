/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Deterministic host tests for the explicit AUTO-05 delivery retry.
 *
 * The production pure unit (src/claw_automation_delivery_retry.c) is compiled
 * as-is together with the delivery-state policy unit. Storage and transport are
 * scripted adapters, so these tests prove the order, state gates, retry bound,
 * persistence-failure behaviour and authorization without ESP-IDF, a board, a
 * real DATA directory or any Agent invocation.
 */
#include "claw_automation_delivery_retry.h"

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

static void copy_text(char *dst, size_t size, const char *src)
{
    size_t length = strlen(src);

    if (length >= size) {
        length = size - 1;
    }
    memcpy(dst, src, length);
    dst[length] = '\0';
}

typedef struct {
    int loads;
    int begins;
    int sends;
    int settles;
    char order[8];
    size_t order_len;

    bool load_found;
    claw_automation_delivery_retry_persist_t begin_result;
    claw_automation_delivery_transport_t transport;
    bool settle_ok;

    claw_automation_delivery_retry_record_t loaded;
    claw_automation_delivery_state_t settled_state;
    bool settled_attempted;

    char sent_text[CLAW_AUTOMATION_DELIVERY_RETRY_TEXT_MAX];
    char sent_channel[CLAW_AUTOMATION_DELIVERY_RETRY_CHANNEL_MAX];
    char sent_chat_id[CLAW_AUTOMATION_DELIVERY_RETRY_CHAT_MAX];
} mock_t;

static void mock_note(mock_t *mock, char step)
{
    if (mock->order_len < sizeof(mock->order) - 1) {
        mock->order[mock->order_len++] = step;
        mock->order[mock->order_len] = '\0';
    }
}

static claw_automation_delivery_retry_record_t make_record(void)
{
    claw_automation_delivery_retry_record_t record = {0};

    copy_text(record.execution_id, sizeof(record.execution_id),
              "exe_0000000000001_001");
    copy_text(record.automation_id, sizeof(record.automation_id),
              "at_0000000000001_001");
    copy_text(record.state, sizeof(record.state), "success");
    record.terminal = true;
    copy_text(record.delivery, sizeof(record.delivery), "not_sent");
    record.provenance_present = true;
    record.delivery_attempted = false;
    record.retries_done = 0;
    copy_text(record.text, sizeof(record.text), "[Morning report]\nEverything is fine.");
    copy_text(record.channel, sizeof(record.channel), "telegram");
    copy_text(record.chat_id, sizeof(record.chat_id), "123456");
    record.notified = false;
    record.transport_available = true;
    return record;
}

static bool mock_load(void *ctx, claw_automation_delivery_retry_record_t *out)
{
    mock_t *mock = ctx;

    mock->loads++;
    mock_note(mock, 'L');
    if (!mock->load_found) {
        return false;
    }
    *out = mock->loaded;
    return true;
}

static claw_automation_delivery_retry_persist_t mock_begin(
    void *ctx,
    const claw_automation_delivery_retry_record_t *record)
{
    mock_t *mock = ctx;

    mock->begins++;
    mock_note(mock, 'B');
    (void)record;
    return mock->begin_result;
}

static claw_automation_delivery_transport_t mock_send(
    void *ctx,
    const claw_automation_delivery_retry_record_t *record)
{
    mock_t *mock = ctx;

    mock->sends++;
    mock_note(mock, 'S');
    copy_text(mock->sent_text, sizeof(mock->sent_text), record->text);
    copy_text(mock->sent_channel, sizeof(mock->sent_channel), record->channel);
    copy_text(mock->sent_chat_id, sizeof(mock->sent_chat_id), record->chat_id);
    return mock->transport;
}

static bool mock_settle(void *ctx,
                        const claw_automation_delivery_retry_record_t *record,
                        claw_automation_delivery_state_t state)
{
    mock_t *mock = ctx;

    mock->settles++;
    mock_note(mock, 'T');
    (void)record;
    mock->settled_state = state;
    mock->settled_attempted = record->delivery_attempted;
    return mock->settle_ok;
}

static mock_t make_mock(void)
{
    mock_t mock = {0};

    mock.load_found = true;
    mock.begin_result = CLAW_AUTOMATION_DELIVERY_RETRY_PERSIST_OK;
    mock.transport = CLAW_AUTOMATION_DELIVERY_TRANSPORT_ACCEPTED;
    mock.settle_ok = true;
    mock.loaded = make_record();
    return mock;
}

static claw_automation_delivery_retry_result_t run_retry(
    mock_t *mock,
    claw_automation_delivery_caller_t caller,
    bool confirmed,
    const char *expected_execution_id)
{
    const claw_automation_delivery_retry_ops_t ops = {
        .load_latest = mock_load,
        .begin_attempt = mock_begin,
        .send = mock_send,
        .settle = mock_settle,
    };

    return claw_automation_delivery_retry_execute(
        caller, confirmed, "at_0000000000001_001", expected_execution_id,
        &ops, mock);
}

static int test_allowed_not_sent(void)
{
    mock_t mock = make_mock();

    mock.loaded.delivery_attempted = false; /* explicit pre-send provenance */
    claw_automation_delivery_retry_result_t result =
        run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);

    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_ACCEPTED);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_ALLOWED);
    CHECK(result.delivery == CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED);
    CHECK(result.retries_used == 1);
    CHECK(result.retries_remaining == 0);
    CHECK(result.journal_updated);
    CHECK(mock.loads == 1);
    CHECK(mock.begins == 1);
    CHECK(mock.sends == 1);
    CHECK(mock.settles == 1);
    /* The provenance write is strictly before the transport call, and settle
     * is last. No other callback can run the Agent or replay the execution. */
    CHECK(strcmp(mock.order, "LBST") == 0);
    CHECK(strcmp(mock.sent_text, "[Morning report]\nEverything is fine.") == 0);
    CHECK(strcmp(mock.sent_channel, "telegram") == 0);
    CHECK(strcmp(mock.sent_chat_id, "123456") == 0);
    CHECK(mock.settled_state == CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED);
    /* Settle receives the immutable stored record; the production adapter
     * writes delivery_attempted=true itself. */
    CHECK(!mock.settled_attempted);
    return 0;
}

static int test_allowed_failed_and_matching_expected(void)
{
    mock_t mock = make_mock();

    mock.loaded.delivery_attempted = true; /* definitively rejected */
    mock.loaded.delivery[0] = '\0';
    copy_text(mock.loaded.delivery, sizeof(mock.loaded.delivery), "failed");
    claw_automation_delivery_retry_result_t result = run_retry(
        &mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true,
        "exe_0000000000001_001");

    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_ACCEPTED);
    CHECK(result.delivery == CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED);
    CHECK(result.retries_used == 1);
    CHECK(strcmp(mock.order, "LBST") == 0);

    /* An empty expected id means "latest terminal", which is still bounded. */
    mock_t latest = make_mock();

    result = run_retry(&latest, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, "");
    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_ACCEPTED);
    return 0;
}

static int test_denied_delivery_states(void)
{
    static const char *const DENIED[] = {
        "unknown", "sending", "delivered", "stored", "skipped", "pending",
        "none", "bogus", "",
    };

    for (size_t i = 0; i < ARRAY_SIZE(DENIED); i++) {
        mock_t mock = make_mock();

        copy_text(mock.loaded.delivery, sizeof(mock.loaded.delivery), DENIED[i]);
        claw_automation_delivery_retry_result_t result =
            run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);

        CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED);
        CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_NOT_RETRYABLE);
        CHECK(mock.begins == 0);
        CHECK(mock.sends == 0);
        CHECK(mock.settles == 0);
    }
    return 0;
}

static int test_provenance_fails_closed(void)
{
    mock_t mock = make_mock();

    /* not_sent is only safe when the journal explicitly says no send started. */
    mock.loaded.delivery_attempted = true;
    claw_automation_delivery_retry_result_t result =
        run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_PROVENANCE_UNSAFE);

    mock = make_mock();
    mock.loaded.delivery_attempted = false;
    copy_text(mock.loaded.delivery, sizeof(mock.loaded.delivery), "failed");
    result = run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_PROVENANCE_UNSAFE);

    mock = make_mock();
    mock.loaded.provenance_present = false;
    result = run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_PROVENANCE_UNSAFE);

    mock = make_mock();
    mock.loaded.delivery_attempted = true;
    copy_text(mock.loaded.delivery, sizeof(mock.loaded.delivery), "failed");
    mock.loaded.notified = true;
    result = run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_PROVENANCE_UNSAFE);

    /* Legacy "unavailable" parses as not_sent, but without an explicit
     * attempted marker it cannot prove that nothing was accepted. */
    mock = make_mock();
    copy_text(mock.loaded.delivery, sizeof(mock.loaded.delivery), "unavailable");
    mock.loaded.provenance_present = false;
    result = run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_PROVENANCE_UNSAFE);
    return 0;
}

static int test_non_terminal_denied(void)
{
    mock_t mock = make_mock();

    mock.loaded.terminal = false;
    copy_text(mock.loaded.state, sizeof(mock.loaded.state), "running");
    claw_automation_delivery_retry_result_t result =
        run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);

    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_NOT_RETRYABLE);
    CHECK(mock.begins == 0 && mock.sends == 0);
    return 0;
}

static int test_missing_execution(void)
{
    mock_t mock = make_mock();

    mock.load_found = false;
    claw_automation_delivery_retry_result_t result =
        run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);

    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_MISSING_EXECUTION);
    CHECK(result.execution_id[0] == '\0');
    CHECK(result.retries_used == 0);
    CHECK(result.retries_remaining == CLAW_AUTOMATION_DELIVERY_RETRY_MAX_ATTEMPTS);
    CHECK(mock.loads == 1);
    CHECK(mock.begins == 0);
    CHECK(mock.sends == 0);

    /* A record that claims another automation is not this automation's
     * latest execution and must not be sent from this request. */
    mock = make_mock();
    copy_text(mock.loaded.automation_id, sizeof(mock.loaded.automation_id),
              "at_other");
    result = run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_MISSING_EXECUTION);
    CHECK(mock.sends == 0);
    return 0;
}

static int test_persistence_failure_before_send(void)
{
    mock_t mock = make_mock();

    mock.begin_result = CLAW_AUTOMATION_DELIVERY_RETRY_PERSIST_FAILED;
    claw_automation_delivery_retry_result_t result =
        run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);

    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_JOURNAL_WRITE_FAILED);
    CHECK(result.delivery == CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT);
    CHECK(result.retries_used == 0);
    CHECK(!result.journal_updated);
    CHECK(mock.begins == 1);
    CHECK(mock.sends == 0);
    CHECK(mock.settles == 0);
    CHECK(strcmp(mock.order, "LB") == 0);
    return 0;
}

static int test_duplicate_retry_denied(void)
{
    mock_t mock = make_mock();

    mock.loaded.retries_done = CLAW_AUTOMATION_DELIVERY_RETRY_MAX_ATTEMPTS;
    claw_automation_delivery_retry_result_t result =
        run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);

    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_EXPIRED);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_ATTEMPT_LIMIT);
    CHECK(result.retries_used == CLAW_AUTOMATION_DELIVERY_RETRY_MAX_ATTEMPTS);
    CHECK(result.retries_remaining == 0);
    CHECK(mock.begins == 0 && mock.sends == 0);
    return 0;
}

static int test_superseded_executions(void)
{
    mock_t mock = make_mock();
    claw_automation_delivery_retry_result_t result = run_retry(
        &mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true,
        "exe_0000000000002_001");

    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_EXPIRED);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_SUPERSEDED);
    CHECK(mock.begins == 0 && mock.sends == 0);

    /* Another terminal execution appeared between load and the pre-send
     * provenance write: the adapter refuses before the transport call. */
    mock = make_mock();
    mock.begin_result = CLAW_AUTOMATION_DELIVERY_RETRY_PERSIST_SUPERSEDED;
    result = run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);
    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_EXPIRED);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_SUPERSEDED);
    CHECK(mock.sends == 0);
    return 0;
}

static int test_exhausted_at_begin(void)
{
    mock_t mock = make_mock();

    mock.begin_result = CLAW_AUTOMATION_DELIVERY_RETRY_PERSIST_EXHAUSTED;
    claw_automation_delivery_retry_result_t result =
        run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);

    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_EXPIRED);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_ATTEMPT_LIMIT);
    CHECK(result.retries_used == 0);
    CHECK(mock.sends == 0);
    return 0;
}

static int test_owner_admin_authorization(void)
{
    mock_t mock = make_mock();
    claw_automation_delivery_retry_result_t result = run_retry(
        &mock, CLAW_AUTOMATION_DELIVERY_CALLER_AGENT, true, NULL);

    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_UNAUTHORIZED);
    CHECK(mock.loads == 0 && mock.begins == 0 && mock.sends == 0);

    mock = make_mock();
    result = run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_NONE, true, NULL);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_UNAUTHORIZED);
    CHECK(mock.loads == 0);

    mock = make_mock();
    result = run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, false, NULL);
    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_CONFIRMATION_REQUIRED);
    CHECK(mock.loads == 0 && mock.sends == 0);

    /* Missing adapter plumbing is an invalid request, not a transport call. */
    claw_automation_delivery_retry_result_t invalid =
        claw_automation_delivery_retry_execute(
            CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, "", NULL, NULL, NULL);
    CHECK(invalid.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED);
    CHECK(invalid.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_INVALID_REQUEST);
    return 0;
}

static int test_missing_metadata_and_transport(void)
{
    mock_t mock = make_mock();

    mock.loaded.text[0] = '\0';
    claw_automation_delivery_retry_result_t result =
        run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_MISSING_METADATA);
    CHECK(mock.sends == 0);

    mock = make_mock();
    mock.loaded.channel[0] = '\0';
    result = run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_MISSING_METADATA);

    mock = make_mock();
    mock.loaded.chat_id[0] = '\0';
    result = run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_MISSING_METADATA);

    mock = make_mock();
    copy_text(mock.loaded.channel, sizeof(mock.loaded.channel), "web");
    result = run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_MISSING_METADATA);

    mock = make_mock();
    mock.loaded.transport_available = false;
    result = run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);
    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_TRANSPORT_UNAVAILABLE);
    CHECK(result.retries_used == 0);
    CHECK(mock.begins == 0 && mock.sends == 0);
    return 0;
}

static int test_transport_outcomes(void)
{
    mock_t mock = make_mock();

    mock.transport = CLAW_AUTOMATION_DELIVERY_TRANSPORT_REJECTED;
    claw_automation_delivery_retry_result_t result =
        run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);
    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_TRANSPORT_REJECTED);
    CHECK(result.delivery == CLAW_AUTOMATION_DELIVERY_STATE_FAILED);
    CHECK(result.retries_used == 1);
    CHECK(result.journal_updated);
    CHECK(mock.settled_state == CLAW_AUTOMATION_DELIVERY_STATE_FAILED);

    /* A rejected send stays `refused/transport_rejected` even when the
     * terminal journal write fails; journal_updated reports the latter. */
    mock = make_mock();
    mock.transport = CLAW_AUTOMATION_DELIVERY_TRANSPORT_REJECTED;
    mock.settle_ok = false;
    result = run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);
    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_TRANSPORT_REJECTED);
    CHECK(result.delivery == CLAW_AUTOMATION_DELIVERY_STATE_FAILED);
    CHECK(!result.journal_updated);

    mock = make_mock();
    mock.transport = CLAW_AUTOMATION_DELIVERY_TRANSPORT_AMBIGUOUS;
    result = run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);
    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_UNKNOWN);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_TRANSPORT_AMBIGUOUS);
    CHECK(result.delivery == CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN);
    CHECK(mock.settled_state == CLAW_AUTOMATION_DELIVERY_STATE_UNKNOWN);

    mock = make_mock();
    mock.transport = CLAW_AUTOMATION_DELIVERY_TRANSPORT_UNATTEMPTED;
    result = run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);
    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_TRANSPORT_UNATTEMPTED);
    CHECK(result.delivery == CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT);
    CHECK(mock.settled_state == CLAW_AUTOMATION_DELIVERY_STATE_NOT_SENT);

    /* A confirmed transport acceptance whose journal write fails is still a
     * confirmed acceptance; it is reported with journal_updated=false and the
     * on-disk `sending` marker fails closed on the next boot. */
    mock = make_mock();
    mock.settle_ok = false;
    result = run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);
    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_ACCEPTED);
    CHECK(result.reason == CLAW_AUTOMATION_DELIVERY_RETRY_REASON_JOURNAL_SETTLE_FAILED);
    CHECK(!result.journal_updated);
    CHECK(mock.sends == 1);
    return 0;
}

static int test_no_agent_or_execution_replay(void)
{
    mock_t mock = make_mock();
    const claw_automation_delivery_retry_record_t before = mock.loaded;

    claw_automation_delivery_retry_result_t result =
        run_retry(&mock, CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, true, NULL);

    CHECK(result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_ACCEPTED);
    /* The retry reuses the loaded snapshot; it does not advance/cancel/re-run
     * the execution, and the adapter surface has no Agent callback at all. */
    CHECK(memcmp(&mock.loaded, &before, sizeof(before)) == 0);
    CHECK(strcmp(mock.loaded.state, "success") == 0);
    CHECK(mock.loaded.retries_done == 0);
    CHECK(mock.loads == 1);
    CHECK(mock.begins == 1);
    CHECK(mock.sends == 1);
    CHECK(mock.settles == 1);
    return 0;
}

static int test_names_and_terminal_states(void)
{
    static const char *const TERMINAL[] = {
        "success", "no_changes", "failed", "timeout", "cancelled", "skipped",
        "interrupted", "delivery_failed",
    };
    static const char *const NOT_TERMINAL[] = {
        "queued", "running", "unknown", "bogus", "",
    };

    CHECK(strcmp(claw_automation_delivery_retry_outcome_name(
                     CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_ACCEPTED),
                 "accepted") == 0);
    CHECK(strcmp(claw_automation_delivery_retry_outcome_name(
                     CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED),
                 "refused") == 0);
    CHECK(strcmp(claw_automation_delivery_retry_outcome_name(
                     CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_EXPIRED),
                 "expired") == 0);
    CHECK(strcmp(claw_automation_delivery_retry_outcome_name(
                     CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_UNKNOWN),
                 "unknown") == 0);
    CHECK(strcmp(claw_automation_delivery_retry_reason_name(
                     CLAW_AUTOMATION_DELIVERY_RETRY_REASON_ATTEMPT_LIMIT),
                 "attempt_limit") == 0);
    CHECK(strcmp(claw_automation_delivery_retry_decision_name(
                     CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_PROVENANCE),
                 "provenance_unsafe") == 0);
    for (size_t i = 0; i < ARRAY_SIZE(TERMINAL); i++) {
        CHECK(claw_automation_delivery_retry_execution_terminal(TERMINAL[i]));
    }
    for (size_t i = 0; i < ARRAY_SIZE(NOT_TERMINAL); i++) {
        CHECK(!claw_automation_delivery_retry_execution_terminal(NOT_TERMINAL[i]));
    }
    CHECK(!claw_automation_delivery_retry_execution_terminal(NULL));
    return 0;
}

int main(void)
{
    struct {
        const char *name;
        int (*run)(void);
    } tests[] = {
        { "allowed_not_sent", test_allowed_not_sent },
        { "allowed_failed_and_matching_expected", test_allowed_failed_and_matching_expected },
        { "denied_delivery_states", test_denied_delivery_states },
        { "provenance_fails_closed", test_provenance_fails_closed },
        { "non_terminal_denied", test_non_terminal_denied },
        { "missing_execution", test_missing_execution },
        { "persistence_failure_before_send", test_persistence_failure_before_send },
        { "duplicate_retry_denied", test_duplicate_retry_denied },
        { "superseded_executions", test_superseded_executions },
        { "exhausted_at_begin", test_exhausted_at_begin },
        { "owner_admin_authorization", test_owner_admin_authorization },
        { "missing_metadata_and_transport", test_missing_metadata_and_transport },
        { "transport_outcomes", test_transport_outcomes },
        { "no_agent_or_execution_replay", test_no_agent_or_execution_replay },
        { "names_and_terminal_states", test_names_and_terminal_states },
    };

    for (size_t i = 0; i < ARRAY_SIZE(tests); i++) {
        if (tests[i].run() != 0) {
            fprintf(stderr, "%s FAILED\n", tests[i].name);
            return 1;
        }
        printf("PASS %s\n", tests[i].name);
    }
    printf("all %zu delivery-retry tests passed\n", ARRAY_SIZE(tests));
    return 0;
}
