/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"
#include "http_server_runtime_diag.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "app_claw.h"
#include "claw_core.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "http_server_llm_test_image.h"
#include "http_server_llm_test_support.h"
#include "llm/claw_llm_runtime.h"

#define LLM_TEST_TASK_STACK_SIZE        8192
#define LLM_TEST_TASK_PRIORITY          4
#define LLM_TEST_MESSAGE_MAX            201 /* schema: at most 200 characters */
#define LLM_TEST_CHECK_MAX              16
#define LLM_TEST_PROVIDER_MAX           24
#define LLM_TEST_MODEL_MAX              64
#define LLM_TEST_ID_TEXT_MAX            16
#define LLM_TEST_MAX_REQUESTS           2
#define LLM_TEST_DEFAULT_TIMEOUT_MS     (120 * 1000)
#define LLM_TEST_TIMEOUT_MARGIN_MS      (15 * 1000)
#define LLM_TEST_MAX_TIMEOUT_MS         (15 * 60 * 1000)
#define LLM_TEST_DEFAULT_IMAGE_MAX_BYTES (512 * 1024)

static const char *TAG = "llm_test";

typedef enum {
    LLM_TEST_CONNECTION = 0,
    LLM_TEST_TOOLS,
    LLM_TEST_VISION,
} llm_test_kind_t;

typedef enum {
    LLM_TEST_STATUS_QUEUED = 0,
    LLM_TEST_STATUS_RUNNING,
    LLM_TEST_STATUS_COMPLETED,
    LLM_TEST_STATUS_CANCELLED,
    LLM_TEST_STATUS_TIMEOUT,
    LLM_TEST_STATUS_ERROR,
} llm_test_status_t;

typedef enum {
    LLM_TEST_STAGE_SKIPPED = 0,
    LLM_TEST_STAGE_PASSED,
    LLM_TEST_STAGE_FAILED,
} llm_test_stage_status_t;

typedef enum {
    LLM_TEST_STAGE_TRANSPORT = 0,
    LLM_TEST_STAGE_AUTHENTICATION,
    LLM_TEST_STAGE_API,
    LLM_TEST_STAGE_MODEL_RESPONSE,
    LLM_TEST_STAGE_COUNT,
} llm_test_stage_t;

/** Scalar-only result. It is copied into the shared slot and never owns memory. */
typedef struct {
    uint32_t id;
    llm_test_status_t status;
    bool ok;
    bool has_usage;
    bool has_cost;
    char check[LLM_TEST_CHECK_MAX];
    char message[LLM_TEST_MESSAGE_MAX];
    char provider_identity[LLM_TEST_PROVIDER_MAX];
    char model[LLM_TEST_MODEL_MAX];
    llm_test_stage_status_t stages[LLM_TEST_STAGE_COUNT];
    uint32_t duration_ms;
    uint32_t prompt_tokens;
    uint32_t completion_tokens;
    uint32_t reasoning_tokens;
    uint64_t total_tokens;
    uint32_t psram_free_before;
    uint32_t psram_free_after;
    uint32_t psram_largest_after;
    double cost_usd;
} llm_test_snapshot_t;

typedef struct {
    uint32_t id;
    llm_test_kind_t kind;
    app_config_t config;
    claw_llm_runtime_config_t runtime_config;
    llm_test_snapshot_t *snapshot;
    claw_llm_runtime_t *runtime;
    claw_llm_response_t *response;
    claw_llm_response_t *followup_response;
    cJSON *messages;
    char *media_text;
    char *error_message;
    uint8_t *image_bytes;
    size_t image_byte_count;
    http_server_llm_test_color_t stripe_colors[HTTP_SERVER_LLM_TEST_STRIPE_COUNT];
    TimerHandle_t timeout_timer;
    llm_test_stage_status_t stages[LLM_TEST_STAGE_COUNT];
    char message[LLM_TEST_MESSAGE_MAX];
    char sanitized[LLM_TEST_MESSAGE_MAX];
    char provider_identity[LLM_TEST_PROVIDER_MAX];
    uint32_t timeout_ms;
    uint32_t request_count;
    int64_t started_us;
    int64_t deadline_us;
    uint32_t psram_before;
    bool completed;
    bool ok;
    /* The provider itself timed out (per-call ESP_ERR_TIMEOUT), as opposed to
     * the whole-job budget expiring: both are reported as "timeout". */
    bool provider_timeout;
    bool has_usage;
    bool has_cost;
    uint32_t prompt_tokens;
    uint32_t completion_tokens;
    uint32_t reasoning_tokens;
    uint64_t total_tokens;
    double cost_usd;
    volatile bool abort_flag;
    volatile bool cancel_requested;
    volatile bool timed_out;
} llm_test_job_t;

static const char LLM_TEST_CONNECTION_MARKER[] = "ESP-CLAW-CONNECTION-OK";
static const char LLM_TEST_TOOL_MARKER[] = "ESP-CLAW-TOOL-OK";
static const char *const LLM_TEST_AUTH_MARKERS[] = {
    "401", "403", "credential", "unauthorized", "forbidden",
    "authentication", "verification failed", "api key", "invalid key",
};

static const char *const LLM_TEST_API_MARKERS[] = {
    "parse", "json", "missing message", "not assistant", "empty text",
    "does not support", "tool call", "backend", "unsupported", "response",
};

static SemaphoreHandle_t s_test_lock;
static uint32_t s_next_test_id;
static llm_test_snapshot_t s_test_snapshot;
static llm_test_job_t *s_active_job;

static const char *test_kind_name(llm_test_kind_t kind)
{
    switch (kind) {
    case LLM_TEST_TOOLS:
        return "tools";
    case LLM_TEST_VISION:
        return "vision";
    case LLM_TEST_CONNECTION:
    default:
        return "connection";
    }
}

static const char *test_status_name(llm_test_status_t status)
{
    switch (status) {
    case LLM_TEST_STATUS_RUNNING:
        return "running";
    case LLM_TEST_STATUS_COMPLETED:
        return "completed";
    case LLM_TEST_STATUS_CANCELLED:
        return "cancelled";
    case LLM_TEST_STATUS_TIMEOUT:
        return "timeout";
    case LLM_TEST_STATUS_ERROR:
        return "error";
    case LLM_TEST_STATUS_QUEUED:
    default:
        return "queued";
    }
}

