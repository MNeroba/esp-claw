/* CORE-03 host regression: post-dispatch tool result construction, cJSON
 * insertion checking and tool-round persistence truthfulness.
 *
 * Production definitions are generated at test build time from
 * claw_core_context.c, claw_core_context_persist.c and claw_core_utils.c.
 * cJSON is the real vendored implementation with allocation hooks; the
 * capability dispatch, cancellation and allocator boundary are mocked.
 */
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "claw_core_internal.h"
#include "esp_log.h"

static const char *TAG = "host-core03";

typedef union {
    max_align_t alignment;
    struct {
        size_t size;
        uint32_t magic;
    } allocation;
} allocation_header_t;

static size_t attempts;
static size_t fail_at;
static size_t live_bytes;
static size_t live_count;

static void *tracked_malloc(size_t size)
{
    allocation_header_t *header;

    attempts++;
    if (fail_at && attempts >= fail_at) {
        return NULL;
    }
    header = malloc(sizeof(*header) + size);
    assert(header);
    header->allocation.size = size;
    header->allocation.magic = 0xc03cafeu;
    live_bytes += size;
    live_count++;
    return header + 1;
}

static void tracked_free(void *pointer)
{
    allocation_header_t *header;

    if (!pointer) {
        return;
    }
    header = (allocation_header_t *)pointer - 1;
    assert(header->allocation.magic == 0xc03cafeu);
    assert(live_count > 0 && live_bytes >= header->allocation.size);
    live_bytes -= header->allocation.size;
    live_count--;
    header->allocation.magic = 0;
    free(header);
}

static void reset_events(void)
{
    attempts = 0;
    fail_at = 0;
}

static void assert_empty(void)
{
    assert(live_count == 0 && live_bytes == 0);
}

static char *tracked_strdup(const char *text)
{
    size_t size = strlen(text) + 1;
    char *copy = tracked_malloc(size);

    if (copy) {
        memcpy(copy, text, size);
    }
    return copy;
}

/* Production helpers used by the extracted definitions. */
char *claw_utils_string_dup(const char *src)
{
    return src ? tracked_strdup(src) : NULL;
}

const char *esp_err_to_name(esp_err_t err)
{
    switch (err) {
    case ESP_OK:
        return "ESP_OK";
    case ESP_FAIL:
        return "ESP_FAIL";
    case ESP_ERR_NO_MEM:
        return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG:
        return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE:
        return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_INVALID_RESPONSE:
        return "ESP_ERR_INVALID_RESPONSE";
    default:
        return "CLAW_ENDPOINT_ERR_CANCELLED";
    }
}

static claw_core_request_t s_request = {
    .request_id = 0xC03,
    .session_id = "core03-session",
    .user_text = "core03",
};

static struct claw_core_state s_core;
static const char *s_cap_names[8];
static size_t s_cap_calls;
static size_t s_cap_force_error_index = SIZE_MAX;
static size_t s_cancel_after_calls;
static bool s_cancel_before_dispatch;

bool claw_core_control_cancel_requested(claw_core_state_t *core, uint32_t request_id)
{
    (void)core;
    if (request_id != s_request.request_id) {
        return false;
    }
    if (s_cancel_before_dispatch) {
        return true;
    }
    return s_cancel_after_calls > 0 && s_cap_calls >= s_cancel_after_calls;
}

static esp_err_t mock_call_cap(const char *cap_name,
                               const char *input_json,
                               const claw_core_request_t *request,
                               char **out_output,
                               void *user_ctx)
{
    size_t index = s_cap_calls;

    (void)input_json;
    (void)request;
    (void)user_ctx;
    assert(out_output && index < sizeof(s_cap_names) / sizeof(s_cap_names[0]));
    *out_output = NULL;
    s_cap_names[index] = cap_name;
    s_cap_calls++;
    if (index == s_cap_force_error_index) {
        return ESP_FAIL;
    }
    *out_output = tracked_strdup(cap_name && strcmp(cap_name, "alpha") == 0 ?
                                 "{\"ok\":1}" : "done");
    return *out_output ? ESP_OK : ESP_ERR_NO_MEM;
}

