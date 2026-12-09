/* Exact production helpers are generated at test build time. cJSON is real;
 * only the capability registry/authorization/lock boundary is mocked here. */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "claw_cap.h"
#include "esp_log.h"
#include "llm/backends/claw_llm_backend_openai_compatible.h"

typedef union {
    max_align_t alignment;
    struct { size_t size; uint32_t magic; } allocation;
} allocation_header_t;

static size_t attempts, fail_at, live_bytes, live_count, peak_bytes;
static size_t watched_allocation_size, watched_allocations;

static void *tracked_malloc(size_t size)
{
    attempts++;
    if (fail_at && attempts >= fail_at) return NULL;
    allocation_header_t *header = malloc(sizeof(*header) + size);
    assert(header);
    header->allocation.size = size;
    header->allocation.magic = 0xcafe1234;
    live_bytes += size;
    live_count++;
    if (live_bytes > peak_bytes) peak_bytes = live_bytes;
    if (size == watched_allocation_size) watched_allocations++;
    return header + 1;
}

static void tracked_free(void *pointer)
{
    if (!pointer) return;
    allocation_header_t *header = (allocation_header_t *)pointer - 1;
    assert(header->allocation.magic == 0xcafe1234);
    assert(live_count > 0 && live_bytes >= header->allocation.size);
    live_bytes -= header->allocation.size;
    live_count--;
    header->allocation.magic = 0;
    free(header);
}

static void reset_events(void)
{
    attempts = fail_at = watched_allocations = 0;
    peak_bytes = live_bytes;
}

static void assert_empty(void)
{
    assert(live_count == 0 && live_bytes == 0);
}

static void *tracked_calloc(size_t count, size_t size)
{
    assert(!size || count <= SIZE_MAX / size);
    void *result = tracked_malloc(count * size);
    if (result) memset(result, 0, count * size);
    return result;
}

static char *tracked_strdup(const char *text)
{
    size_t size = strlen(text) + 1;
    char *result = tracked_malloc(size);
    if (result) memcpy(result, text, size);
    return result;
}

#define calloc tracked_calloc
#define strdup tracked_strdup
#define free tracked_free
#include "backend_init_functions.inc"
#undef calloc
#undef strdup
#undef free

static void test_backend_init_ownership(void)
{
    claw_llm_backend_config_t config = {
        .model = "test", .timeout_ms = 100, .max_tokens = 512,
        .image_max_bytes = 512 * 1024, .opencode_go = true,
    };
    claw_llm_model_profile_t profile = {0};
    claw_endpoint_handle_t endpoint = (claw_endpoint_handle_t)&config;
    for (unsigned with_reasoning = 0; with_reasoning < 2; with_reasoning++) {
        config.reasoning_effort = with_reasoning ? "low" : NULL;
        void *context = NULL;
        char *error = NULL;
        reset_events();
        assert(openai_compatible_init(&config, &profile, endpoint, &context, &error) == ESP_OK);
        size_t allocations = attempts;
        openai_compatible_backend_ctx_t *ctx = context;
        assert(ctx && !error && ctx->endpoint == endpoint);
        assert(ctx->model != config.model && !strcmp(ctx->model, config.model));
        if (with_reasoning) {
            assert(ctx->reasoning_effort != config.reasoning_effort &&
                   !strcmp(ctx->reasoning_effort, config.reasoning_effort));
        } else {
            assert(!ctx->reasoning_effort);
        }
        assert(ctx->timeout_ms == config.timeout_ms && ctx->max_tokens == config.max_tokens &&
               ctx->image_max_bytes == config.image_max_bytes && ctx->opencode_go == config.opencode_go);
        openai_compatible_deinit(context);
        assert_empty();
        for (size_t failure = 1; failure <= allocations; failure++) {
            context = NULL;
            reset_events();
            fail_at = failure;
            assert(openai_compatible_init(&config, &profile, endpoint, &context, &error) == ESP_ERR_NO_MEM);
            assert(!context);
            fail_at = 0;
            tracked_free(error);
            error = NULL;
            if (live_count || live_bytes) {
                fprintf(stderr, "Backend init reasoning=%u allocation=%zu: live=%zu bytes=%zu\n",
                        with_reasoning, failure, live_count, live_bytes);
            }
            assert_empty();
        }
    }
    puts("PASS: backend init configuration parity; context/model/reasoning OOM cleanup is balanced");
}

#include "context_functions.inc"

typedef struct {
    claw_cap_descriptor_t descriptor;
    bool allowed;
} claw_cap_descriptor_slot_t;

