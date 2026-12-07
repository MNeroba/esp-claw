/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include <stdlib.h>
#include <string.h>

#include "llm/claw_llm_runtime.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/task.h"

#define LLM_TEST_TASK_STACK_SIZE 8192

typedef enum {
    LLM_TEST_CONNECTION,
    LLM_TEST_TOOLS,
    LLM_TEST_VISION,
} llm_test_kind_t;

typedef struct {
    uint32_t id;
    bool running;
    bool done;
    bool ok;
    bool has_usage;
    bool has_cost;
    char check[16];
    char message[160];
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
    llm_test_snapshot_t result;
} llm_test_job_t;

static const char *LLM_TEST_TOOLS_JSON =
    "[{\"type\":\"function\",\"function\":{\"name\":\"esp_claw_test\","
    "\"description\":\"Return ok=true to confirm tool calling works.\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{\"ok\":{\"type\":\"boolean\"}},"
    "\"required\":[\"ok\"],\"additionalProperties\":false}}}]";

static const uint8_t LLM_TEST_PNG[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a,
    0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4,
    0x89, 0x00, 0x00, 0x00, 0x0b, 0x49, 0x44, 0x41,
    0x54, 0x78, 0x9c, 0x63, 0x60, 0x00, 0x02, 0x00,
    0x00, 0x05, 0x00, 0x01, 0xa5, 0xf6, 0x45, 0x40,
    0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44,
    0xae, 0x42, 0x60, 0x82,
};

static SemaphoreHandle_t s_test_lock;
static uint32_t s_next_test_id;
static llm_test_snapshot_t s_test_snapshot;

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
        if (merge_err != ESP_OK) return merge_err; \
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

static bool parse_bool(const char *value)
{
    return value && (strcmp(value, "true") == 0 || strcmp(value, "1") == 0);
}

static llm_test_kind_t parse_test_kind(cJSON *root, bool *valid)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(root, "check");
    *valid = cJSON_IsString(item) && item->valuestring;
    if (!*valid) return LLM_TEST_CONNECTION;
    if (strcmp(item->valuestring, "tools") == 0) return LLM_TEST_TOOLS;
    if (strcmp(item->valuestring, "vision") == 0) return LLM_TEST_VISION;
    if (strcmp(item->valuestring, "connection") == 0) return LLM_TEST_CONNECTION;
    *valid = false;
    return LLM_TEST_CONNECTION;
}