static bool test_status_is_done(llm_test_status_t status)
{
    return status != LLM_TEST_STATUS_QUEUED && status != LLM_TEST_STATUS_RUNNING;
}

static const char *stage_name(llm_test_stage_t stage)
{
    switch (stage) {
    case LLM_TEST_STAGE_TRANSPORT:
        return "transport";
    case LLM_TEST_STAGE_AUTHENTICATION:
        return "authentication";
    case LLM_TEST_STAGE_API:
        return "api";
    case LLM_TEST_STAGE_MODEL_RESPONSE:
    default:
        return "model_response";
    }
}

static const char *stage_status_name(llm_test_stage_status_t status)
{
    switch (status) {
    case LLM_TEST_STAGE_PASSED:
        return "passed";
    case LLM_TEST_STAGE_FAILED:
        return "failed";
    case LLM_TEST_STAGE_SKIPPED:
    default:
        return "skipped";
    }
}

static uint32_t size_to_u32(size_t value)
{
    return value > UINT32_MAX ? UINT32_MAX : (uint32_t)value;
}

static uint32_t elapsed_us_to_ms(int64_t elapsed_us)
{
    if (elapsed_us <= 0) {
        return 0;
    }
    if (elapsed_us / 1000 > UINT32_MAX) {
        return UINT32_MAX;
    }
    return (uint32_t)(elapsed_us / 1000);
}

static bool parse_bool(const char *value)
{
    return value && (strcmp(value, "true") == 0 || strcmp(value, "1") == 0);
}

static uint32_t parse_u32(const char *value)
{
    char *end = NULL;
    unsigned long parsed;

    if (!value || !value[0]) {
        return 0;
    }
    parsed = strtoul(value, &end, 10);
    return end && *end == '\0' && parsed <= UINT32_MAX ? (uint32_t)parsed : 0;
}

static esp_err_t merge_config_string(cJSON *json,
                                     const char *key,
                                     char *destination,
                                     size_t destination_size,
                                     bool keep_masked)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(json, key);

    if (!item) {
        return ESP_OK;
    }
    if (!cJSON_IsString(item) || !item->valuestring) {
        return ESP_ERR_INVALID_ARG;
    }
    if (keep_masked && strchr(item->valuestring, '*')) {
        return ESP_OK;
    }
    if (strlen(item->valuestring) >= destination_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    strlcpy(destination, item->valuestring, destination_size);
    return ESP_OK;
}

static esp_err_t merge_llm_config(cJSON *json, app_config_t *config)
{
#define MERGE_FIELD(field, secret) \
    do { \
        esp_err_t merge_err = merge_config_string(json, #field, config->field, \
                                                  sizeof(config->field), (secret)); \
        if (merge_err != ESP_OK) { \
            return merge_err; \
        } \
    } while (0)
    MERGE_FIELD(llm_api_key, true);
    MERGE_FIELD(llm_backend_type, false);
    MERGE_FIELD(llm_endpoint_provider, false);
    MERGE_FIELD(llm_model, false);
    MERGE_FIELD(llm_base_url, false);
    MERGE_FIELD(llm_auth_type, false);
    MERGE_FIELD(llm_max_tokens_field, false);
    MERGE_FIELD(llm_reasoning_effort, false);
    MERGE_FIELD(llm_timeout_ms, false);
    MERGE_FIELD(llm_max_tokens, false);
    MERGE_FIELD(llm_default_image_max_bytes, false);
    MERGE_FIELD(llm_supports_tools, false);
    MERGE_FIELD(llm_supports_vision, false);
    MERGE_FIELD(llm_image_remote_url_only, false);
#undef MERGE_FIELD
    return ESP_OK;
}

static claw_llm_runtime_config_t runtime_config_from_app(const app_config_t *config)
{
    return (claw_llm_runtime_config_t) {
        .api_key = config->llm_api_key,
        .backend_type = config->llm_backend_type,
        .endpoint_provider = config->llm_endpoint_provider,
        .model = config->llm_model,
        .base_url = config->llm_base_url,
        .auth_type = config->llm_auth_type,
        .max_tokens_field = config->llm_max_tokens_field,
        .reasoning_effort = config->llm_reasoning_effort,
        .timeout_ms = parse_u32(config->llm_timeout_ms),
        .max_tokens = parse_u32(config->llm_max_tokens),
        .image_max_bytes = parse_u32(config->llm_default_image_max_bytes),
        .supports_tools = parse_bool(config->llm_supports_tools),
        .supports_vision = parse_bool(config->llm_supports_vision),
        .image_remote_url_only = parse_bool(config->llm_image_remote_url_only),
    };
}

static uint32_t resolve_request_timeout_ms(const claw_llm_runtime_config_t *config)
{
    uint32_t timeout = config->timeout_ms ? config->timeout_ms : LLM_TEST_DEFAULT_TIMEOUT_MS;

    return timeout > LLM_TEST_MAX_TIMEOUT_MS ? LLM_TEST_MAX_TIMEOUT_MS : timeout;
}

/** Requests one diagnostic check has to perform: a tool round trip needs two
 *  sequential completions (call + final answer), everything else one. */
static uint32_t resolve_check_request_count(llm_test_kind_t kind)
{
    return kind == LLM_TEST_TOOLS ? 2U : 1U;
}

/** Whole-job budget = per-call timeout x expected calls + margin, capped. */
static uint32_t resolve_job_budget_ms(uint32_t request_timeout_ms, llm_test_kind_t kind)
{
    uint64_t budget = (uint64_t)request_timeout_ms * resolve_check_request_count(kind) +
                      LLM_TEST_TIMEOUT_MARGIN_MS;

    return budget > LLM_TEST_MAX_TIMEOUT_MS ? LLM_TEST_MAX_TIMEOUT_MS : (uint32_t)budget;
}

/* Must agree with the status API's provider identity so verified capabilities
 * are attributed to the same provider. */
