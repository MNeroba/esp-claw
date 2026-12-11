/* CORE-01/CORE-02 host regression: tool-round cancellation gate, truthful
 * post-dispatch outcome accounting and replay-denying retry eligibility.
 *
 * Production definitions are generated at test build time from
 * claw_core_agent_loop.c, claw_core_context.c, claw_core_context_persist.c,
 * claw_core_utils.c, claw_core_control.c and claw_core_messages.c. Real cJSON
 * with allocation hooks, the real stop/dispatch gate and the real automation
 * retry predicate are used. Only the capability, persistence and LLM/log
 * boundaries are doubles.
 */
#include <assert.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "claw_automation_retry.h"
#include "claw_core_internal.h"
#include "esp_log.h"

#define TAG "host-tool-loop"

/* ------------------------------------------------------ tracked allocator */

typedef union {
    max_align_t alignment;
    struct {
        size_t size;
        uint32_t magic;
    } allocation;
} allocation_header_t;

static size_t s_live_bytes;
static size_t s_live_count;

static void *tracked_malloc(size_t size)
{
    allocation_header_t *header = malloc(sizeof(*header) + size);

    if (!header) {
        return NULL;
    }
    header->allocation.size = size;
    header->allocation.magic = 0xc0102u;
    s_live_bytes += size;
    s_live_count++;
    return header + 1;
}

static void *tracked_calloc(size_t count, size_t size)
{
    void *pointer;

    if (size != 0 && count > SIZE_MAX / size) {
        return NULL;
    }
    pointer = tracked_malloc(count * size);
    if (pointer) {
        memset(pointer, 0, count * size);
    }
    return pointer;
}

static void tracked_free(void *pointer)
{
    allocation_header_t *header;

    if (!pointer) {
        return;
    }
    header = (allocation_header_t *)pointer - 1;
    assert(header->allocation.magic == 0xc0102u);
    assert(s_live_count > 0 && s_live_bytes >= header->allocation.size);
    s_live_bytes -= header->allocation.size;
    s_live_count--;
    header->allocation.magic = 0;
    free(header);
}

__attribute__((used)) static void *tracked_realloc(void *pointer, size_t size)
{
    allocation_header_t *header;
    allocation_header_t *grown;

    if (!pointer) {
        return tracked_malloc(size);
    }
    header = (allocation_header_t *)pointer - 1;
    assert(header->allocation.magic == 0xc0102u);
    grown = realloc(header, sizeof(*grown) + size);
    assert(grown);
    assert(s_live_bytes >= header->allocation.size);
    s_live_bytes = s_live_bytes - header->allocation.size + size;
    grown->allocation.size = size;
    grown->allocation.magic = 0xc0102u;
    return grown + 1;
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

static void assert_empty(void)
{
    assert(s_live_count == 0 && s_live_bytes == 0);
}

/* ------------------------------------------------- production dependencies */

char *claw_utils_string_dup(const char *src)
{
    return src ? tracked_strdup(src) : NULL;
}

char *claw_utils_string_dup_printf(const char *fmt, ...)
{
    va_list args;
    va_list copy;
    int needed;
    char *buf;

    if (!fmt) {
        return NULL;
    }
    va_start(args, fmt);
    va_copy(copy, args);
    needed = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (needed < 0) {
        va_end(args);
        return NULL;
    }
    buf = tracked_calloc(1, (size_t)needed + 1);
    if (buf) {
        vsnprintf(buf, (size_t)needed + 1, fmt, args);
    }
    va_end(args);
    return buf;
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
    case ESP_ERR_TIMEOUT:
        return "ESP_ERR_TIMEOUT";
    case CLAW_ENDPOINT_ERR_CANCELLED:
        return "CLAW_ENDPOINT_ERR_CANCELLED";
    default:
        return "ESP_ERR_UNKNOWN";
    }
}

#define malloc tracked_malloc
#define calloc tracked_calloc
#define realloc tracked_realloc
#define free tracked_free
#include "tool_loop_functions.inc"
#include "tool_context_functions.inc"
#include "tool_utils_functions.inc"
#include "tool_persist_functions.inc"
#include "tool_control_functions.inc"
#include "tool_mailbox_functions.inc"
#include "tool_inbox_functions.inc"
#undef free
#undef realloc
#undef calloc
#undef malloc

/* --------------------------------------------------------- scenario state */

#define MAX_CAP_CALLS 8