#define malloc tracked_malloc
#define free tracked_free
#include "tool_context_functions.inc"
#include "tool_utils_functions.inc"
#include "tool_persist_functions.inc"
#include "tool_agent_loop_functions.inc"
#undef free
#undef malloc

static const char *const raw_assistant_json_1 =
    "{\"role\":\"assistant\",\"tool_calls\":["
    "{\"id\":\"call_1\",\"type\":\"function\",\"function\":"
    "{\"name\":\"alpha\",\"arguments\":\"{\\\"x\\\":1}\"}}]}";
static const char *const raw_assistant_json_2 =
    "{\"role\":\"assistant\",\"tool_calls\":["
    "{\"id\":\"call_1\",\"type\":\"function\",\"function\":"
    "{\"name\":\"alpha\",\"arguments\":\"{\\\"x\\\":1}\"}},"
    "{\"id\":\"call_2\",\"type\":\"function\",\"function\":"
    "{\"name\":\"beta\",\"arguments\":\"{}\"}}]}";

typedef struct {
    cJSON *runtime;
    claw_core_llm_response_t response;
    claw_core_llm_tool_call_t calls[2];
} tool_fixture_t;

static void fixture_init(tool_fixture_t *fixture, size_t tool_count)
{
    static char single_id[] = "call_1";
    static char single_name[] = "alpha";
    static char single_args[] = "{\"x\":1}";
    static char second_id[] = "call_2";
    static char second_name[] = "beta";
    static char second_args[] = "{}";

    assert(tool_count == 1 || tool_count == 2);
    memset(fixture, 0, sizeof(*fixture));
    fixture->runtime = cJSON_CreateArray();
    assert(fixture->runtime);
    {
        cJSON *seed = cJSON_Parse("{\"role\":\"user\",\"content\":\"seed\"}");
        assert(seed && cJSON_AddItemToArray(fixture->runtime, seed));
    }
    fixture->response.raw_message_json =
        (char *)(tool_count == 2 ? raw_assistant_json_2 : raw_assistant_json_1);
    fixture->response.tool_call_count = tool_count;
    fixture->response.tool_calls = fixture->calls;
    fixture->calls[0].id = single_id;
    fixture->calls[0].name = single_name;
    fixture->calls[0].arguments_json = single_args;
    if (tool_count == 2) {
        fixture->calls[1].id = second_id;
        fixture->calls[1].name = second_name;
        fixture->calls[1].arguments_json = second_args;
    }
}

static void fixture_free(tool_fixture_t *fixture)
{
    cJSON_Delete(fixture->runtime);
    fixture->runtime = NULL;
}

static void reset_cap_events(void)
{
    memset(s_cap_names, 0, sizeof(s_cap_names));
    s_cap_calls = 0;
    s_cap_force_error_index = SIZE_MAX;
    s_cancel_after_calls = 0;
    s_cancel_before_dispatch = false;
    reset_events();
}

static esp_err_t append_assistant(tool_fixture_t *fixture)
{
    return claw_core_append_assistant_tool_calls(fixture->runtime,
                                                 &fixture->response);
}

static esp_err_t run_tool_round(tool_fixture_t *fixture,
                                char *summary,
                                size_t summary_size,
                                char **out_json,
                                claw_core_tool_round_outcome_t *out_outcome)
{
    return claw_core_append_tool_results_messages(&s_core,
                                                  fixture->runtime,
                                                  &fixture->response,
                                                  &s_request,
                                                  summary,
                                                  summary_size,
                                                  out_json,
                                                  out_outcome);
}

static size_t count_text(const char *text, const char *needle)
{
    size_t count = 0;
    size_t needle_len = strlen(needle);
    const char *p = text;

    while ((p = strstr(p, needle)) != NULL) {
        count++;
        p += needle_len;
    }
    return count;
}