static bool url_host_and_path(const char *url,
                              char *host,
                              size_t host_size,
                              const char **out_path)
{
    const char *start = url;
    const char *scheme;
    const char *host_end;
    size_t host_len;

    if (!url || !url[0] || !host || host_size == 0 || !out_path) {
        return false;
    }
    scheme = strstr(url, "://");
    if (scheme) {
        start = scheme + 3;
    }
    while (*start == '/') {
        start++;
    }
    host_end = start;
    while (*host_end && *host_end != '/' && *host_end != '?' && *host_end != '#' &&
            *host_end != ':') {
        host_end++;
    }
    host_len = (size_t)(host_end - start);
    if (host_len == 0 || host_len >= host_size) {
        return false;
    }
    memcpy(host, start, host_len);
    host[host_len] = '\0';
    *out_path = *host_end == '/' ? host_end : "";
    return true;
}

static const char *provider_identity_from_config(const app_config_t *config)
{
    char host[64];
    const char *path = "";

    if (!config->llm_base_url[0]) {
        return "unknown";
    }
    if (config->llm_endpoint_provider[0] &&
            strcasecmp(config->llm_endpoint_provider, CLAW_ENDPOINT_PROVIDER_STATIC) != 0) {
        return "custom";
    }
    if (!url_host_and_path(config->llm_base_url, host, sizeof(host), &path)) {
        return "custom";
    }
    if (strcasecmp(host, "opencode.ai") == 0 && strstr(path, "/inference/go") != NULL) {
        return "opencode_go";
    }
    if (strcasecmp(host, "openrouter.ai") == 0) {
        return "openrouter";
    }
    if (strcasecmp(host, "api.openai.com") == 0) {
        return "openai";
    }
    return "custom";
}

static void set_message(llm_test_job_t *job, const char *format, ...)
{
    va_list args;

    va_start(args, format);
    vsnprintf(job->message, sizeof(job->message), format, args);
    va_end(args);
    job->message[sizeof(job->message) - 1] = '\0';
}

static void mark_error(llm_test_job_t *job, llm_test_stage_t stage, const char *message)
{
    job->completed = false;
    job->ok = false;
    job->stages[stage] = LLM_TEST_STAGE_FAILED;
    if (message && message[0]) {
        set_message(job, "%s", message);
    } else {
        set_message(job, "The diagnostic could not be completed.");
    }
}

static void mark_validation_failure(llm_test_job_t *job,
                                    llm_test_stage_t stage,
                                    const char *message)
{
    job->completed = true;
    job->ok = false;
    job->stages[stage] = LLM_TEST_STAGE_FAILED;
    set_message(job, "%s", message && message[0] ? message : "The model answer was not valid.");
}

static llm_test_stage_t classify_error_stage(esp_err_t err, const char *message)
{
    if (err == CLAW_ENDPOINT_ERR_CREDENTIAL_REJECTED) {
        return LLM_TEST_STAGE_AUTHENTICATION;
    }
    if (err == ESP_ERR_INVALID_ARG || err == ESP_ERR_NOT_SUPPORTED ||
            err == ESP_ERR_INVALID_SIZE || err == ESP_ERR_NO_MEM) {
        return LLM_TEST_STAGE_API;
    }
    if (http_server_llm_test_message_contains_any(message,
                             LLM_TEST_AUTH_MARKERS,
                             sizeof(LLM_TEST_AUTH_MARKERS) / sizeof(LLM_TEST_AUTH_MARKERS[0]))) {
        return LLM_TEST_STAGE_AUTHENTICATION;
    }
    if (http_server_llm_test_message_contains_any(message,
                             LLM_TEST_API_MARKERS,
                             sizeof(LLM_TEST_API_MARKERS) / sizeof(LLM_TEST_API_MARKERS[0]))) {
        return LLM_TEST_STAGE_API;
    }
    return LLM_TEST_STAGE_TRANSPORT;
}

static void mark_request_error(llm_test_job_t *job, esp_err_t err, const char *prefix)
{
    llm_test_stage_t stage;

    sanitize_error_message(&job->config, job->error_message, job->sanitized, sizeof(job->sanitized));
    stage = classify_error_stage(err, job->sanitized);
    job->completed = false;
    job->ok = false;
    job->provider_timeout = err == ESP_ERR_TIMEOUT ||
                            (job->sanitized[0] && strstr(job->sanitized, "TIMEOUT") != NULL);
    job->stages[stage] = LLM_TEST_STAGE_FAILED;
    if (job->sanitized[0]) {
        set_message(job, "%s: %s", prefix, job->sanitized);
    } else {
        set_message(job, "%s.", prefix);
    }
}

static void accumulate_usage(llm_test_job_t *job, const claw_llm_response_t *response)
{
    if (!response || !response->has_usage) {
        return;
    }
    job->has_usage = true;
    job->prompt_tokens += response->prompt_tokens;
    job->completion_tokens += response->completion_tokens;
    job->reasoning_tokens += response->reasoning_tokens;
    job->total_tokens += response->total_tokens;
    if (response->cost_available) {
        job->has_cost = true;
        job->cost_usd += response->cost_usd;
    }
}

static bool allow_request(llm_test_job_t *job)
{
    if (esp_timer_get_time() >= job->deadline_us) {
        job->timed_out = true;
        job->abort_flag = true;
        return false;
    }
    if (job->request_count >= LLM_TEST_MAX_REQUESTS) {
        mark_error(job, LLM_TEST_STAGE_API, "The diagnostic request budget was exhausted.");
        return false;
    }
    job->request_count++;
    return true;
}

static void timeout_timer_cb(TimerHandle_t timer)
{
    llm_test_job_t *job = (llm_test_job_t *)pvTimerGetTimerID(timer);

    if (!job) {
        return;
    }
    job->timed_out = true;
    job->abort_flag = true;
}

static void start_timeout_timer(llm_test_job_t *job)
{
    uint32_t budget_ms = resolve_job_budget_ms(job->timeout_ms, job->kind);

    job->timeout_timer = xTimerCreate("llm_test_to",
                                      pdMS_TO_TICKS(budget_ms),
                                      pdFALSE,
                                      job,
                                      timeout_timer_cb);
    if (!job->timeout_timer) {
        return;
    }
    if (xTimerStart(job->timeout_timer, 0) != pdPASS) {
        xTimerDelete(job->timeout_timer, portMAX_DELAY);
        job->timeout_timer = NULL;
    }
}