static struct claw_core_state s_core;
static claw_core_request_t s_request = {
    .request_id = 0x0C01,
    .session_id = "core01-session",
    .user_text = "core01 request",
};

static char s_cap_names[MAX_CAP_CALLS][32];
static size_t s_cap_calls;
static size_t s_cap_cancel_at = SIZE_MAX;
static size_t s_cap_drop_output_at = SIZE_MAX;

static esp_err_t s_persist_result;
static size_t s_persist_calls;
static size_t s_persist_record_count;
static claw_core_context_record_type_t s_persist_types[2];

static void scenario_begin(void)
{
    memset(&s_core, 0, sizeof(s_core));
    s_core.initialized = true;
    s_core.inflight_lock = xSemaphoreCreateMutex();
    assert(s_core.inflight_lock);
    s_core.inflight_request_id = s_request.request_id;
    snprintf(s_core.inflight_session_id, sizeof(s_core.inflight_session_id),
             "%s", s_request.session_id);
    s_core.agent_loop_phase = CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL;
    s_core.inflight_abort = false;
    s_core.inflight_abort_reason = CLAW_CORE_CONTROL_ABORT_REASON_NONE;
    s_core.call_cap = NULL;

    memset(s_cap_names, 0, sizeof(s_cap_names));
    s_cap_calls = 0;
    s_cap_cancel_at = SIZE_MAX;
    s_cap_drop_output_at = SIZE_MAX;

    s_persist_result = ESP_OK;
    s_persist_calls = 0;
    s_persist_record_count = 0;
    memset(s_persist_types, 0, sizeof(s_persist_types));
}

static void scenario_end(void)
{
    if (s_core.inflight_lock) {
        vSemaphoreDelete(s_core.inflight_lock);
        s_core.inflight_lock = NULL;
    }
    assert_empty();
}

static void tally_begin(claw_core_tool_round_tally_t *tally)
{
    memset(tally, 0, sizeof(*tally));
    tally->rounds_persisted = true;
}

/* -------------------------------------------------------- capability mock */

static esp_err_t mock_call_cap(const char *cap_name,
                               const char *input_json,
                               const claw_core_request_t *request,
                               char **out_output,
                               void *user_ctx)
{
    size_t index = s_cap_calls;

    (void)input_json;
    (void)user_ctx;
    assert(out_output != NULL);
    assert(index < MAX_CAP_CALLS);
    *out_output = NULL;
    snprintf(s_cap_names[index], sizeof(s_cap_names[index]), "%s",
             cap_name ? cap_name : "(null)");
    s_cap_calls++;

    if (index == s_cap_cancel_at) {
        /* Cancellation arrives while this capability is running: the effect
         * below is already performed when the gate is checked again. */
        assert(claw_core_control_cancel_request(&s_core,
                                                request->request_id) == ESP_OK);
    }
    if (index == s_cap_drop_output_at) {
        /* The external action completed, but its output is lost. */
        return ESP_OK;
    }
    *out_output = tracked_strdup("done");
    return *out_output ? ESP_OK : ESP_ERR_NO_MEM;
}

/* ------------------------------------------------------- persistence mock */

static esp_err_t mock_persist_context(const claw_core_context_persist_batch_t *batch,
                                      void *user_ctx)
{
    (void)user_ctx;
    s_persist_calls++;
    if (!batch) {
        return ESP_ERR_INVALID_ARG;
    }
    s_persist_record_count = batch->record_count;
    for (size_t i = 0; i < batch->record_count &&
            i < sizeof(s_persist_types) / sizeof(s_persist_types[0]); i++) {
        s_persist_types[i] = batch->records[i].type;
    }
    return s_persist_result;
}

/* --------------------------------------------------------------- fixtures */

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
    char ids[2][16];
    char names[2][16];
    char args[2][16];
    char summary[CLAW_CORE_TOOL_SUMMARY_MAX_LEN];
} fixture_t;