static const char *test_kind_name(llm_test_kind_t kind)
{
    switch (kind) {
        case LLM_TEST_TOOLS: return "tools";
        case LLM_TEST_VISION: return "vision";
        default: return "connection";
    }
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

static esp_err_t make_test_messages(llm_test_kind_t kind, cJSON **out_messages)
{
    static const char *prompts[] = {
        "Reply exactly with ESP-CLAW-CONNECTION-OK.",
        "Call the esp_claw_test function now with ok set to true. Do not reply with plain text.",
    };
    cJSON *messages = cJSON_CreateArray();
    cJSON *message = cJSON_CreateObject();
    if (!messages || !message) {
        cJSON_Delete(messages);
        cJSON_Delete(message);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(message, "role", "user");
    cJSON_AddStringToObject(message, "content", prompts[kind]);
    cJSON_AddItemToArray(messages, message);
    *out_messages = messages;
    return ESP_OK;
}

static void execute_llm_test(llm_test_job_t *job)
{
    static const char system_prompt[] = "You are running a connectivity diagnostic. Follow the user request exactly.";
    static const char vision_prompt[] = "Confirm that you received the attached test image.";
    claw_llm_runtime_config_t runtime_config = runtime_config_from_app(&job->config);
    claw_llm_runtime_t *runtime = NULL;
    claw_llm_response_t *response = calloc(1, sizeof(*response));
    claw_llm_chat_request_t chat_request = {0};
    claw_llm_media_request_t media_request = {0};
    claw_media_asset_t asset = {0};
    cJSON *messages = NULL;
    char *error_message = NULL;
    char *media_text = NULL;
    size_t psram_before = 0;
    size_t psram_after = 0;
    size_t psram_largest = 0;
    int64_t started_us = esp_timer_get_time();
    esp_err_t err;

    strlcpy(job->result.check, test_kind_name(job->kind), sizeof(job->result.check));
    if (!response) {
        err = ESP_ERR_NO_MEM;
        error_message = strdup("Not enough memory to start the LLM test.");
        goto done;
    }
    psram_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    err = claw_llm_runtime_init(&runtime, &runtime_config, &error_message);
    if (err != ESP_OK) goto done;

    if (job->kind == LLM_TEST_VISION) {
        asset.kind = CLAW_MEDIA_ASSET_KIND_INLINE_BYTES;
        asset.bytes = LLM_TEST_PNG;
        asset.byte_count = sizeof(LLM_TEST_PNG);
        asset.mime_type = "image/png";
        media_request.system_prompt = "You are checking image input. Confirm receipt briefly.";
        media_request.user_prompt = vision_prompt;
        media_request.session_id = "esp-claw-test-vision";
        media_request.media = &asset;
        media_request.media_count = 1;
        err = claw_llm_runtime_infer_media(runtime, &media_request, &media_text, &error_message);
        job->result.ok = err == ESP_OK && media_text && media_text[0];
        strlcpy(job->result.message,
                job->result.ok ? "Vision request succeeded." : "Vision request failed.",
                sizeof(job->result.message));
    } else {
        err = make_test_messages(job->kind, &messages);
        if (err != ESP_OK) {
            error_message = strdup("Could not allocate the test prompt.");
            goto done;
        }
        chat_request.system_prompt = system_prompt;
        chat_request.messages = messages;
        chat_request.session_id = job->kind == LLM_TEST_TOOLS ?
                                 "esp-claw-test-tools" : "esp-claw-test-connection";
        if (job->kind == LLM_TEST_TOOLS) chat_request.tools_json = LLM_TEST_TOOLS_JSON;
        err = claw_llm_runtime_chat(runtime, &chat_request, response, &error_message);
        job->result.ok = err == ESP_OK && (job->kind != LLM_TEST_TOOLS ||
                                          (response->tool_call_count > 0 && response->tool_calls[0].name &&
                                           strcmp(response->tool_calls[0].name, "esp_claw_test") == 0));
        strlcpy(job->result.message,
                job->result.ok ? (job->kind == LLM_TEST_TOOLS ?
                                  "Tool calling succeeded." : "Connection successful.") :
                                 (job->kind == LLM_TEST_TOOLS ?
                                  "The model did not return the test tool call." : "The model returned no text."),
                sizeof(job->result.message));
        if (response->has_usage) {
            job->result.has_usage = true;
            job->result.prompt_tokens = response->prompt_tokens;
            job->result.completion_tokens = response->completion_tokens;
            job->result.reasoning_tokens = response->reasoning_tokens;
            job->result.total_tokens = response->total_tokens;
            job->result.has_cost = response->cost_available;
            job->result.cost_usd = response->cost_usd;
        }
    }

done:
    psram_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    psram_largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    {
        int64_t elapsed_us = esp_timer_get_time() - started_us;
        job->result.duration_ms = elapsed_us > 0 ? (uint32_t)(elapsed_us / 1000) : 0;
    }
    job->result.psram_free_before = (uint32_t)psram_before;
    job->result.psram_free_after = (uint32_t)psram_after;
    job->result.psram_largest_after = (uint32_t)psram_largest;
    if (error_message && error_message[0]) {
        strlcpy(job->result.message, error_message, sizeof(job->result.message));
    }
    if (!job->result.message[0]) {
        strlcpy(job->result.message, "LLM test completed.", sizeof(job->result.message));
    }
    job->result.done = true;
    job->result.running = false;

    xSemaphoreTake(s_test_lock, portMAX_DELAY);
    s_test_snapshot = job->result;
    xSemaphoreGive(s_test_lock);

    free(error_message);
    free(media_text);
    free(response);
    cJSON_Delete(messages);
    claw_llm_runtime_deinit(runtime);
}

static void llm_test_worker(void *arg)
{
    llm_test_job_t *job = arg;
    xSemaphoreTake(s_test_lock, portMAX_DELAY);
    if (s_test_snapshot.id == job->id) {
        s_test_snapshot.running = true;
    }
    xSemaphoreGive(s_test_lock);
    execute_llm_test(job);
    free(job);
    vTaskDelete(NULL);
}

static esp_err_t send_test_snapshot(httpd_req_t *req, uint32_t requested_id)
{
    llm_test_snapshot_t *snapshot = malloc(sizeof(*snapshot));
    cJSON *root;
    if (!snapshot) {
        return httpd_resp_send_500(req);
    }
    xSemaphoreTake(s_test_lock, portMAX_DELAY);
    *snapshot = s_test_snapshot;
    xSemaphoreGive(s_test_lock);
    if (snapshot->id != requested_id || !snapshot->id) {
        free(snapshot);
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "LLM test was not found");
    }

    root = cJSON_CreateObject();
    if (!root) {
        free(snapshot);
        return httpd_resp_send_500(req);
    }
    cJSON_AddNumberToObject(root, "job_id", snapshot->id);
    cJSON_AddStringToObject(root, "status", snapshot->done ? "completed" :
                            snapshot->running ? "running" : "queued");
    cJSON_AddBoolToObject(root, "done", snapshot->done);
    cJSON_AddBoolToObject(root, "ok", snapshot->ok);
    http_server_json_add_string(root, "check", snapshot->check);
    http_server_json_add_string(root, "message", snapshot->message);
    if (snapshot->done) {
        cJSON_AddNumberToObject(root, "duration_ms", snapshot->duration_ms);
        cJSON_AddNumberToObject(root, "psram_free_before_bytes", snapshot->psram_free_before);
        cJSON_AddNumberToObject(root, "psram_free_after_bytes", snapshot->psram_free_after);
        cJSON_AddNumberToObject(root, "psram_largest_free_block_bytes", snapshot->psram_largest_after);
        if (snapshot->has_usage) {
            cJSON_AddNumberToObject(root, "prompt_tokens", snapshot->prompt_tokens);
            cJSON_AddNumberToObject(root, "completion_tokens", snapshot->completion_tokens);
            cJSON_AddNumberToObject(root, "reasoning_tokens", snapshot->reasoning_tokens);
            cJSON_AddNumberToObject(root, "total_tokens", (double)snapshot->total_tokens);
            if (snapshot->has_cost) cJSON_AddNumberToObject(root, "cost_usd", snapshot->cost_usd);
        }
    }
    free(snapshot);
    return http_server_send_json_response(req, root);
}

static esp_err_t llm_test_post_handler(httpd_req_t *req)
{
    cJSON *root = NULL;
    cJSON *config_json;
    cJSON *response = NULL;
    llm_test_job_t *job = NULL;
    bool kind_valid = false;
    uint32_t job_id;
    esp_err_t err;

    if (!http_server_auth_require(req)) return ESP_OK;
    err = http_server_parse_json_body(req, &root);
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON request");
    }
    config_json = cJSON_GetObjectItemCaseSensitive(root, "config");
    llm_test_kind_t kind = parse_test_kind(root, &kind_valid);
    if (!kind_valid || !cJSON_IsObject(config_json)) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "A test type and LLM config are required");
    }

    job = calloc(1, sizeof(*job));
    if (!job) {
        cJSON_Delete(root);
        return httpd_resp_send_500(req);
    }
    err = http_server_ctx()->services.load_config(&job->config);
    if (err == ESP_OK) err = merge_llm_config(config_json, &job->config);
    cJSON_Delete(root);
    if (err != ESP_OK || !job->config.llm_model[0] || !job->config.llm_backend_type[0]) {
        free(job);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Could not load or validate LLM settings");
    }

    response = cJSON_CreateObject();
    if (!response) {
        free(job);
        return httpd_resp_send_500(req);
    }

    xSemaphoreTake(s_test_lock, portMAX_DELAY);
    if (s_test_snapshot.running || (!s_test_snapshot.done && s_test_snapshot.id != 0)) {
        xSemaphoreGive(s_test_lock);
        cJSON_Delete(response);
        free(job);
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "text/plain");
        return httpd_resp_sendstr(req, "An LLM test is already running");
    }
    job->id = ++s_next_test_id;
    if (!job->id) job->id = ++s_next_test_id;
    job->kind = kind;
    job->result.id = job->id;
    job_id = job->id;
    strlcpy(job->result.check, test_kind_name(kind), sizeof(job->result.check));
    strlcpy(job->result.message, "Diagnostic queued.", sizeof(job->result.message));
    s_test_snapshot = job->result;
    xSemaphoreGive(s_test_lock);

    BaseType_t task_status = xTaskCreate(llm_test_worker,
                                         "llm_test",
                                         LLM_TEST_TASK_STACK_SIZE,
                                         job,
                                         3,
                                         NULL);
    if (task_status != pdPASS) {
        xSemaphoreTake(s_test_lock, portMAX_DELAY);
        if (s_test_snapshot.id == job->id) {
            s_test_snapshot.done = true;
            strlcpy(s_test_snapshot.message, "Could not start the LLM test task.", sizeof(s_test_snapshot.message));
        }
        xSemaphoreGive(s_test_lock);
        cJSON_Delete(response);
        free(job);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not start the LLM test");
    }

    cJSON_AddNumberToObject(response, "job_id", job_id);
    return http_server_send_json_response(req, response);
}

static esp_err_t llm_test_get_handler(httpd_req_t *req)
{
    char id_text[16] = {0};
    char *end = NULL;
    unsigned long id;
    if (!http_server_auth_require(req)) return ESP_OK;
    if (http_server_query_get(req, "id", id_text, sizeof(id_text)) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing test id");
    }
    id = strtoul(id_text, &end, 10);
    if (!end || *end != '\0' || id == 0 || id > UINT32_MAX) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid test id");
    }
    return send_test_snapshot(req, (uint32_t)id);
}

esp_err_t http_server_register_llm_routes(httpd_handle_t server)
{
    if (!s_test_lock) s_test_lock = xSemaphoreCreateMutex();
    if (!s_test_lock) return ESP_ERR_NO_MEM;
    const httpd_uri_t handlers[] = {
        {.uri = "/api/llm/test", .method = HTTP_POST, .handler = llm_test_post_handler},
        {.uri = "/api/llm/test", .method = HTTP_GET, .handler = llm_test_get_handler},
    };
    for (size_t i = 0; i < sizeof(handlers) / sizeof(handlers[0]); i++) {
        esp_err_t err = httpd_register_uri_handler(server, &handlers[i]);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}