static void stop_timeout_timer(llm_test_job_t *job)
{
    if (!job->timeout_timer) {
        return;
    }
    /* Blocks until the timer command is processed, so the callback cannot
     * touch the job after this point. */
    xTimerStop(job->timeout_timer, portMAX_DELAY);
    xTimerDelete(job->timeout_timer, portMAX_DELAY);
    job->timeout_timer = NULL;
}

static void run_connection_check(llm_test_job_t *job)
{
    claw_llm_chat_request_t request = {0};
    esp_err_t err;

    if (http_server_llm_test_make_user_messages(HTTP_SERVER_LLM_TEST_CONNECTION_PROMPT,
                                                &job->messages) != ESP_OK) {
        mark_error(job, LLM_TEST_STAGE_API, "Not enough memory to build the test prompt.");
        return;
    }
    if (!allow_request(job)) {
        return;
    }
    request.system_prompt = HTTP_SERVER_LLM_TEST_SYSTEM_PROMPT;
    request.messages = job->messages;
    request.session_id = "esp-claw-test-connection";
    request.abort_flag = &job->abort_flag;
    request.scope = CLAW_LLM_SCOPE_DIAGNOSTIC;

    err = claw_llm_runtime_chat(job->runtime, &request, job->response, &job->error_message);
    if (err != ESP_OK) {
        mark_request_error(job, err, "The LLM request failed");
        return;
    }
    job->stages[LLM_TEST_STAGE_AUTHENTICATION] = LLM_TEST_STAGE_PASSED;
    job->stages[LLM_TEST_STAGE_API] = LLM_TEST_STAGE_PASSED;
    accumulate_usage(job, job->response);

    if (job->response->incomplete) {
        mark_validation_failure(job, LLM_TEST_STAGE_MODEL_RESPONSE,
                                "The model answer was truncated before the marker.");
        return;
    }
    if (!http_server_llm_test_text_contains_marker(job->response->text, LLM_TEST_CONNECTION_MARKER)) {
        mark_validation_failure(job, LLM_TEST_STAGE_MODEL_RESPONSE,
                                "The model did not return the expected connection marker.");
        return;
    }
    job->stages[LLM_TEST_STAGE_MODEL_RESPONSE] = LLM_TEST_STAGE_PASSED;
    job->completed = true;
    job->ok = true;
    set_message(job, "The connection test passed.");
}

static void run_tools_check(llm_test_job_t *job)
{
    claw_llm_chat_request_t request = {0};
    const claw_llm_tool_call_t *call = NULL;
    esp_err_t err;

    if (!job->runtime_config.supports_tools) {
        mark_error(job, LLM_TEST_STAGE_API, "Tool calling is disabled in the LLM configuration.");
        return;
    }
    if (http_server_llm_test_make_user_messages(HTTP_SERVER_LLM_TEST_TOOLS_PROMPT,
                                                &job->messages) != ESP_OK) {
        mark_error(job, LLM_TEST_STAGE_API, "Not enough memory to build the test prompt.");
        return;
    }
    if (!allow_request(job)) {
        return;
    }
    request.system_prompt = HTTP_SERVER_LLM_TEST_SYSTEM_PROMPT;
    request.messages = job->messages;
    request.tools_json = HTTP_SERVER_LLM_TEST_TOOLS_JSON;
    request.session_id = "esp-claw-test-tools";
    request.abort_flag = &job->abort_flag;
    request.scope = CLAW_LLM_SCOPE_DIAGNOSTIC;

    err = claw_llm_runtime_chat(job->runtime, &request, job->response, &job->error_message);
    if (err != ESP_OK) {
        mark_request_error(job, err, "The first tool request failed");
        return;
    }
    job->stages[LLM_TEST_STAGE_AUTHENTICATION] = LLM_TEST_STAGE_PASSED;
    job->stages[LLM_TEST_STAGE_API] = LLM_TEST_STAGE_PASSED;
    accumulate_usage(job, job->response);
    {
        const char *reason = http_server_llm_test_validate_tool_call(job->response, &call);

        if (reason) {
            mark_validation_failure(job, LLM_TEST_STAGE_MODEL_RESPONSE, reason);
            return;
        }
    }

    if (!allow_request(job)) {
        return;
    }
    job->followup_response = calloc(1, sizeof(*job->followup_response));
    if (!job->followup_response) {
        mark_error(job, LLM_TEST_STAGE_API, "Not enough memory to run the tool round trip.");
        return;
    }
    {
        cJSON *followup =
            http_server_llm_test_build_tool_followup_messages(job->response, call);

        cJSON_Delete(job->messages);
        job->messages = followup;
    }
    if (!job->messages) {
        mark_error(job, LLM_TEST_STAGE_API, "Not enough memory to build the tool follow-up.");
        return;
    }
    request.tools_json = NULL;
    request.messages = job->messages;
    err = claw_llm_runtime_chat(job->runtime, &request, job->followup_response, &job->error_message);
    if (err != ESP_OK) {
        mark_request_error(job, err, "The tool follow-up request failed");
        return;
    }
    job->stages[LLM_TEST_STAGE_AUTHENTICATION] = LLM_TEST_STAGE_PASSED;
    job->stages[LLM_TEST_STAGE_API] = LLM_TEST_STAGE_PASSED;
    accumulate_usage(job, job->followup_response);

    if (job->followup_response->incomplete) {
        mark_validation_failure(job, LLM_TEST_STAGE_MODEL_RESPONSE,
                                "The follow-up answer was truncated.");
        return;
    }
    if (!http_server_llm_test_text_contains_marker(job->followup_response->text, LLM_TEST_TOOL_MARKER)) {
        mark_validation_failure(job, LLM_TEST_STAGE_MODEL_RESPONSE,
                                "The model did not confirm success after the tool result.");
        return;
    }
    job->stages[LLM_TEST_STAGE_MODEL_RESPONSE] = LLM_TEST_STAGE_PASSED;
    job->completed = true;
    job->ok = true;
    set_message(job, "The tool round trip succeeded.");
}