static void fixture_set_round(fixture_t *fixture, size_t tool_count)
{
    assert(tool_count == 1 || tool_count == 2);
    fixture->response.tool_call_count = tool_count;
    fixture->response.tool_calls = fixture->calls;
    fixture->response.raw_message_json =
        (char *)(tool_count == 2 ? raw_assistant_json_2 : raw_assistant_json_1);
    snprintf(fixture->ids[0], sizeof(fixture->ids[0]), "call_1");
    snprintf(fixture->names[0], sizeof(fixture->names[0]), "alpha");
    snprintf(fixture->args[0], sizeof(fixture->args[0]), "{\"x\":1}");
    fixture->calls[0].id = fixture->ids[0];
    fixture->calls[0].name = fixture->names[0];
    fixture->calls[0].arguments_json = fixture->args[0];
    if (tool_count == 2) {
        snprintf(fixture->ids[1], sizeof(fixture->ids[1]), "call_2");
        snprintf(fixture->names[1], sizeof(fixture->names[1]), "beta");
        snprintf(fixture->args[1], sizeof(fixture->args[1]), "{}");
        fixture->calls[1].id = fixture->ids[1];
        fixture->calls[1].name = fixture->names[1];
        fixture->calls[1].arguments_json = fixture->args[1];
    }
}

static void fixture_init(fixture_t *fixture, size_t tool_count)
{
    memset(fixture, 0, sizeof(*fixture));
    fixture->runtime = cJSON_CreateArray();
    assert(fixture->runtime);
    {
        cJSON *seed = cJSON_Parse("{\"role\":\"user\",\"content\":\"seed\"}");

        assert(seed);
        assert(cJSON_AddItemToArray(fixture->runtime, seed));
    }
    fixture_set_round(fixture, tool_count);
}

static void fixture_free(fixture_t *fixture)
{
    cJSON_Delete(fixture->runtime);
    fixture->runtime = NULL;
}

static esp_err_t run_round(fixture_t *fixture,
                           claw_core_tool_round_tally_t *tally,
                           char **out_error)
{
    return claw_core_tool_round_run(&s_core,
                                    &s_request,
                                    &fixture->response,
                                    fixture->runtime,
                                    fixture->summary,
                                    sizeof(fixture->summary),
                                    tally,
                                    out_error);
}

static size_t count_text(const char *text, const char *needle)
{
    size_t count = 0;
    size_t needle_len = strlen(needle);
    const char *cursor = text;

    while ((cursor = strstr(cursor, needle)) != NULL) {
        count++;
        cursor += needle_len;
    }
    return count;
}

static claw_automation_core_outcome_t outcome_from_response(
    const claw_core_response_t *response, bool received)
{
    claw_automation_core_outcome_t outcome = {0};

    if (!response) {
        return outcome;
    }
    outcome.response_received = received;
    outcome.tool_calls_dispatched = response->tool_calls_dispatched;
    outcome.tool_effects_uncertain = response->tool_effects_uncertain;
    outcome.context_persisted = response->context_persisted;
    return outcome;
}

static claw_automation_retry_state_t retry_state(claw_automation_core_outcome_t core,
                                                 bool cancelled)
{
    return (claw_automation_retry_state_t) {
        .agent_task = true,
        .transient = true,
        .cancelled = cancelled,
        .attempts_done = 0,
        .max_retries = 3,
        .core = core,
    };
}

/* Finish a failed run the way the agent loop does: publish the tally, then on
 * cancellation replace the generic error with truthful effect accounting. */
static void finish_failed_response(claw_core_response_t *response,
                                   const claw_core_tool_round_tally_t *tally,
                                   char *error_message,
                                   bool cancelled)
{
    memset(response, 0, sizeof(*response));
    response->request_id = s_request.request_id;
    response->status = CLAW_CORE_RESPONSE_STATUS_ERROR;
    response->error_message = error_message;
    apply_tool_round_outcome(response, tally, false);
    if (cancelled) {
        set_cancel_outcome_message(response, tally);
    }
}

/* ------------------------------------------------------------------ tests */