static struct {
    bool initialized;
    claw_cap_descriptor_slot_t *descriptor_slots;
    size_t descriptor_capacity;
} s_runtime;

#define CLAW_CAP_AUTH_OK 0
static const char *TAG = "host-cap";
static bool registry_locked;
static size_t authorizations;
static const claw_cap_call_context_t *expected_context;

static void claw_cap_lock(void)
{
    assert(!registry_locked);
    registry_locked = true;
}

static void claw_cap_unlock(void)
{
    assert(registry_locked);
    registry_locked = false;
}

static int claw_cap_authorize_llm_tool_locked(const claw_cap_descriptor_slot_t *slot,
                                             const claw_cap_call_context_t *context)
{
    assert(registry_locked && context == expected_context);
    authorizations++;
    return slot->allowed ? CLAW_CAP_AUTH_OK : 1;
}

#include "cap_functions.inc"

typedef esp_err_t (*append_fn)(cJSON *, const char *);

static void check_context_transfer(append_fn append)
{
    const char *source = "[{\"role\":\"user\",\"content\":\"Рига — \\u263a\"},"
        "{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"call_1\",\"function\":{"
        "\"name\":\"alpha\",\"arguments\":\"{\\\"x\\\":1}\"}}]},"
        "{\"role\":\"tool\",\"content\":\"done\",\"tool_call_id\":\"call_1\"}]";
    char *source_copy = strdup(source);
    assert(source_copy);
    reset_events();
    cJSON *expected = cJSON_Parse(source);
    assert(expected);
    size_t parse_allocations = attempts;
    cJSON_Delete(expected);
    assert_empty();

    cJSON *destination = cJSON_Parse("[{\"role\":\"system\",\"content\":\"keep\"}]");
    assert(destination);
    reset_events();
    assert(append(destination, source_copy) == ESP_OK);
    /* A transfer needs only the parser's allocations, no duplicate tree. */
    assert(attempts == parse_allocations);
    assert(!strcmp(source, source_copy));
    expected = cJSON_Parse(source);
    assert(cJSON_GetArraySize(destination) == 4);
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(
        cJSON_GetArrayItem(destination, 0), "content")), "keep"));
    for (int i = 0; i < 3; i++) {
        assert(cJSON_Compare(cJSON_GetArrayItem(destination, i + 1),
                             cJSON_GetArrayItem(expected, i), true));
    }
    cJSON_Delete(expected);
    cJSON_Delete(destination);
    assert_empty();

    for (size_t failure = 1; failure <= parse_allocations; failure++) {
        destination = cJSON_Parse("[\"existing\"]");
        assert(destination);
        size_t before_bytes = live_bytes, before_count = live_count;
        reset_events();
        fail_at = failure;
        assert(append(destination, source_copy) == ESP_FAIL);
        fail_at = 0;
        assert(cJSON_GetArraySize(destination) == 1);
        assert(live_bytes == before_bytes && live_count == before_count);
        assert(!strcmp(source, source_copy));
        cJSON_Delete(destination);
        assert_empty();
    }
    destination = cJSON_CreateArray();
    assert(append(destination, "[]") == ESP_OK);
    assert(append(destination, "{}") == ESP_FAIL);
    assert(append(destination, "[unterminated") == ESP_FAIL);
    assert(append(destination, "") == ESP_ERR_INVALID_ARG);
    assert(append(destination, NULL) == ESP_ERR_INVALID_ARG);
    assert(append(NULL, source) == ESP_ERR_INVALID_ARG);
    assert(cJSON_GetArraySize(destination) == 0);
    cJSON_Delete(destination);
    free(source_copy);
    assert_empty();
}

static const char schema_json[] =
    "{\"type\":\"object\",\"properties\":{\"query\":{\"type\":\"string\"}},"
    "\"required\":[\"query\"],\"additionalProperties\":false}";