static void run_vision_check(llm_test_job_t *job)
{
    claw_llm_media_request_t request = {0};
    claw_media_asset_t asset = {0};
    esp_err_t err;

    if (!allow_request(job)) {
        return;
    }
    asset.kind = CLAW_MEDIA_ASSET_KIND_INLINE_BYTES;
    asset.bytes = job->image_bytes;
    asset.byte_count = job->image_byte_count;
    asset.mime_type = "image/png";
    request.system_prompt = HTTP_SERVER_LLM_TEST_SYSTEM_PROMPT;
    request.user_prompt = HTTP_SERVER_LLM_TEST_VISION_PROMPT;
    request.session_id = "esp-claw-test-vision";
    request.media = &asset;
    request.media_count = 1;
    request.scope = CLAW_LLM_SCOPE_DIAGNOSTIC;

    err = claw_llm_runtime_infer_media(job->runtime, &request, &job->media_text,
                                       &job->error_message);
    if (err != ESP_OK) {
        mark_request_error(job, err, "The vision request failed");
        return;
    }
    if (!job->media_text || !job->media_text[0]) {
        mark_validation_failure(job, LLM_TEST_STAGE_API,
                                "The provider returned an empty image answer.");
        return;
    }
    job->stages[LLM_TEST_STAGE_AUTHENTICATION] = LLM_TEST_STAGE_PASSED;
    job->stages[LLM_TEST_STAGE_API] = LLM_TEST_STAGE_PASSED;
    if (!http_server_llm_test_image_answer_matches(job->media_text, job->stripe_colors)) {
        mark_validation_failure(job, LLM_TEST_STAGE_MODEL_RESPONSE,
                                "The stripe colors did not match the generated image.");
        return;
    }
    job->stages[LLM_TEST_STAGE_MODEL_RESPONSE] = LLM_TEST_STAGE_PASSED;
    job->completed = true;
    job->ok = true;
    set_message(job, "The vision test matched the generated image.");
}

static size_t image_size_limit(const llm_test_job_t *job)
{
    return job->runtime_config.image_max_bytes ? job->runtime_config.image_max_bytes
                                               : LLM_TEST_DEFAULT_IMAGE_MAX_BYTES;
}

static bool prepare_vision_image(llm_test_job_t *job)
{
    size_t limit = image_size_limit(job);
    esp_err_t err;

    if (!job->runtime_config.supports_vision) {
        mark_error(job, LLM_TEST_STAGE_API, "Vision input is disabled in the LLM configuration.");
        return false;
    }
    if (job->runtime_config.image_remote_url_only) {
        mark_error(job, LLM_TEST_STAGE_API,
                   "The configured provider only accepts remote image URLs.");
        return false;
    }
    err = http_server_llm_test_image_build(&job->image_bytes, &job->image_byte_count,
                                           job->stripe_colors);
    if (err != ESP_OK) {
        mark_error(job, LLM_TEST_STAGE_API, "Could not generate the test image.");
        return false;
    }
    if (job->image_byte_count > limit) {
        mark_error(job, LLM_TEST_STAGE_API,
                   "The generated test image exceeds the configured image limit.");
        set_message(job,
                    "The generated test image (%u bytes) exceeds the configured limit (%u bytes).",
                    (unsigned)job->image_byte_count, (unsigned)limit);
        return false;
    }
    return true;
}

static bool endpoint_settings_valid(llm_test_job_t *job)
{
    const claw_llm_runtime_config_t *config = &job->runtime_config;
    const char *auth = config->auth_type && config->auth_type[0] ?
                       config->auth_type : CLAW_ENDPOINT_AUTH_BEARER;

    if (!config->base_url || !config->base_url[0]) {
        mark_error(job, LLM_TEST_STAGE_TRANSPORT, "The LLM base URL is not configured.");
        return false;
    }
    if (strcmp(auth, CLAW_ENDPOINT_AUTH_NONE) != 0 &&
            (!config->api_key || !config->api_key[0])) {
        mark_error(job, LLM_TEST_STAGE_AUTHENTICATION,
                   "No API key is configured for the selected authentication type.");
        return false;
    }
    if (!claw_llm_runtime_endpoint_is_configured(config)) {
        mark_error(job, LLM_TEST_STAGE_TRANSPORT, "The LLM endpoint settings are invalid.");
        return false;
    }
    return true;
}

/** Releases every temporary object of the job before the result is published. */
static void release_job_resources(llm_test_job_t *job)
{
    if (job->runtime) {
        claw_llm_runtime_deinit(job->runtime);
        job->runtime = NULL;
    }
    if (job->response) {
        claw_llm_response_free(job->response);
        free(job->response);
        job->response = NULL;
    }
    if (job->followup_response) {
        claw_llm_response_free(job->followup_response);
        free(job->followup_response);
        job->followup_response = NULL;
    }
    free(job->media_text);
    job->media_text = NULL;
    free(job->error_message);
    job->error_message = NULL;
    cJSON_Delete(job->messages);
    job->messages = NULL;
    free(job->image_bytes);
    job->image_bytes = NULL;
    job->image_byte_count = 0;
}

/* ------------------------------------------------------------------------- */
/* Verified capabilities                                                      */

static portMUX_TYPE s_verified_mux = portMUX_INITIALIZER_UNLOCKED;
static http_server_llm_verified_t s_verified;

void http_server_llm_verified_note(const char *check, bool passed,
                                   const char *model, const char *provider_identity)
{
    http_server_llm_verified_t next = {0};
    bool same_target;

    if (!check || !model) return;

    taskENTER_CRITICAL(&s_verified_mux);
    same_target = s_verified.valid &&
                  strcmp(s_verified.model, model) == 0 &&
                  strcmp(s_verified.provider_identity,
                         provider_identity ? provider_identity : "unknown") == 0;
    if (same_target) {
        /* Capabilities verified against this exact model/provider are kept. */
        next = s_verified;
    } else {
        strlcpy(next.model, model, sizeof(next.model));
        strlcpy(next.provider_identity, provider_identity ? provider_identity : "unknown",
                sizeof(next.provider_identity));
    }
    next.valid = true;
    if (strcmp(check, "tools") == 0) {
        next.tools_tested = true;
        next.tools_passed = passed;
    } else if (strcmp(check, "vision") == 0) {
        next.vision_tested = true;
        next.vision_passed = passed;
    } else {
        /* Connection/api checks say nothing about tools or vision support. */
        taskEXIT_CRITICAL(&s_verified_mux);
        return;
    }
    if (passed) {
        next.verified_at_unix_seconds = time(NULL);
    }
    s_verified = next;
    taskEXIT_CRITICAL(&s_verified_mux);
}