static void test_cancel_before_first_tool(void)
{
    fixture_t fixture;
    claw_core_tool_round_tally_t tally;
    claw_core_response_t response = {0};
    char *error = NULL;
    char *before = NULL;
    char *after = NULL;
    esp_err_t err;

    scenario_begin();
    s_core.call_cap = mock_call_cap;
    s_core.persist_context = mock_persist_context;

    /* Cancellation between the completed LLM response and tool 1. */
    assert(claw_core_control_cancel_request(&s_core, s_request.request_id) == ESP_OK);
    assert(claw_core_control_cancel_requested(&s_core, s_request.request_id));

    fixture_init(&fixture, 2);
    before = cJSON_PrintUnformatted(fixture.runtime);
    assert(before);

    tally_begin(&tally);
    err = run_round(&fixture, &tally, &error);
    after = cJSON_PrintUnformatted(fixture.runtime);
    assert(after);

    assert(err == CLAW_ENDPOINT_ERR_CANCELLED);
    assert(error != NULL);
    assert(s_cap_calls == 0);
    assert(tally.dispatched == 0);
    assert(!tally.effects_uncertain);
    assert(tally.rounds_persisted);
    /* The assistant tool-call message was appended and then rolled back: no
     * malformed history can reach the next request. */
    assert(strcmp(before, after) == 0);
    assert(fixture.summary[0] == '\0');
    assert(s_persist_calls == 0);

    finish_failed_response(&response, &tally, error, true);
    error = NULL;
    assert(response.status == CLAW_CORE_RESPONSE_STATUS_ERROR);
    assert(response.text == NULL);
    assert(response.tool_calls_dispatched == 0);
    assert(!response.tool_effects_uncertain);
    assert(strcmp(response.error_message, "request cancelled") == 0);

    {
        claw_automation_core_outcome_t core = outcome_from_response(&response, true);
        claw_automation_retry_state_t canceled = retry_state(core, true);
        claw_automation_retry_state_t transient = retry_state(core, false);

        assert(claw_automation_retry_decide(&canceled) ==
               CLAW_AUTOMATION_RETRY_DENIED_CANCELLED);
        /* A proven pre-dispatch failure keeps its bounded retry. */
        assert(claw_automation_retry_decide(&transient) ==
               CLAW_AUTOMATION_RETRY_ALLOWED);
        assert(claw_automation_attempt_outcome_classify(&core) ==
               CLAW_AUTOMATION_ATTEMPT_PRE_DISPATCH);
    }

    claw_core_response_free(&response);
    cJSON_free(after);
    cJSON_free(before);
    fixture_free(&fixture);
    scenario_end();
    puts("PASS: cancel between LLM response and tool 1 dispatches nothing");
}

static void test_cancel_during_first_tool(void)
{
    fixture_t fixture;
    claw_core_tool_round_tally_t tally;
    claw_core_response_t response = {0};
    char *error = NULL;
    char *before = NULL;
    char *after = NULL;
    char *trace = NULL;
    esp_err_t err;

    scenario_begin();
    s_core.call_cap = mock_call_cap;
    s_core.persist_context = mock_persist_context;
    /* The external cancel arrives while tool 1 is running. */
    s_cap_cancel_at = 0;

    fixture_init(&fixture, 2);
    before = cJSON_PrintUnformatted(fixture.runtime);
    assert(before);

    tally_begin(&tally);
    err = run_round(&fixture, &tally, &error);
    after = cJSON_PrintUnformatted(fixture.runtime);
    assert(after);

    assert(err == CLAW_ENDPOINT_ERR_CANCELLED);
    assert(error != NULL);
    assert(strstr(error, "1 capability call(s) were dispatched") != NULL);
    /* Tool 2 never runs, and no capability is replayed. */
    assert(s_cap_calls == 1);
    assert(strcmp(s_cap_names[0], "alpha") == 0);
    assert(strcmp(before, after) == 0);

    assert(tally.dispatched == 1);
    assert(tally.effects_uncertain);
    assert(tally.rounds_persisted);
    assert(count_text(fixture.summary, "- alpha:") == 1);
    assert(count_text(fixture.summary, "- beta:") == 0);

    finish_failed_response(&response, &tally, error, true);
    error = NULL;
    assert(response.status == CLAW_CORE_RESPONSE_STATUS_ERROR);
    assert(response.text == NULL);
    assert(response.tool_calls_dispatched == 1);
    assert(response.tool_effects_uncertain);
    assert(strstr(response.error_message,
                  "request cancelled after 1 capability call(s) were dispatched") != NULL);
    assert(strstr(response.error_message, "uncertain") != NULL);
    assert(strstr(response.error_message, "must not be replayed") != NULL);
    /* The effect is not reported as successful or as "nothing ran". */
    assert(strstr(response.error_message, "recorded") == NULL);

    {
        claw_automation_core_outcome_t core = outcome_from_response(&response, true);
        claw_automation_retry_state_t canceled = retry_state(core, true);
        claw_automation_retry_state_t transient = retry_state(core, false);

        assert(claw_automation_retry_decide(&canceled) ==
               CLAW_AUTOMATION_RETRY_DENIED_CANCELLED);
        assert(claw_automation_retry_decide(&transient) ==
               CLAW_AUTOMATION_RETRY_DENIED_DISPATCHED);
        assert(claw_automation_attempt_outcome_classify(&core) ==
               CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNCERTAIN);
        assert(!claw_automation_attempt_outcome_may_succeed(
                   CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNCERTAIN));
    }

    /* The persisted failure note keeps the dispatched tool evidence. */
    trace = claw_core_build_context_failure_trace(response.error_message,
                                                  fixture.summary);
    assert(trace != NULL);
    assert(strstr(trace, "request cancelled after 1 capability call(s)") != NULL);
    assert(strstr(trace, "- alpha:") != NULL);
    assert(strstr(trace, "- beta:") == NULL);

    tracked_free(trace);
    claw_core_response_free(&response);
    cJSON_free(after);
    cJSON_free(before);
    fixture_free(&fixture);
    scenario_end();
    puts("PASS: cancel during tool 1 stops tool 2 and reports uncertain effects");
}