static void assert_dispatched_summary(const char *summary,
                                      size_t dispatched,
                                      const char *name_a,
                                      const char *name_b)
{
    char needle_a[64];
    char needle_b[64];

    snprintf(needle_a, sizeof(needle_a), "- %s:", name_a);
    snprintf(needle_b, sizeof(needle_b), "- %s:", name_b);
    if (dispatched >= 1) {
        assert(count_text(summary, needle_a) == 1);
    } else {
        assert(count_text(summary, needle_a) == 0);
    }
    if (dispatched >= 2) {
        assert(count_text(summary, needle_b) == 1);
    } else {
        assert(count_text(summary, needle_b) == 0);
    }
}

static void test_builder_success(size_t *out_allocations)
{
    tool_fixture_t fixture;
    char summary[CLAW_CORE_TOOL_SUMMARY_MAX_LEN] = {0};
    char *json = NULL;
    claw_core_tool_round_outcome_t outcome = {0};
    esp_err_t err;

    reset_cap_events();
    fixture_init(&fixture, 2);
    assert(append_assistant(&fixture) == ESP_OK);
    reset_events();
    err = run_tool_round(&fixture, summary, sizeof(summary), &json, &outcome);
    *out_allocations = attempts;
    assert(err == ESP_OK);
    assert(json && json[0]);
    assert(outcome.dispatched == 2);
    assert(outcome.result_messages == 2);
    assert(!outcome.incomplete);
    assert(s_cap_calls == 2);
    assert(strcmp(s_cap_names[0], "alpha") == 0);
    assert(strcmp(s_cap_names[1], "beta") == 0);
    assert_dispatched_summary(summary, 2, "alpha", "beta");

    {
        cJSON *parsed = cJSON_Parse(json);
        char *runtime_json = cJSON_PrintUnformatted(fixture.runtime);

        assert(parsed && cJSON_IsArray(parsed) && cJSON_GetArraySize(parsed) == 2);
        assert(cJSON_GetArraySize(fixture.runtime) == 4);
        assert(runtime_json && strstr(runtime_json, "\"role\":\"tool\""));
        for (int i = 0; i < 2; i++) {
            cJSON *message = cJSON_GetArrayItem(parsed, i);
            cJSON *same = cJSON_GetArrayItem(fixture.runtime, i + 2);

            assert(cJSON_Compare(message, same, true));
            assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(message, "role")),
                          "tool") == 0);
            assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(message,
                                                                   "tool_call_id")),
                          i == 0 ? "call_1" : "call_2") == 0);
            assert(!cJSON_IsTrue(cJSON_GetObjectItem(message, "is_error")));
        }
        cJSON_free(runtime_json);
        cJSON_Delete(parsed);
    }

    cJSON_free(json);
    fixture_free(&fixture);
    assert_empty();
    printf("PASS: two-tool round builds complete messages in %zu allocations\n",
           *out_allocations);
}

static void test_builder_allocation_failures(size_t allocations)
{
    assert(allocations > 0);
    for (size_t failure = 1; failure <= allocations; failure++) {
        tool_fixture_t fixture;
        char summary[CLAW_CORE_TOOL_SUMMARY_MAX_LEN] = {0};
        char *json = NULL;
        char *before = NULL;
        char *after = NULL;
        claw_core_tool_round_outcome_t outcome = {0};
        esp_err_t err;

        reset_cap_events();
        fixture_init(&fixture, 2);
        assert(append_assistant(&fixture) == ESP_OK);
        before = cJSON_PrintUnformatted(fixture.runtime);
        assert(before);

        reset_events();
        fail_at = failure;
        err = run_tool_round(&fixture, summary, sizeof(summary), &json, &outcome);
        fail_at = 0;

        after = cJSON_PrintUnformatted(fixture.runtime);
        assert(after);

        if (err == ESP_OK) {
            fprintf(stderr, "CORE-03: allocation %zu/%zu did not fail the round\n",
                    failure, allocations);
        }
        assert(err != ESP_OK);
        assert(json == NULL);
        assert(outcome.dispatched == s_cap_calls);
        assert(outcome.dispatched <= 2);
        assert(outcome.result_messages <= outcome.dispatched);
        if (outcome.dispatched > 0) {
            /* Any failure after a dispatch, including serialization of a
             * fully assembled round, must stay visible as incomplete. */
            assert(outcome.incomplete);
        } else {
            assert(!outcome.incomplete && outcome.result_messages == 0);
        }
        assert(!strcmp(before, after));
        assert_dispatched_summary(summary, outcome.dispatched, "alpha", "beta");
        for (size_t i = 0; i < s_cap_calls; i++) {
            for (size_t j = i + 1; j < s_cap_calls; j++) {
                assert(strcmp(s_cap_names[i], s_cap_names[j]) != 0);
            }
        }

        cJSON_free(after);
        cJSON_free(before);
        fixture_free(&fixture);
        assert_empty();
    }
    printf("PASS: all %zu post-dispatch construction failures roll back the round "
           "without losing dispatch evidence\n", allocations);
}