bool http_server_llm_verified_get(http_server_llm_verified_t *out)
{
    bool valid;

    if (!out) return false;
    taskENTER_CRITICAL(&s_verified_mux);
    *out = s_verified;
    valid = s_verified.valid;
    taskEXIT_CRITICAL(&s_verified_mux);
    return valid;
}

static void finalize_snapshot(llm_test_job_t *job)
{
    llm_test_snapshot_t *snapshot = job->snapshot;
    int64_t elapsed_us = esp_timer_get_time() - job->started_us;
    bool all_stages_passed = true;
    size_t i;

    for (i = 0; i < LLM_TEST_STAGE_COUNT; i++) {
        if (job->stages[i] != LLM_TEST_STAGE_PASSED) {
            all_stages_passed = false;
            break;
        }
    }

    snapshot->id = job->id;
    snapshot->status = job->completed ? LLM_TEST_STATUS_COMPLETED
                        : (job->timed_out || job->provider_timeout)
                        ? LLM_TEST_STATUS_TIMEOUT
                        : LLM_TEST_STATUS_ERROR;
    snapshot->ok = job->completed && job->ok && all_stages_passed;
    snapshot->has_usage = job->has_usage;
    snapshot->has_cost = job->has_cost;
    strlcpy(snapshot->check, test_kind_name(job->kind), sizeof(snapshot->check));
    strlcpy(snapshot->message,
            job->message[0] ? job->message : "The diagnostic could not be completed.",
            sizeof(snapshot->message));
    strlcpy(snapshot->provider_identity, job->provider_identity,
            sizeof(snapshot->provider_identity));
    strlcpy(snapshot->model, job->config.llm_model, sizeof(snapshot->model));
    memcpy(snapshot->stages, job->stages, sizeof(snapshot->stages));
    snapshot->duration_ms = elapsed_us_to_ms(elapsed_us);
    snapshot->prompt_tokens = job->prompt_tokens;
    snapshot->completion_tokens = job->completion_tokens;
    snapshot->reasoning_tokens = job->reasoning_tokens;
    snapshot->total_tokens = job->total_tokens;
    snapshot->psram_free_before = job->psram_before;
    snapshot->psram_free_after = size_to_u32(heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    snapshot->psram_largest_after = size_to_u32(
        heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    snapshot->cost_usd = job->cost_usd;

    /* Only a completed request whose answer was actually validated may mark a
     * capability as verified for this model/provider pair. */
    if (job->completed) {
        /* A failed check is recorded too: a capability that stopped working must
         * not stay "verified" just because it once passed. */
        if (job->kind == LLM_TEST_TOOLS || job->kind == LLM_TEST_VISION) {
            http_server_llm_verified_note(test_kind_name(job->kind),
                                          snapshot->ok,
                                          job->config.llm_model,
                                          job->provider_identity);
        }
    }
}

static void execute_llm_test(llm_test_job_t *job)
{
    esp_err_t err;

    job->started_us = esp_timer_get_time();
    job->psram_before = size_to_u32(heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    job->runtime_config = runtime_config_from_app(&job->config);
    job->timeout_ms = resolve_request_timeout_ms(&job->runtime_config);
    job->runtime_config.timeout_ms = job->timeout_ms;
    if (!job->runtime_config.image_max_bytes) {
        job->runtime_config.image_max_bytes = LLM_TEST_DEFAULT_IMAGE_MAX_BYTES;
    }
    job->deadline_us = job->started_us +
                       (int64_t)resolve_job_budget_ms(job->timeout_ms, job->kind) * 1000;

    if (job->cancel_requested) {
        goto done;
    }
    start_timeout_timer(job);

    job->response = calloc(1, sizeof(*job->response));
    if (!job->response) {
        mark_error(job, LLM_TEST_STAGE_API, "Not enough memory to run the diagnostic.");
        goto done;
    }
    if (job->kind == LLM_TEST_VISION && !prepare_vision_image(job)) {
        goto done;
    }
    if (!endpoint_settings_valid(job)) {
        goto done;
    }
    err = claw_llm_runtime_init(&job->runtime, &job->runtime_config, &job->error_message);
    if (err != ESP_OK) {
        mark_request_error(job, err, "The diagnostic could not start");
        goto done;
    }
    job->stages[LLM_TEST_STAGE_TRANSPORT] = LLM_TEST_STAGE_PASSED;

    switch (job->kind) {
    case LLM_TEST_TOOLS:
        run_tools_check(job);
        break;
    case LLM_TEST_VISION:
        run_vision_check(job);
        break;
    case LLM_TEST_CONNECTION:
    default:
        run_connection_check(job);
        break;
    }

done:
    stop_timeout_timer(job);
    release_job_resources(job);
    finalize_snapshot(job);
}

static void publish_and_free_job(llm_test_job_t *job)
{
    uint32_t job_id = job->id;
    llm_test_status_t final_status;

    xSemaphoreTake(s_test_lock, portMAX_DELAY);
    if (job->cancel_requested) {
        job->snapshot->status = LLM_TEST_STATUS_CANCELLED;
        job->snapshot->ok = false;
        strlcpy(job->snapshot->message, "The diagnostic was cancelled.",
                sizeof(job->snapshot->message));
    } else if (job->timed_out) {
        job->snapshot->status = LLM_TEST_STATUS_TIMEOUT;
        job->snapshot->ok = false;
        strlcpy(job->snapshot->message, "The diagnostic exceeded its time budget.",
                sizeof(job->snapshot->message));
    }
    s_test_snapshot = *job->snapshot;
    if (s_active_job == job) {
        s_active_job = NULL;
    }
    final_status = s_test_snapshot.status;
    xSemaphoreGive(s_test_lock);

    free(job->snapshot);
    free(job);

    ESP_LOGI(TAG, "Diagnostic %u finished with status %s",
             (unsigned)job_id, test_status_name(final_status));
}

static void llm_test_worker(void *arg)
{
    llm_test_job_t *job = (llm_test_job_t *)arg;

    xSemaphoreTake(s_test_lock, portMAX_DELAY);
    if (s_active_job == job) {
        job->snapshot->status = LLM_TEST_STATUS_RUNNING;
        strlcpy(job->snapshot->message, "Diagnostic running.",
                sizeof(job->snapshot->message));
        s_test_snapshot = *job->snapshot;
    }
    xSemaphoreGive(s_test_lock);
    http_server_runtime_diag_mark(HTTP_SERVER_DIAG_STAGE_LLM_TEST_START, job->id);

    execute_llm_test(job);
    http_server_runtime_diag_mark(HTTP_SERVER_DIAG_STAGE_LLM_TEST_DONE, job->id);
    publish_and_free_job(job);
    vTaskDelete(NULL);
}

static bool agent_loop_is_busy(void)
{
    claw_core_handle_t core = app_claw_get_core();
    claw_core_diagnostics_t diagnostics = {0};

    if (!core) {
        return false;
    }
    if (claw_core_get_diagnostics(core, &diagnostics) != ESP_OK) {
        return claw_core_get_agent_loop_phase(core) != CLAW_CORE_AGENT_LOOP_PHASE_IDLE;
    }
    return diagnostics.phase != CLAW_CORE_AGENT_LOOP_PHASE_IDLE || diagnostics.queue_depth > 0;
}

static uint32_t next_test_id(void)
{
    s_next_test_id++;
    if (s_next_test_id == 0) {
        s_next_test_id++;
    }
    return s_next_test_id;
}

static esp_err_t send_json_error(httpd_req_t *req,
                                 const char *status,
                                 const char *reason,
                                 const char *message)
{
    cJSON *root = cJSON_CreateObject();

    if (!root) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(root, "error", message);
    cJSON_AddStringToObject(root, "reason", reason);
    httpd_resp_set_status(req, status);
    return http_server_send_json_response(req, root);
}

static esp_err_t send_job_id(httpd_req_t *req, uint32_t job_id)
{
    cJSON *root = cJSON_CreateObject();

    if (!root) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddNumberToObject(root, "job_id", job_id);
    return http_server_send_json_response(req, root);
}

static void free_job(llm_test_job_t *job)
{
    if (!job) {
        return;
    }
    free(job->snapshot);
    free(job);
}

static esp_err_t llm_test_post_handler(httpd_req_t *req)
{
    cJSON *root = NULL;
    cJSON *config_json;
    llm_test_job_t *job;
    llm_test_kind_t kind;
    bool kind_valid = false;
    uint32_t job_id;
    esp_err_t err;

    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    err = http_server_parse_json_body(req, &root);
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON request");
    }
    config_json = cJSON_GetObjectItemCaseSensitive(root, "config");
    kind = LLM_TEST_CONNECTION;
    {
        cJSON *check = cJSON_GetObjectItemCaseSensitive(root, "check");

        kind_valid = cJSON_IsString(check) && check->valuestring;
        if (kind_valid) {
            if (strcmp(check->valuestring, "tools") == 0) {
                kind = LLM_TEST_TOOLS;
            } else if (strcmp(check->valuestring, "vision") == 0) {
                kind = LLM_TEST_VISION;
            } else if (strcmp(check->valuestring, "connection") == 0) {
                kind = LLM_TEST_CONNECTION;
            } else {
                kind_valid = false;
            }
        }
    }
    if (!kind_valid || !cJSON_IsObject(config_json)) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                   "A test type and LLM config are required");
    }

    job = calloc(1, sizeof(*job));
    if (!job) {
        http_server_runtime_diag_note_alloc_failure(sizeof(*job), 0x4c4c4d54u); /* LLMT */
    }
    if (job) {
        job->snapshot = calloc(1, sizeof(*job->snapshot));
    }
    if (!job || !job->snapshot) {
        cJSON_Delete(root);
        free_job(job);
        return httpd_resp_send_500(req);
    }
    job->kind = kind;
    err = http_server_ctx()->services.load_config(&job->config);
    if (err == ESP_OK) {
        err = merge_llm_config(config_json, &job->config);
    }
    cJSON_Delete(root);
    if (err == ESP_ERR_INVALID_SIZE) {
        free_job(job);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                   "An LLM setting is too long");
    }
    if (err != ESP_OK || !job->config.llm_model[0] || !job->config.llm_backend_type[0]) {
        free_job(job);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                   "Could not load or validate LLM settings");
    }

    strlcpy(job->provider_identity, provider_identity_from_config(&job->config),
            sizeof(job->provider_identity));

    if (agent_loop_is_busy()) {
        free_job(job);
        return send_json_error(req, "409 Conflict", "agent_busy",
                               "The agent loop is busy. Retry when the agent is idle.");
    }

    xSemaphoreTake(s_test_lock, portMAX_DELAY);
    if (s_active_job) {
        xSemaphoreGive(s_test_lock);
        free_job(job);
        return send_json_error(req, "409 Conflict", "test_running",
                               "Another LLM diagnostic test is running.");
    }
    job->id = next_test_id();
    job->snapshot->id = job->id;
    job->snapshot->status = LLM_TEST_STATUS_QUEUED;
    strlcpy(job->snapshot->check, test_kind_name(kind), sizeof(job->snapshot->check));
    strlcpy(job->snapshot->message, "Diagnostic queued.", sizeof(job->snapshot->message));
    strlcpy(job->snapshot->provider_identity, job->provider_identity,
            sizeof(job->snapshot->provider_identity));
    strlcpy(job->snapshot->model, job->config.llm_model, sizeof(job->snapshot->model));
    job_id = job->id;
    s_test_snapshot = *job->snapshot;
    s_active_job = job;
    xSemaphoreGive(s_test_lock);

    if (xTaskCreate(llm_test_worker, "llm_test", LLM_TEST_TASK_STACK_SIZE, job,
                    LLM_TEST_TASK_PRIORITY, NULL) != pdPASS) {
        xSemaphoreTake(s_test_lock, portMAX_DELAY);
        if (s_active_job == job) {
            s_active_job = NULL;
        }
        job->snapshot->status = LLM_TEST_STATUS_ERROR;
        job->snapshot->ok = false;
        strlcpy(job->snapshot->message, "Could not start the diagnostic task.",
                sizeof(job->snapshot->message));
        s_test_snapshot = *job->snapshot;
        xSemaphoreGive(s_test_lock);
        free_job(job);
        return send_json_error(req, "500 Internal Server Error", "task_start_failed",
                               "Could not start the diagnostic task.");
    }

    return send_job_id(req, job_id);
}