static void test_failure_after_effect_denies_replay(void)
{
    fixture_t fixture;
    claw_core_tool_round_tally_t tally;
    claw_core_response_t response = {0};
    char *error = NULL;
    esp_err_t err;

    /* Capability side effect completed, result handoff failed. */
    scenario_begin();
    s_core.call_cap = mock_call_cap;
    s_core.persist_context = mock_persist_context;
    s_cap_drop_output_at = 0;

    fixture_init(&fixture, 2);
    tally_begin(&tally);
    err = run_round(&fixture, &tally, &error);

    assert(err == ESP_ERR_INVALID_RESPONSE);
    assert(error != NULL);
    assert(strstr(error, "1 capability call(s) were dispatched") != NULL);
    assert(s_cap_calls == 1);
    assert(strcmp(s_cap_names[0], "alpha") == 0);
    assert(tally.dispatched == 1);
    assert(tally.effects_uncertain);
    assert(count_text(fixture.summary, "- alpha:") == 1);
    assert(count_text(fixture.summary, "- beta:") == 0);
    assert(s_persist_calls == 0);

    finish_failed_response(&response, &tally, error, false);
    error = NULL;
    assert(response.status == CLAW_CORE_RESPONSE_STATUS_ERROR);
    assert(response.tool_calls_dispatched == 1);
    assert(response.tool_effects_uncertain);
    /* Not a cancellation: the truthful transport-style error is preserved. */
    assert(strstr(response.error_message, "were dispatched") != NULL);

    {
        claw_automation_core_outcome_t core = outcome_from_response(&response, true);
        claw_automation_retry_state_t state = retry_state(core, false);

        assert(claw_automation_attempt_outcome_classify(&core) ==
               CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNCERTAIN);
        assert(claw_automation_retry_decide(&state) ==
               CLAW_AUTOMATION_RETRY_DENIED_DISPATCHED);
        /* A caller that only retries when the policy allows it performs no
         * second dispatch of the effect. */
        if (claw_automation_retry_is_allowed(&state)) {
            run_round(&fixture, &tally, &error);
        }
        assert(s_cap_calls == 1);
    }

    claw_core_response_free(&response);
    fixture_free(&fixture);
    scenario_end();

    /* Persistence failure after the result was built keeps the dispatch and
     * marks the effect uncertain instead of publishing a clean success. */
    scenario_begin();
    s_core.call_cap = mock_call_cap;
    s_core.persist_context = mock_persist_context;
    s_persist_result = ESP_FAIL;

    fixture_init(&fixture, 1);
    tally_begin(&tally);
    err = run_round(&fixture, &tally, &error);

    assert(err == ESP_OK);
    assert(error == NULL);
    assert(s_cap_calls == 1);
    assert(s_persist_calls == 1);
    assert(s_persist_record_count == 2);
    assert(s_persist_types[0] == CLAW_CORE_CONTEXT_RECORD_ASSISTANT_TOOL);
    assert(s_persist_types[1] == CLAW_CORE_CONTEXT_RECORD_TOOL_RESULT);
    assert(tally.dispatched == 1);
    assert(tally.effects_uncertain);
    assert(!tally.rounds_persisted);
    assert(!claw_core_context_persistence_complete(true, tally.rounds_persisted, true));

    {
        claw_core_response_t completed = {
            .request_id = s_request.request_id,
            .status = CLAW_CORE_RESPONSE_STATUS_OK,
        };
        claw_automation_core_outcome_t core;
        claw_automation_retry_state_t state;

        apply_tool_round_outcome(&completed, &tally,
                                 claw_core_context_persistence_complete(
                                     true, tally.rounds_persisted, true));
        core = outcome_from_response(&completed, true);
        state = retry_state(core, false);
        assert(core.context_persisted == false);
        assert(claw_automation_attempt_outcome_classify(&core) ==
               CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNCERTAIN);
        assert(claw_automation_retry_decide(&state) ==
               CLAW_AUTOMATION_RETRY_DENIED_DISPATCHED);
        assert(!claw_automation_attempt_outcome_may_succeed(
                   claw_automation_attempt_outcome_classify(&core)));
    }

    fixture_free(&fixture);
    scenario_end();
    puts("PASS: post-effect failure keeps dispatch evidence and denies replay");
}