static void test_builder_error_result_kept(void)
{
    tool_fixture_t fixture;
    char summary[CLAW_CORE_TOOL_SUMMARY_MAX_LEN] = {0};
    char *json = NULL;
    claw_core_tool_round_outcome_t outcome = {0};
    esp_err_t err;

    reset_cap_events();
    s_cap_force_error_index = 1;
    fixture_init(&fixture, 2);
    assert(append_assistant(&fixture) == ESP_OK);
    err = run_tool_round(&fixture, summary, sizeof(summary), &json, &outcome);
    assert(err == ESP_OK);
    assert(outcome.dispatched == 2);
    assert(outcome.result_messages == 2);
    assert(!outcome.incomplete);
    assert_dispatched_summary(summary, 2, "alpha", "beta");

    {
        cJSON *parsed = cJSON_Parse(json);
        cJSON *failed = cJSON_GetArrayItem(parsed, 1);

        assert(parsed && cJSON_GetArraySize(parsed) == 2);
        assert(cJSON_IsTrue(cJSON_GetObjectItem(failed, "is_error")));
        assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(failed, "content")),
                       "ESP_FAIL"));
        cJSON_Delete(parsed);
    }
    cJSON_free(json);
    fixture_free(&fixture);
    assert_empty();
    puts("PASS: a capability error still yields a complete, non-retryable tool result");
}

static void test_builder_cancellation(void)
{
    tool_fixture_t fixture;
    char summary[CLAW_CORE_TOOL_SUMMARY_MAX_LEN] = {0};
    char *json = NULL;
    char *before = NULL;
    char *after = NULL;
    claw_core_tool_round_outcome_t outcome = {0};
    esp_err_t err;

    /* Cancellation before the first dispatch: nothing ran, no uncertainty. */
    reset_cap_events();
    s_cancel_before_dispatch = true;
    fixture_init(&fixture, 2);
    assert(append_assistant(&fixture) == ESP_OK);
    before = cJSON_PrintUnformatted(fixture.runtime);
    assert(before);
    err = run_tool_round(&fixture, summary, sizeof(summary), &json, &outcome);
    after = cJSON_PrintUnformatted(fixture.runtime);
    assert(after);
    assert(err == CLAW_ENDPOINT_ERR_CANCELLED);
    assert(json == NULL);
    assert(outcome.dispatched == 0 && outcome.result_messages == 0);
    assert(!outcome.incomplete);
    assert(s_cap_calls == 0);
    assert(!strcmp(before, after));
    cJSON_free(after);
    cJSON_free(before);
    fixture_free(&fixture);
    assert_empty();

    /* Cancellation after the first capability: its result is rolled back but
     * the dispatch stays visible as an incomplete outcome. */
    reset_cap_events();
    s_cancel_after_calls = 1;
    fixture_init(&fixture, 2);
    assert(append_assistant(&fixture) == ESP_OK);
    before = cJSON_PrintUnformatted(fixture.runtime);
    assert(before);
    memset(summary, 0, sizeof(summary));
    err = run_tool_round(&fixture, summary, sizeof(summary), &json, &outcome);
    after = cJSON_PrintUnformatted(fixture.runtime);
    assert(after);
    assert(err == CLAW_ENDPOINT_ERR_CANCELLED);
    assert(json == NULL);
    assert(outcome.dispatched == 1 && outcome.result_messages == 1);
    assert(outcome.incomplete);
    assert(s_cap_calls == 1 && strcmp(s_cap_names[0], "alpha") == 0);
    assert(!strcmp(before, after));
    assert_dispatched_summary(summary, 1, "alpha", "beta");
    cJSON_free(after);
    cJSON_free(before);
    fixture_free(&fixture);
    assert_empty();
    puts("PASS: cancellation distinguishes pre-dispatch from confirmed dispatch");
}