static bool add_stages(cJSON *root, const llm_test_snapshot_t *snapshot)
{
    cJSON *stages = cJSON_CreateArray();
    size_t i;

    if (!stages) {
        return false;
    }
    for (i = 0; i < LLM_TEST_STAGE_COUNT; i++) {
        cJSON *stage = cJSON_CreateObject();

        if (!stage) {
            cJSON_Delete(stages);
            return false;
        }
        cJSON_AddStringToObject(stage, "id", stage_name((llm_test_stage_t)i));
        cJSON_AddStringToObject(stage, "status",
                                stage_status_name(snapshot->stages[i]));
        cJSON_AddItemToArray(stages, stage);
    }
    cJSON_AddItemToObject(root, "stages", stages);
    return true;
}

static esp_err_t send_test_snapshot(httpd_req_t *req, uint32_t requested_id)
{
    llm_test_snapshot_t *snapshot = malloc(sizeof(*snapshot));
    cJSON *root;
    bool done;

    if (!snapshot) {
        return httpd_resp_send_500(req);
    }
    xSemaphoreTake(s_test_lock, portMAX_DELAY);
    *snapshot = s_test_snapshot;
    xSemaphoreGive(s_test_lock);

    if (requested_id == 0 || snapshot->id != requested_id) {
        free(snapshot);
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "LLM test was not found");
    }

    done = test_status_is_done(snapshot->status);
    root = cJSON_CreateObject();
    if (!root) {
        free(snapshot);
        return httpd_resp_send_500(req);
    }
    cJSON_AddNumberToObject(root, "job_id", snapshot->id);
    cJSON_AddStringToObject(root, "status", test_status_name(snapshot->status));
    cJSON_AddBoolToObject(root, "done", done);
    cJSON_AddBoolToObject(root, "ok", snapshot->ok);
    http_server_json_add_string(root, "check", snapshot->check);
    http_server_json_add_string(root, "message", snapshot->message);
    if (!add_stages(root, snapshot)) {
        cJSON_Delete(root);
        free(snapshot);
        return httpd_resp_send_500(req);
    }
    http_server_json_add_string(root, "provider_identity", snapshot->provider_identity);
    http_server_json_add_string(root, "model", snapshot->model);
    if (done) {
        cJSON_AddNumberToObject(root, "duration_ms", snapshot->duration_ms);
        cJSON_AddNumberToObject(root, "psram_free_before_bytes", snapshot->psram_free_before);
        cJSON_AddNumberToObject(root, "psram_free_after_bytes", snapshot->psram_free_after);
        cJSON_AddNumberToObject(root, "psram_largest_free_block_bytes",
                                snapshot->psram_largest_after);
        if (snapshot->has_usage) {
            cJSON_AddNumberToObject(root, "prompt_tokens", snapshot->prompt_tokens);
            cJSON_AddNumberToObject(root, "completion_tokens", snapshot->completion_tokens);
            cJSON_AddNumberToObject(root, "reasoning_tokens", snapshot->reasoning_tokens);
            cJSON_AddNumberToObject(root, "total_tokens", (double)snapshot->total_tokens);
        }
        if (snapshot->has_cost) {
            cJSON_AddNumberToObject(root, "cost_usd", snapshot->cost_usd);
        }
    }
    free(snapshot);
    return http_server_send_json_response(req, root);
}