static void test_gate_across_rounds(void)
{
    fixture_t fixture;
    claw_core_tool_round_tally_t tally;
    claw_core_response_t response = {0};
    char *error = NULL;
    char *before = NULL;
    char *after = NULL;
    esp_err_t err;

    scenario_begin();
    s_core.call_cap = mock_call_cap;
    s_core.persist_context = mock_persist_context;
    fixture_init(&fixture, 2);
    tally_begin(&tally);

    /* Round 1 completes and is persisted. */
    err = run_round(&fixture, &tally, &error);
    assert(err == ESP_OK);
    assert(error == NULL);
    assert(s_cap_calls == 2);
    assert(tally.dispatched == 2);
    assert(!tally.effects_uncertain);
    assert(tally.rounds_persisted);
    assert(count_text(fixture.summary, "- alpha:") == 1);
    assert(count_text(fixture.summary, "- beta:") == 1);

    /* The cancel arrives between rounds; the per-round gate must still hold. */
    assert(claw_core_control_cancel_request(&s_core, s_request.request_id) == ESP_OK);
    fixture_set_round(&fixture, 2);
    before = cJSON_PrintUnformatted(fixture.runtime);
    assert(before);
    err = run_round(&fixture, &tally, &error);
    after = cJSON_PrintUnformatted(fixture.runtime);
    assert(after);

    assert(err == CLAW_ENDPOINT_ERR_CANCELLED);
    assert(error != NULL);
    assert(s_cap_calls == 2);
    assert(tally.dispatched == 2);
    assert(!tally.effects_uncertain);
    assert(tally.rounds_persisted);
    assert(strcmp(before, after) == 0);
    assert(count_text(fixture.summary, "- alpha:") == 1);
    assert(count_text(fixture.summary, "- beta:") == 1);

    finish_failed_response(&response, &tally, error, true);
    error = NULL;
    assert(response.status == CLAW_CORE_RESPONSE_STATUS_ERROR);
    assert(response.tool_calls_dispatched == 2);
    assert(!response.tool_effects_uncertain);
    assert(strstr(response.error_message,
                  "request cancelled after 2 capability call(s) were dispatched") != NULL);
    assert(strstr(response.error_message, "their results were recorded") != NULL);

    {
        claw_automation_core_outcome_t core = outcome_from_response(&response, true);
        claw_automation_retry_state_t state = retry_state(core, false);

        assert(claw_automation_retry_decide(&state) ==
               CLAW_AUTOMATION_RETRY_DENIED_DISPATCHED);
        assert(claw_automation_attempt_outcome_classify(&core) ==
               CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNSAVED);
    }

    claw_core_response_free(&response);
    cJSON_free(after);
    cJSON_free(before);
    fixture_free(&fixture);
    scenario_end();
    puts("PASS: the cancel gate is checked again in every later tool round");
}