static void test_builder_rejects_bad_runtime(void)
{
    tool_fixture_t fixture;
    char summary[CLAW_CORE_TOOL_SUMMARY_MAX_LEN] = {0};
    char *json = NULL;
    claw_core_tool_round_outcome_t outcome = {0};

    reset_cap_events();
    fixture_init(&fixture, 1);
    {
        cJSON *object = cJSON_CreateObject();

        assert(object);
        json = (char *)0x1;
        assert(claw_core_append_tool_results_messages(&s_core,
                                                      object,
                                                      &fixture.response,
                                                      &s_request,
                                                      summary,
                                                      sizeof(summary),
                                                      &json,
                                                      &outcome) == ESP_ERR_INVALID_ARG);
        assert(json == NULL);
        assert(outcome.dispatched == 0 && !outcome.incomplete);
        assert(s_cap_calls == 0);
        cJSON_Delete(object);
    }
    fixture_free(&fixture);
    assert_empty();
    puts("PASS: a non-array runtime message list is rejected before dispatch");
}

static void test_assistant_tool_calls(void)
{
    cJSON *messages = cJSON_CreateArray();
    size_t allocations;
    size_t before_count;

    assert(messages);
    reset_events();
    assert(claw_core_append_assistant_tool_calls(messages, &(claw_core_llm_response_t) {
        .raw_message_json = (char *)raw_assistant_json_1,
    }) == ESP_OK);
    allocations = attempts;
    assert(cJSON_GetArraySize(messages) == 1);
    assert(cJSON_IsObject(cJSON_GetArrayItem(messages, 0)));
    cJSON_DeleteItemFromArray(messages, 0);
    assert(cJSON_GetArraySize(messages) == 0);
    assert(allocations > 0);

    /* Invalid JSON and non-object roots are refused atomically. */
    before_count = (size_t)cJSON_GetArraySize(messages);
    assert(claw_core_append_assistant_tool_calls(messages, &(claw_core_llm_response_t) {
        .raw_message_json = (char *)"not-json",
    }) == ESP_ERR_INVALID_STATE);
    assert(claw_core_append_assistant_tool_calls(messages, &(claw_core_llm_response_t) {
        .raw_message_json = (char *)"[]",
    }) == ESP_ERR_INVALID_STATE);
    assert(claw_core_append_assistant_tool_calls(messages, &(claw_core_llm_response_t) {
        .raw_message_json = NULL,
    }) == ESP_ERR_INVALID_STATE);
    assert((size_t)cJSON_GetArraySize(messages) == before_count);

    /* A non-array destination is a programming error, not a silent drop. */
    {
        cJSON *object = cJSON_CreateObject();

        assert(object);
        assert(claw_core_append_assistant_tool_calls(object, &(claw_core_llm_response_t) {
            .raw_message_json = (char *)raw_assistant_json_1,
        }) == ESP_ERR_INVALID_ARG);
        cJSON_Delete(object);
    }

    cJSON_Delete(messages);
    assert_empty();

    /* Every parser allocation failure leaves the destination unchanged. */
    for (size_t failure = 1; failure <= allocations; failure++) {
        cJSON *fresh = cJSON_CreateArray();
        char *before = cJSON_PrintUnformatted(fresh);
        char *after;

        assert(fresh && before);
        reset_events();
        fail_at = failure;
        assert(claw_core_append_assistant_tool_calls(fresh, &(claw_core_llm_response_t) {
            .raw_message_json = (char *)raw_assistant_json_1,
        }) != ESP_OK);
        fail_at = 0;
        after = cJSON_PrintUnformatted(fresh);
        assert(after && !strcmp(before, after));
        cJSON_free(after);
        cJSON_free(before);
        cJSON_Delete(fresh);
        assert_empty();
    }

    printf("PASS: assistant tool-call append checks cJSON insert failures and %zu "
           "parser allocation positions\n", allocations);
}