static esp_err_t read_query_id(httpd_req_t *req, uint32_t *out_id)
{
    char id_text[LLM_TEST_ID_TEXT_MAX] = {0};
    char *end = NULL;
    unsigned long value;

    if (!out_id) {
        return ESP_ERR_INVALID_ARG;
    }
    if (http_server_query_get(req, "id", id_text, sizeof(id_text)) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing test id");
        return ESP_ERR_INVALID_ARG;
    }
    value = strtoul(id_text, &end, 10);
    if (!end || *end != '\0' || value == 0 || value > UINT32_MAX) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid test id");
        return ESP_ERR_INVALID_ARG;
    }
    *out_id = (uint32_t)value;
    return ESP_OK;
}

static esp_err_t llm_test_get_handler(httpd_req_t *req)
{
    uint32_t id;

    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    if (read_query_id(req, &id) != ESP_OK) {
        return ESP_OK;
    }
    return send_test_snapshot(req, id);
}

static esp_err_t llm_test_delete_handler(httpd_req_t *req)
{
    uint32_t id;
    bool known = false;
    bool cancelled = false;
    cJSON *root;

    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    if (read_query_id(req, &id) != ESP_OK) {
        return ESP_OK;
    }

    xSemaphoreTake(s_test_lock, portMAX_DELAY);
    if (s_active_job && s_active_job->id == id) {
        s_active_job->cancel_requested = true;
        s_active_job->abort_flag = true;
        known = true;
        cancelled = true;
    } else if (s_test_snapshot.id == id) {
        known = true;
    }
    xSemaphoreGive(s_test_lock);

    if (!known) {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "LLM test was not found");
    }
    root = cJSON_CreateObject();
    if (!root) {
        return httpd_resp_send_500(req);
    }
    cJSON_AddNumberToObject(root, "job_id", id);
    cJSON_AddBoolToObject(root, "cancelled", cancelled);
    return http_server_send_json_response(req, root);
}

esp_err_t http_server_register_llm_routes(httpd_handle_t server)
{
    const httpd_uri_t handlers[] = {
        { .uri = "/api/llm/test", .method = HTTP_POST, .handler = llm_test_post_handler },
        { .uri = "/api/llm/test", .method = HTTP_GET, .handler = llm_test_get_handler },
        { .uri = "/api/llm/test", .method = HTTP_DELETE, .handler = llm_test_delete_handler },
    };

    if (!server) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_test_lock) {
        s_test_lock = xSemaphoreCreateMutex();
        if (!s_test_lock) {
            return ESP_ERR_NO_MEM;
        }
    }
    for (size_t i = 0; i < sizeof(handlers) / sizeof(handlers[0]); i++) {
        esp_err_t err = httpd_register_uri_handler(server, &handlers[i]);

        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
