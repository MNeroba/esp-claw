/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "claw_core.h"

/* Only the callback boundary is adapted. All functions under test and the
 * public request/record/batch types come from the production source. */
typedef struct {
    claw_core_persist_context_fn persist_context;
    void *persist_context_user_ctx;
} claw_core_state_t;

static struct {
    void *history_lock;
    void *write_lock;
} s_memory;

static unsigned s_history_depth;
static unsigned s_write_depth;
static unsigned s_persist_calls;
static unsigned s_manual_consumed;
static unsigned s_extract_calls;
static unsigned s_cases;
static bool s_manual;
static esp_err_t s_persist_result;
static esp_err_t s_extract_result;
static claw_core_context_persist_batch_t s_seen;
static claw_core_context_record_t s_records[4];

static const claw_core_request_t s_request = {
    .request_id = 17,
    .session_id = "host-only-session",
    .user_text = "Remember the user's preference",
};

static int xSemaphoreTakeRecursive(void *lock, TickType_t timeout)
{
    assert(lock == s_memory.history_lock && lock);
    assert(timeout == portMAX_DELAY);
    assert(s_write_depth == 0);
    ++s_history_depth;
    return pdTRUE;
}

static int xSemaphoreGiveRecursive(void *lock)
{
    assert(lock == s_memory.history_lock && s_history_depth == 1);
    --s_history_depth;
    return pdTRUE;
}

static uint32_t claw_memory_write_guard_begin(void)
{
    assert(s_memory.write_lock && s_history_depth == 0);
    ++s_write_depth;
    return 0;
}

static void claw_memory_write_guard_end(void)
{
    assert(s_write_depth == 1);
    --s_write_depth;
}

static bool claw_memory_request_take_manual_write_unlocked(uint32_t request_id)
{
    assert(s_write_depth == 1 && s_history_depth == 0);
    assert(request_id == s_request.request_id);
    ++s_manual_consumed;
    bool manual = s_manual;
    s_manual = false;
    return manual;
}

static esp_err_t claw_memory_async_extract_ensure_started(const claw_core_request_t *request)
{
    assert(request == &s_request);
    assert(s_write_depth == 1 && s_history_depth == 0);
    assert(s_seen.turn_completed && s_seen.turn_successful);
    assert(s_persist_result == ESP_OK && !s_manual);
    ++s_extract_calls;
    return s_extract_result;
}

static esp_err_t persist_context_unlocked(const claw_core_context_persist_batch_t *batch,
                                          void *user_ctx)
{
    assert(s_history_depth == 1 && s_write_depth == 0);
    assert(user_ctx == &s_seen);
    ++s_persist_calls;
    if (!batch) return ESP_ERR_INVALID_ARG;
    assert(batch->records && batch->record_count <= 4);
    s_seen = *batch;
    memcpy(s_records, batch->records, batch->record_count * sizeof(s_records[0]));
    s_seen.records = s_records;
    return s_persist_result;
}

#include "production_callbacks.inc"

static claw_core_state_t s_core = {
    .persist_context = claw_memory_persist_context_callback,
    .persist_context_user_ctx = &s_seen,
};

static void next_case(void)
{
    assert(s_history_depth == 0 && s_write_depth == 0);
    ++s_cases;
    s_persist_calls = s_manual_consumed = s_extract_calls = 0;
    s_manual = false;
    s_persist_result = s_extract_result = ESP_OK;
    memset(&s_seen, 0, sizeof(s_seen));
    memset(s_records, 0, sizeof(s_records));
    s_memory.history_lock = &s_history_depth;
    s_memory.write_lock = &s_write_depth;
}

static void assert_closed(bool successful, unsigned extracts)
{
    assert(s_persist_calls == 1);
    assert(s_seen.request == &s_request);
    assert(s_seen.session_id == s_request.session_id);
    assert(s_seen.turn_completed && s_seen.turn_successful == successful);
    assert(s_seen.record_count == 1);
    assert(s_records[0].type == CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL);
    assert(s_manual_consumed == 1 && !s_manual);
    assert(s_extract_calls == extracts);
    assert(s_history_depth == 0 && s_write_depth == 0);
}