static void test_final_text_allocation(void)
{
    claw_core_response_t response = {0};
    claw_core_llm_response_t llm = {.text = "new answer"};

    response.text = tracked_strdup("old answer");
    response.error_message = tracked_strdup("old error");
    assert(response.text && response.error_message);
    reset_events();
    fail_at = 1;
    assert(claw_core_finish_from_plain_text(0xC03, &llm, &response) == ESP_ERR_NO_MEM);
    fail_at = 0;
    assert(!strcmp(response.text, "old answer"));
    assert(!strcmp(response.error_message, "old error"));

    assert(claw_core_finish_from_plain_text(0xC03, &llm, &response) == ESP_OK);
    assert(!strcmp(response.text, "new answer"));
    assert(response.error_message == NULL);
    assert(response.completion_type == CLAW_CORE_COMPLETION_DONE);
    tracked_free(response.text);
    assert(claw_core_finish_from_plain_text(0xC03, &llm, NULL) == ESP_ERR_INVALID_ARG);
    assert_empty();
    puts("PASS: final text allocation failure is reported without destroying prior state");
}

static void test_tool_call_validation(void)
{
    char id[] = "call_1";
    char name[] = "alpha";
    char arguments[] = "{\"x\":1}";
    claw_llm_tool_call_t call = {
        .id = id,
        .name = name,
        .arguments_json = arguments,
    };

    assert(tool_call_is_valid(&call));
    call.id = NULL;
    assert(!tool_call_is_valid(&call));
    call.id = (char *)"";
    assert(!tool_call_is_valid(&call));
    call.id = id;
    call.name = NULL;
    assert(!tool_call_is_valid(&call));
    call.name = name;
    call.arguments_json = NULL;
    assert(!tool_call_is_valid(&call));
    call.arguments_json = (char *)"";
    assert(!tool_call_is_valid(&call));
    call.arguments_json = (char *)"not-json";
    assert(!tool_call_is_valid(&call));
    call.arguments_json = arguments;
    assert(tool_call_is_valid(&call));
    assert(!tool_call_is_valid(NULL));
    puts("PASS: tool dispatch requires a call id, name and valid JSON arguments");
}

static void test_runtime_rollback(void)
{
    cJSON *runtime = cJSON_Parse(
        "[{\"role\":\"user\",\"content\":\"seed\"},"
        "{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"call_1\"}]},"
        "{\"role\":\"tool\",\"tool_call_id\":\"call_1\",\"content\":\"done\"}]");

    assert(runtime && cJSON_IsArray(runtime) && cJSON_GetArraySize(runtime) == 3);
    rollback_runtime_messages(runtime, 1);
    assert(cJSON_GetArraySize(runtime) == 1);
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(
        cJSON_GetArrayItem(runtime, 0), "content")), "seed"));
    /* Rollback to the current size is a no-op, including for non-arrays. */
    rollback_runtime_messages(runtime, 1);
    assert(cJSON_GetArraySize(runtime) == 1);
    {
        cJSON *object = cJSON_CreateObject();

        assert(object);
        rollback_runtime_messages(object, 0);
        cJSON_Delete(object);
    }
    cJSON_Delete(runtime);
    assert_empty();
    puts("PASS: failed tool rounds can drop the assistant call and partial results");
}