static void test_completed_response_and_bounded_delivery(void)
{
    fixture_t fixture;
    claw_core_tool_round_tally_t tally;
    claw_core_response_t response = {0};
    claw_core_llm_response_t llm_final = {.text = "final answer"};
    char *error = NULL;
    bool context_persisted;
    esp_err_t err;

    scenario_begin();
    s_core.call_cap = mock_call_cap;
    s_core.persist_context = mock_persist_context;
    fixture_init(&fixture, 2);
    tally_begin(&tally);

    /* Multiple successful tool rounds before the final text. */
    err = run_round(&fixture, &tally, &error);
    assert(err == ESP_OK && error == NULL);
    fixture_set_round(&fixture, 1);
    err = run_round(&fixture, &tally, &error);
    assert(err == ESP_OK && error == NULL);
    assert(s_cap_calls == 3);
    assert(tally.dispatched == 3);
    assert(!tally.effects_uncertain);
    assert(tally.rounds_persisted);

    context_persisted = claw_core_context_persistence_complete(
                            true, tally.rounds_persisted, true);
    assert(context_persisted);
    assert(claw_core_finish_from_plain_text(s_request.request_id,
                                            &llm_final, &response) == ESP_OK);
    response.request_id = s_request.request_id;
    response.status = CLAW_CORE_RESPONSE_STATUS_OK;
    apply_tool_round_outcome(&response, &tally, context_persisted);

    assert(response.status == CLAW_CORE_RESPONSE_STATUS_OK);
    assert(strcmp(response.text, "final answer") == 0);
    assert(response.tool_calls_dispatched == 3);
    assert(!response.tool_effects_uncertain);
    assert(response.context_persisted);
    {
        claw_automation_core_outcome_t core = outcome_from_response(&response, true);

        assert(claw_automation_attempt_outcome_classify(&core) ==
               CLAW_AUTOMATION_ATTEMPT_EFFECTS_CONFIRMED);
        assert(claw_automation_attempt_outcome_may_succeed(
                   CLAW_AUTOMATION_ATTEMPT_EFFECTS_CONFIRMED));
    }

    /* A cancel armed after completion must not rewrite the completed answer:
     * the loop calls the cancellation message only on its error path. */
    assert(claw_core_control_cancel_request(&s_core, s_request.request_id) == ESP_OK);
    assert(strcmp(response.text, "final answer") == 0);
    assert(response.tool_calls_dispatched == 3);
    assert(!response.tool_effects_uncertain);

    /* Completed response delivered through the bounded mailbox: the stored
     * entry is returned by request id and the deadline is bounded. */
    s_core.started = true;
    s_core.response_capacity = 2;
    s_core.response_items = calloc(s_core.response_capacity,
                                   sizeof(*s_core.response_items));
    s_core.response_lock = xSemaphoreCreateMutex();
    s_core.response_space = xSemaphoreCreateCounting(2, 2);
    s_core.response_ready = xEventGroupCreate();
    assert(s_core.response_items && s_core.response_lock &&
           s_core.response_space && s_core.response_ready);

    {
        claw_core_response_item_t item = {0};
        claw_core_response_t received = {0};
        claw_core_response_t missing = {0};
        TickType_t started;
        TickType_t elapsed;

        item.view = response;
        memset(&response, 0, sizeof(response));
        assert(claw_core_response_push(&s_core, &item) == ESP_OK);
        memset(&item, 0, sizeof(item));

        started = xTaskGetTickCount();
        err = claw_core_response_receive_for(&s_core, s_request.request_id,
                                             &received, 100);
        elapsed = xTaskGetTickCount() - started;
        assert(err == ESP_OK);
        assert(elapsed <= 2000);
        assert(received.request_id == s_request.request_id);
        assert(received.status == CLAW_CORE_RESPONSE_STATUS_OK);
        assert(received.text && strcmp(received.text, "final answer") == 0);
        assert(received.tool_calls_dispatched == 3);
        assert(received.context_persisted);

        /* A missing id honours the deadline instead of blocking forever. */
        started = xTaskGetTickCount();
        err = claw_core_response_receive_for(&s_core, 0xDEADu, &missing, 50);
        elapsed = xTaskGetTickCount() - started;
        assert(err == ESP_ERR_TIMEOUT);
        assert(elapsed >= 20 && elapsed <= 5000);
        assert(missing.text == NULL);

        claw_core_response_free(&received);
    }

    free(s_core.response_items);
    s_core.response_items = NULL;
    vEventGroupDelete(s_core.response_ready);
    vSemaphoreDelete(s_core.response_space);
    vSemaphoreDelete(s_core.response_lock);
    s_core.response_ready = NULL;
    s_core.response_space = NULL;
    s_core.response_lock = NULL;
    s_core.started = false;

    fixture_free(&fixture);
    scenario_end();
    puts("PASS: multi-round completion keeps outcome truth and bounded delivery");
}