int main(void)
{
    const char *texts[] = { "first message", "message appended to the same run" };
    bool persisted = false;

    next_case();
    s_manual = true;
    assert(claw_core_persist_context_user_messages_if_configured(
        &s_core, &s_request, texts, 2, &persisted) == ESP_OK);
    assert(persisted && s_persist_calls == 1 && s_seen.record_count == 2);
    assert(!s_seen.turn_completed && !s_seen.turn_successful);
    assert(s_records[0].type == CLAW_CORE_CONTEXT_RECORD_USER);
    assert(s_records[1].text == texts[1]);
    assert(s_manual && s_manual_consumed == 0 && s_extract_calls == 0);

    next_case();
    assert(claw_core_persist_context_tool_round_if_configured(
        &s_core, &s_request, "assistant tool JSON", "tool result JSON") == ESP_OK);
    assert(s_persist_calls == 1 && s_seen.record_count == 2);
    assert(s_records[0].type == CLAW_CORE_CONTEXT_RECORD_ASSISTANT_TOOL);
    assert(s_records[1].type == CLAW_CORE_CONTEXT_RECORD_TOOL_RESULT);
    assert(!s_seen.turn_completed && !s_seen.turn_successful);
    assert(s_manual_consumed == 0 && s_extract_calls == 0);

    next_case();
    assert(claw_core_persist_context_final_if_configured(
        &s_core, &s_request, "final JSON", "final text", true) == ESP_OK);
    assert_closed(true, 1);
    assert(strcmp(s_records[0].message_json, "final JSON") == 0);

    /* A partial answer and a failure/cancellation trace close the turn, but
     * must not start fact extraction. Both still clear manual-write state. */
    for (unsigned manual = 0; manual < 2; ++manual) {
        next_case();
        s_manual = manual != 0;
        assert(claw_core_persist_context_final_if_configured(
            &s_core, &s_request, NULL, "partial text or failure trace", false) == ESP_OK);
        assert_closed(false, 0);
        assert(s_records[0].message_json == NULL);
    }

    next_case();
    s_manual = true;
    assert(claw_core_persist_context_final_if_configured(
        &s_core, &s_request, "final JSON", "final text", true) == ESP_OK);
    assert_closed(true, 0);

    for (unsigned manual = 0; manual < 2; ++manual) {
        next_case();
        s_manual = manual != 0;
        s_persist_result = ESP_FAIL;
        assert(claw_core_persist_context_final_if_configured(
            &s_core, &s_request, "final JSON", "final text", true) == ESP_FAIL);
        assert_closed(true, 0);
    }

    next_case();
    s_extract_result = ESP_ERR_NO_MEM;
    assert(claw_core_persist_context_final_if_configured(
        &s_core, &s_request, "final JSON", "final text", true) == ESP_OK);
    assert_closed(true, 1); /* Background extraction is best effort. */

    next_case();
    s_persist_result = ESP_FAIL;
    persisted = true;
    assert(claw_core_persist_context_user_messages_if_configured(
        &s_core, &s_request, texts, 2, &persisted) == ESP_FAIL);
    assert(!persisted && s_extract_calls == 0 && s_manual_consumed == 0);

    next_case();
    const char *invalid_texts[] = { "valid", "" };
    assert(claw_core_persist_context_user_messages_if_configured(
        &s_core, &s_request, invalid_texts, 2, &persisted) == ESP_ERR_INVALID_ARG);
    assert(!persisted && s_persist_calls == 0);

    next_case();
    assert(claw_core_persist_context_tool_round_if_configured(
        &s_core, &s_request, "assistant tool JSON", NULL) == ESP_ERR_INVALID_ARG);
    assert(s_persist_calls == 0);

    next_case();
    claw_core_request_t no_session = s_request;
    no_session.session_id = "";
    assert(claw_core_persist_context_final_if_configured(
        &s_core, &no_session, NULL, "text", true) == ESP_OK);
    assert(s_persist_calls == 0);
    assert(claw_core_persist_context_final_if_configured(
        NULL, &s_request, NULL, "text", true) == ESP_OK);
    assert(s_persist_calls == 0);

    next_case();
    const claw_core_context_record_t record = {
        .type = CLAW_CORE_CONTEXT_RECORD_USER, .text = "unfinished turn",
    };
    assert(persist_context_batch_if_configured(
        &s_core, &s_request, &record, 1, false, true) == ESP_OK);
    assert(!s_seen.turn_completed && !s_seen.turn_successful);
    assert(s_extract_calls == 0 && s_manual_consumed == 0);

    next_case();
    s_memory.history_lock = NULL;
    assert(claw_core_persist_context_final_if_configured(
        &s_core, &s_request, NULL, "text", true) == ESP_ERR_INVALID_STATE);
    assert(s_persist_calls == 0 && s_extract_calls == 0);

    next_case();
    s_memory.write_lock = NULL;
    assert(claw_core_persist_context_final_if_configured(
        &s_core, &s_request, NULL, "text", true) == ESP_OK);
    assert(s_persist_calls == 1 && s_extract_calls == 0 && s_manual_consumed == 0);

    next_case();
    assert(claw_memory_persist_context_callback(NULL, &s_seen) == ESP_ERR_INVALID_ARG);
    assert(s_persist_calls == 1 && s_extract_calls == 0 && s_manual_consumed == 0);

    assert(s_history_depth == 0 && s_write_depth == 0);
    printf("context persistence: %u scenarios passed; six production functions, no network/device IO\n", s_cases);
    return 0;
}