static esp_err_t s_persist_result;
static size_t s_persist_calls;
static size_t s_persist_record_count;
static claw_core_context_record_type_t s_persist_types[2];
static bool s_persist_turn_completed;
static bool s_persist_turn_successful;

static esp_err_t mock_persist_context(const claw_core_context_persist_batch_t *batch,
                                      void *user_ctx)
{
    (void)user_ctx;
    s_persist_calls++;
    if (!batch) {
        return ESP_ERR_INVALID_ARG;
    }
    s_persist_record_count = batch->record_count;
    s_persist_turn_completed = batch->turn_completed;
    s_persist_turn_successful = batch->turn_successful;
    for (size_t i = 0; i < batch->record_count &&
            i < sizeof(s_persist_types) / sizeof(s_persist_types[0]); i++) {
        s_persist_types[i] = batch->records[i].type;
    }
    return s_persist_result;
}

static void test_tool_round_persistence(void)
{
    const char *assistant = raw_assistant_json_1;
    const char *results = "[{\"role\":\"tool\",\"content\":\"done\"}]";

    memset(&s_core, 0, sizeof(s_core));
    s_core.persist_context = mock_persist_context;
    s_persist_calls = 0;
    s_persist_result = ESP_OK;
    assert(claw_core_persist_context_tool_round_if_configured(
               &s_core, &s_request, assistant, results) == ESP_OK);
    assert(s_persist_calls == 1);
    assert(s_persist_record_count == 2);
    assert(s_persist_types[0] == CLAW_CORE_CONTEXT_RECORD_ASSISTANT_TOOL);
    assert(s_persist_types[1] == CLAW_CORE_CONTEXT_RECORD_TOOL_RESULT);
    assert(!s_persist_turn_completed && !s_persist_turn_successful);

    s_persist_result = ESP_FAIL;
    assert(claw_core_persist_context_tool_round_if_configured(
               &s_core, &s_request, assistant, results) == ESP_FAIL);
    assert(s_persist_calls == 2);
    s_persist_result = ESP_OK;

    /* Invalid records fail before calling the persistence callback. */
    assert(claw_core_persist_context_tool_round_if_configured(
               &s_core, &s_request, NULL, results) == ESP_ERR_INVALID_ARG);
    assert(claw_core_persist_context_tool_round_if_configured(
               &s_core, &s_request, assistant, "") == ESP_ERR_INVALID_ARG);
    assert(s_persist_calls == 2);

    /* No persistence callback configured is a successful no-op. */
    s_core.persist_context = NULL;
    assert(claw_core_persist_context_tool_round_if_configured(
               &s_core, &s_request, assistant, results) == ESP_OK);
    assert(s_persist_calls == 2);

    for (unsigned mask = 0; mask < 8; mask++) {
        bool user = (mask & 1u) != 0;
        bool tools = (mask & 2u) != 0;
        bool final = (mask & 4u) != 0;

        assert(claw_core_context_persistence_complete(user, tools, final) ==
               (user && tools && final));
    }
    assert(!claw_core_context_persistence_complete(true, false, true));
    assert(claw_core_context_persistence_complete(true, true, true));
    puts("PASS: tool-round persistence failure and history-completeness truth table");
}

int main(void)
{
    cJSON_Hooks hooks = {
        .malloc_fn = tracked_malloc,
        .free_fn = tracked_free,
    };
    size_t allocations = 0;

    cJSON_InitHooks(&hooks);
    memset(&s_core, 0, sizeof(s_core));
    s_core.call_cap = mock_call_cap;

    test_builder_success(&allocations);
    test_builder_allocation_failures(allocations);
    test_builder_error_result_kept();
    test_builder_cancellation();
    test_builder_rejects_bad_runtime();
    test_final_text_allocation();
    test_tool_call_validation();
    test_runtime_rollback();
    test_assistant_tool_calls();
    test_tool_round_persistence();
    assert_empty();
    cJSON_InitHooks(NULL);
    puts("PASS: CORE-03 tool outcome regression complete");
    return 0;
}