static void test_inbox_append_is_not_a_cancel(void)
{
    fixture_t fixture;
    claw_core_tool_round_tally_t tally;
    char *text = NULL;
    char *error = NULL;
    esp_err_t err;

    scenario_begin();
    s_core.call_cap = mock_call_cap;
    s_core.persist_context = mock_persist_context;
    /* A message appended while a capability is running must be queued for the
     * next round, not interpreted as cancellation and not gate tool dispatch. */
    s_core.agent_loop_phase = CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL;
    text = tracked_strdup("additional instruction");
    assert(text);
    assert(queue_inbox_message_locked(&s_core, s_request.session_id, &text) == ESP_OK);
    assert(text == NULL);
    assert(s_core.run_inbox_count == 1);
    assert(!claw_core_control_cancel_requested(&s_core, s_request.request_id));

    fixture_init(&fixture, 2);
    tally_begin(&tally);
    err = run_round(&fixture, &tally, &error);
    assert(err == ESP_OK);
    assert(error == NULL);
    assert(s_cap_calls == 2);
    assert(tally.dispatched == 2);
    assert(!tally.effects_uncertain);

    /* The same append during the LLM request asks the transport to abort, but
     * it is still not a cancellation and must not block a later tool round. */
    s_core.agent_loop_phase = CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP;
    text = tracked_strdup("second instruction");
    assert(text);
    assert(queue_inbox_message_locked(&s_core, s_request.session_id, &text) == ESP_OK);
    assert(text == NULL);
    assert(s_core.inflight_abort);
    assert(s_core.inflight_abort_reason == CLAW_CORE_CONTROL_ABORT_REASON_RUN_INBOX);
    assert(!claw_core_control_cancel_requested(&s_core, s_request.request_id));
    assert(claw_core_control_take_run_inbox_http_abort(&s_core,
                                                       s_request.request_id));
    assert(!s_core.inflight_abort);

    s_core.agent_loop_phase = CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL;
    fixture_set_round(&fixture, 2);
    err = run_round(&fixture, &tally, &error);
    assert(err == ESP_OK);
    assert(error == NULL);
    assert(s_cap_calls == 4);
    assert(tally.dispatched == 4);

    xSemaphoreTake(s_core.inflight_lock, portMAX_DELAY);
    claw_core_ingress_clear_run_inbox_locked(&s_core);
    xSemaphoreGive(s_core.inflight_lock);
    assert(s_core.run_inbox_count == 0);

    fixture_free(&fixture);
    scenario_end();
    puts("PASS: an appended inbox message is not a cancellation gate");
}

static void test_helper_argument_validation(void)
{
    fixture_t fixture;
    claw_core_tool_round_tally_t tally;
    char *error = (char *)0x1;
    cJSON *object;

    scenario_begin();
    s_core.call_cap = mock_call_cap;
    fixture_init(&fixture, 1);
    tally_begin(&tally);

    object = cJSON_CreateObject();
    assert(object);
    assert(claw_core_tool_round_run(&s_core, &s_request, &fixture.response,
                                    object, fixture.summary,
                                    sizeof(fixture.summary), &tally,
                                    &error) == ESP_ERR_INVALID_ARG);
    assert(error == NULL);
    assert(tally.dispatched == 0);
    assert(s_cap_calls == 0);
    cJSON_Delete(object);

    assert(claw_core_tool_round_run(NULL, &s_request, &fixture.response,
                                    fixture.runtime, fixture.summary,
                                    sizeof(fixture.summary), &tally,
                                    NULL) == ESP_ERR_INVALID_ARG);
    assert(claw_core_tool_round_run(&s_core, NULL, &fixture.response,
                                    fixture.runtime, fixture.summary,
                                    sizeof(fixture.summary), &tally,
                                    NULL) == ESP_ERR_INVALID_ARG);
    assert(claw_core_tool_round_run(&s_core, &s_request, NULL,
                                    fixture.runtime, fixture.summary,
                                    sizeof(fixture.summary), &tally,
                                    NULL) == ESP_ERR_INVALID_ARG);
    assert(claw_core_tool_round_run(&s_core, &s_request, &fixture.response,
                                    fixture.runtime, fixture.summary,
                                    sizeof(fixture.summary), NULL,
                                    NULL) == ESP_ERR_INVALID_ARG);
    assert(s_cap_calls == 0);

    fixture_free(&fixture);
    scenario_end();
    puts("PASS: the tool-round helper rejects invalid arguments before dispatch");
}

int main(void)
{
    cJSON_Hooks hooks = {
        .malloc_fn = tracked_malloc,
        .free_fn = tracked_free,
    };

    cJSON_InitHooks(&hooks);

    test_cancel_before_first_tool();
    test_cancel_during_first_tool();
    test_failure_after_effect_denies_replay();
    test_gate_across_rounds();
    test_completed_response_and_bounded_delivery();
    test_inbox_append_is_not_a_cancel();
    test_helper_argument_validation();

    assert_empty();
    cJSON_InitHooks(NULL);
    puts("PASS: CORE-01/CORE-02 tool-loop cancellation and outcome regression complete");
    return 0;
}