static void test_tool_wrapper(void)
{
    claw_cap_descriptor_slot_t slots[] = {
        {.descriptor = {.name = "alpha", .description = "Résumé 🔎", .input_schema_json = schema_json}, .allowed = true},
        {.descriptor = {.name = "hidden", .description = "must not appear", .input_schema_json = schema_json}},
        {.descriptor = {.name = "beta"}, .allowed = true},
    };
    claw_cap_call_context_t context = {.session_id = "test-session", .caller = CLAW_CAP_CALLER_ROOT_AGENT};
    expected_context = &context;
    s_runtime.initialized = true;
    s_runtime.descriptor_slots = slots;
    s_runtime.descriptor_capacity = sizeof(slots) / sizeof(slots[0]);

    for (unsigned wrapped = 0; wrapped < 2; wrapped++) {
        reset_events();
        authorizations = 0;
        char *result = claw_cap_build_llm_tools_json(&context, wrapped != 0);
        assert(result && !registry_locked && authorizations == 3);
        size_t allocations = attempts;
        cJSON *output = cJSON_Parse(result);
        cJSON *schema = cJSON_Parse(schema_json);
        assert(output && schema && cJSON_GetArraySize(output) == 2);
        for (int i = 0; i < 2; i++) {
            cJSON *tool = cJSON_GetArrayItem(output, i);
            if (wrapped) {
                assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(tool, "type")), "function"));
                tool = cJSON_GetObjectItem(tool, "function");
            }
            assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(tool, "name")), i ? "beta" : "alpha"));
            assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(tool, "description")), i ? "" : "Résumé 🔎"));
            cJSON *parameters = cJSON_GetObjectItem(tool, wrapped ? "parameters" : "input_schema");
            assert(cJSON_IsObject(parameters));
            if (i == 0) assert(cJSON_Compare(parameters, schema, true));
            else {
                assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(parameters, "type")), "object"));
                assert(cJSON_IsObject(cJSON_GetObjectItem(parameters, "properties")));
            }
        }
        cJSON_Delete(schema);
        cJSON_Delete(output);
        cJSON_free(result);
        assert_empty();
        for (size_t failure = 1; failure <= allocations; failure++) {
            reset_events();
            fail_at = failure;
            result = claw_cap_build_llm_tools_json(&context, wrapped != 0);
            fail_at = 0;
            assert(!result && !registry_locked);
            assert_empty();
            assert(slots[0].descriptor.input_schema_json == schema_json);
        }
        printf("PASS: %s tools: schema equivalence, authorization and %zu allocation-failure positions\n",
               wrapped ? "wrapped" : "raw", allocations);
    }

    /* A large schema string must be allocated once while parsing, not copied
     * again when the protocol wrapper adopts the same input_schema subtree. */
    char long_schema[1200];
    const char *prefix = "{\"type\":\"object\",\"description\":\"";
    size_t offset = strlen(prefix);
    memcpy(long_schema, prefix, offset);
    memset(long_schema + offset, 's', 1024);
    strcpy(long_schema + offset + 1024, "\"}");
    slots[0].descriptor.input_schema_json = long_schema;
    watched_allocation_size = 1025;
    reset_events();
    cJSON *parsed_schema = cJSON_Parse(long_schema);
    assert(parsed_schema);
    size_t parser_string_allocations = watched_allocations;
    cJSON_Delete(parsed_schema);
    assert_empty();
    reset_events();
    char *result = claw_cap_build_llm_tools_json(&context, true);
    assert(result && watched_allocations == parser_string_allocations);
    cJSON_free(result);
    assert_empty();
    watched_allocation_size = 0;

    /* Preserve the existing malformed-schema fallback and empty registry. */
    slots[0].descriptor.input_schema_json = "malformed";
    result = claw_cap_build_llm_tools_json(&context, true);
    assert(result);
    cJSON *output = cJSON_Parse(result);
    cJSON *parameters = cJSON_GetObjectItem(cJSON_GetObjectItem(cJSON_GetArrayItem(output, 0), "function"), "parameters");
    assert(cJSON_IsObject(parameters) && !parameters->child);
    cJSON_Delete(output);
    cJSON_free(result);
    s_runtime.descriptor_capacity = 0;
    result = claw_cap_build_llm_tools_json(&context, true);
    assert(result && !strcmp(result, "[]"));
    cJSON_free(result);
    s_runtime.initialized = false;
    assert(!claw_cap_build_llm_tools_json(&context, true));
    assert_empty();
    puts("PASS: schema has one owner; malformed-schema fallback and empty registry unchanged");
}

int main(void)
{
    cJSON_Hooks hooks = {.malloc_fn = tracked_malloc, .free_fn = tracked_free};
    cJSON_InitHooks(&hooks);
    check_context_transfer(append_message_array_json);
    check_context_transfer(append_tool_array_json);
    puts("PASS: context messages/tools move without deep copies; input caches and OOM cleanup intact");
    test_tool_wrapper();
    test_backend_init_ownership();
    assert_empty();
    cJSON_InitHooks(NULL);
    return 0;
}
