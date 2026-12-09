/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "llm/backends/claw_llm_backend_openai_compatible.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>

#include "llm/claw_llm_http_transport.h"
#include "llm/claw_llm_diag.h"
#include "llm/media/claw_media_pipeline.h"
#include "claw_web_image_path.h"
#include "mbedtls/sha256.h"

#define OPENCODE_SESSION_HEADER_VALUE_SIZE 29

typedef struct {
    claw_endpoint_handle_t endpoint;
    char *model;
    char *reasoning_effort;
    uint32_t timeout_ms;
    uint32_t max_tokens;
    size_t image_max_bytes;
    bool opencode_go;
} openai_compatible_backend_ctx_t;

static uint32_t json_u32(cJSON *json)
{
    double value = cJSON_IsNumber(json) ? json->valuedouble : 0.0;
    if (value <= 0.0) {
        return 0;
    }
    return value >= (double)UINT32_MAX ? UINT32_MAX : (uint32_t)value;
}

static void add_usage_metrics(cJSON *root, claw_llm_response_t *response)
{
    cJSON *usage = cJSON_GetObjectItemCaseSensitive(root, "usage");
    cJSON *details;
    cJSON *cached_details;
    cJSON *cached_tokens;
    cJSON *opencode;
    cJSON *opencode_tokens;
    cJSON *cost;
    cJSON *cost_details;
    cJSON *upstream_cost;

    if (!cJSON_IsObject(usage)) {
        return;
    }
    response->has_usage = true;
    response->prompt_tokens = json_u32(cJSON_GetObjectItemCaseSensitive(usage, "prompt_tokens"));
    response->completion_tokens = json_u32(cJSON_GetObjectItemCaseSensitive(usage, "completion_tokens"));
    response->total_tokens = json_u32(cJSON_GetObjectItemCaseSensitive(usage, "total_tokens"));
    details = cJSON_GetObjectItemCaseSensitive(usage, "completion_tokens_details");
    response->reasoning_tokens = details ?
                                 json_u32(cJSON_GetObjectItemCaseSensitive(details, "reasoning_tokens")) : 0;

    opencode = cJSON_GetObjectItemCaseSensitive(usage, "opencode");
    opencode_tokens = opencode ? cJSON_GetObjectItemCaseSensitive(opencode, "tokens") : NULL;
    if (cJSON_IsObject(opencode_tokens)) {
        uint32_t input = json_u32(cJSON_GetObjectItemCaseSensitive(opencode_tokens, "input"));
        uint32_t output = json_u32(cJSON_GetObjectItemCaseSensitive(opencode_tokens, "output"));
        uint32_t reasoning = json_u32(cJSON_GetObjectItemCaseSensitive(opencode_tokens, "reasoning"));
        if (input || output) {
            response->prompt_tokens = input;
            response->completion_tokens = output;
            response->reasoning_tokens = reasoning;
        }
    }

    /* cached_tokens is a subset of prompt_tokens. A missing field means the
     * provider does not report it: cached_input_available stays false and the
     * value must surface as unknown, never as zero. */
    cached_details = cJSON_GetObjectItemCaseSensitive(usage, "prompt_tokens_details");
    cached_tokens = cached_details ?
                    cJSON_GetObjectItemCaseSensitive(cached_details, "cached_tokens") : NULL;
    if (cJSON_IsNumber(cached_tokens)) {
        response->cached_input_tokens = json_u32(cached_tokens);
        response->cached_input_available = true;
    }

    /* Reasoning tokens are a subset of completion_tokens for OpenAI-compatible
     * providers (including the opencode override), so they are never added to
     * total_tokens: all_tokens_total stays prompt + completion. */
    if (response->total_tokens == 0) {
        response->total_tokens = (uint64_t)response->prompt_tokens + response->completion_tokens;
    }

    cost = cJSON_GetObjectItemCaseSensitive(usage, "cost");
    cost_details = cJSON_GetObjectItemCaseSensitive(usage, "cost_details");
    upstream_cost = cost_details ?
                    cJSON_GetObjectItemCaseSensitive(cost_details, "upstream_inference_cost") : NULL;
    if (cJSON_IsNumber(cost)) {
        response->cost_available = true;
        response->cost_usd = cost->valuedouble;
    } else if (cJSON_IsNumber(upstream_cost)) {
        response->cost_available = true;
        response->cost_usd = upstream_cost->valuedouble;
    }
}

static esp_err_t make_opencode_session_id(const char *session_id,
                                          char out_value[OPENCODE_SESSION_HEADER_VALUE_SIZE]);

static esp_err_t add_opencode_headers(const char *session_id,
                                      claw_llm_http_header_t headers[2],
                                      char session_header_value[OPENCODE_SESSION_HEADER_VALUE_SIZE])
{
    esp_err_t err = make_opencode_session_id(session_id, session_header_value);
    if (err != ESP_OK) {
        return err;
    }
    headers[0].name = "x-opencode-session";
    headers[0].value = session_header_value;
    headers[1].name = "User-Agent";
    headers[1].value = "ESP-Claw/edge-agent";
    return ESP_OK;
}

static esp_err_t make_opencode_session_id(const char *session_id,
                                          char out_value[OPENCODE_SESSION_HEADER_VALUE_SIZE])
{
    static const char hex[] = "0123456789abcdef";
    unsigned char digest[32];

    if (!session_id || !session_id[0] || !out_value) {
        return ESP_ERR_INVALID_ARG;
    }
    if (mbedtls_sha256((const unsigned char *)session_id, strlen(session_id), digest, 0) != 0) {
        return ESP_FAIL;
    }

    memcpy(out_value, "ses_", 4);
    for (size_t i = 0; i < 12; i++) {
        out_value[4 + (i * 2)] = hex[digest[i] >> 4];
        out_value[5 + (i * 2)] = hex[digest[i] & 0x0f];
    }
    out_value[OPENCODE_SESSION_HEADER_VALUE_SIZE - 1] = '\0';
    return ESP_OK;
}

static char *dup_printf(const char *fmt, ...)
{
    va_list args;
    va_list copy;
    int needed;
    char *buf;

    va_start(args, fmt);
    va_copy(copy, args);
    needed = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (needed < 0) {
        va_end(args);
        return NULL;
    }

    buf = calloc(1, (size_t)needed + 1);
    if (!buf) {
        va_end(args);
        return NULL;
    }

    vsnprintf(buf, (size_t)needed + 1, fmt, args);
    va_end(args);
    return buf;
}

static esp_err_t dup_tool_call_string(cJSON *json, char **out_value)
{
    if (!out_value || !json || !cJSON_IsString(json) || !json->valuestring) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_value = strdup(json->valuestring);
    return *out_value ? ESP_OK : ESP_ERR_NO_MEM;
}

static esp_err_t parse_chat_response(const char *body,
                                     claw_llm_response_t *out_response,
                                     char **out_error_message)
{
    cJSON *root = NULL;
    cJSON *choices;
    cJSON *choice0;
    cJSON *message;
    cJSON *content;
    cJSON *reasoning_content;
    cJSON *tool_calls;
    cJSON *tool_call;
    cJSON *finish_reason;
    size_t tool_count = 0;
    size_t tool_index = 0;

    if (!body || !out_response || !out_error_message) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(out_response, 0, sizeof(*out_response));
    root = cJSON_Parse(body);
    if (!root) {
        *out_error_message = dup_printf("Failed to parse LLM JSON response");
        return ESP_FAIL;
    }

    choices = cJSON_GetObjectItem(root, "choices");
    choice0 = choices && cJSON_IsArray(choices) ? cJSON_GetArrayItem(choices, 0) : NULL;
    message = choice0 ? cJSON_GetObjectItem(choice0, "message") : NULL;
    if (!message || !cJSON_IsObject(message)) {
        cJSON_Delete(root);
        *out_error_message = dup_printf("LLM response missing message");
        return ESP_FAIL;
    }
    {
        cJSON *role = cJSON_GetObjectItem(message, "role");

        if (!cJSON_IsString(role) || !role->valuestring ||
                strcmp(role->valuestring, "assistant") != 0) {
            cJSON_Delete(root);
            *out_error_message = dup_printf("LLM response message is not assistant");
            return ESP_FAIL;
        }
    }

    finish_reason = cJSON_GetObjectItemCaseSensitive(choice0, "finish_reason");
    if (cJSON_IsString(finish_reason) && finish_reason->valuestring) {
        out_response->finish_reason = strdup(finish_reason->valuestring);
        if (!out_response->finish_reason) {
            cJSON_Delete(root);
            *out_error_message = dup_printf("Out of memory copying finish reason");
            return ESP_ERR_NO_MEM;
        }
        out_response->incomplete = strcmp(finish_reason->valuestring, "length") == 0;
    }

    add_usage_metrics(root, out_response);

    /* Raw assistant JSON is needed only when the next loop must replay tool
     * calls, provider reasoning, or a legacy function call. A plain final text
     * answer is persisted from `text`; keeping a second full-size JSON copy for
     * it roughly doubles the response peak. */
    {
        cJSON *tool_calls_probe = cJSON_GetObjectItem(message, "tool_calls");
        cJSON *reasoning_probe = cJSON_GetObjectItem(message, "reasoning_content");
        cJSON *reasoning_alt = cJSON_GetObjectItem(message, "reasoning");
        cJSON *reasoning_details = cJSON_GetObjectItem(message, "reasoning_details");
        cJSON *thinking = cJSON_GetObjectItem(message, "thinking");
        cJSON *legacy_call = cJSON_GetObjectItem(message, "function_call");
        bool keep_raw = (tool_calls_probe && cJSON_IsArray(tool_calls_probe) &&
                         cJSON_GetArraySize(tool_calls_probe) > 0) ||
                        (reasoning_probe && cJSON_IsString(reasoning_probe) &&
                         reasoning_probe->valuestring && reasoning_probe->valuestring[0]) ||
                        (reasoning_alt && cJSON_IsString(reasoning_alt) &&
                         reasoning_alt->valuestring && reasoning_alt->valuestring[0]) ||
                        (reasoning_details && !cJSON_IsNull(reasoning_details)) ||
                        (thinking && !cJSON_IsNull(thinking)) ||
                        (legacy_call && cJSON_IsObject(legacy_call));
        if (keep_raw) {
            out_response->raw_message_json = cJSON_PrintUnformatted(message);
            if (!out_response->raw_message_json) {
                cJSON_Delete(root);
                *out_error_message = dup_printf("Out of memory copying LLM raw message");
                return ESP_ERR_NO_MEM;
            }
        }
    }

    content = cJSON_GetObjectItem(message, "content");
    if (content && cJSON_IsString(content) && content->valuestring[0]) {
        out_response->text = strdup(content->valuestring);
        if (!out_response->text) {
            cJSON_Delete(root);
            *out_error_message = dup_printf("Out of memory copying LLM response");
            return ESP_ERR_NO_MEM;
        }
    }

    reasoning_content = cJSON_GetObjectItem(message, "reasoning_content");
    if (reasoning_content && cJSON_IsString(reasoning_content)) {
        out_response->reasoning_content = strdup(reasoning_content->valuestring ?
                                                 reasoning_content->valuestring : "");
        if (!out_response->reasoning_content) {
            cJSON_Delete(root);
            *out_error_message = dup_printf("Out of memory copying LLM reasoning");
            return ESP_ERR_NO_MEM;
        }
    }

    tool_calls = cJSON_GetObjectItem(message, "tool_calls");
    if (tool_calls && cJSON_IsArray(tool_calls)) {
        tool_count = (size_t)cJSON_GetArraySize(tool_calls);
        if (tool_count > 0) {
            out_response->tool_calls = calloc(tool_count, sizeof(claw_llm_tool_call_t));
            if (!out_response->tool_calls) {
                cJSON_Delete(root);
                *out_error_message = dup_printf("Out of memory copying tool calls");
                return ESP_ERR_NO_MEM;
            }
            out_response->tool_call_count = tool_count;
        }

        cJSON_ArrayForEach(tool_call, tool_calls) {
            claw_llm_tool_call_t *dst = &out_response->tool_calls[tool_index];
            cJSON *id_json = cJSON_GetObjectItem(tool_call, "id");
            cJSON *function_json = cJSON_GetObjectItem(tool_call, "function");
            cJSON *name_json = function_json ? cJSON_GetObjectItem(function_json, "name") : NULL;
            cJSON *args_json = function_json ? cJSON_GetObjectItem(function_json, "arguments") : NULL;
            esp_err_t err;

            if (!id_json || !function_json || !name_json || !args_json) {
                cJSON_Delete(root);
                *out_error_message = dup_printf("Malformed tool call in LLM response");
                return ESP_FAIL;
            }

            err = dup_tool_call_string(id_json, &dst->id);
            if (err == ESP_OK) {
                err = dup_tool_call_string(name_json, &dst->name);
            }
            if (err == ESP_OK) {
                err = dup_tool_call_string(args_json, &dst->arguments_json);
            }
            if (err != ESP_OK) {
                cJSON_Delete(root);
                *out_error_message = dup_printf("Out of memory copying tool call");
                return err;
            }
            tool_index++;
        }
    }

    if (out_response->incomplete && out_response->tool_call_count > 0) {
        /* The arguments of a truncated tool call are not valid JSON, so the
         * whole array is dropped before it can reach the executor. Only the
         * parsed array is freed; raw_message_json stays exactly what the
         * model produced (the presentation layer localizes the incomplete
         * notice from finish_reason). */
        for (size_t i = 0; i < out_response->tool_call_count; i++) {
            free(out_response->tool_calls[i].id);
            free(out_response->tool_calls[i].name);
            free(out_response->tool_calls[i].arguments_json);
        }
        free(out_response->tool_calls);
        out_response->tool_calls = NULL;
        out_response->tool_call_count = 0;
    }

    if (!out_response->text && out_response->tool_call_count == 0 && !out_response->incomplete) {
        cJSON_Delete(root);
        *out_error_message = dup_printf("LLM returned empty text response");
        return ESP_FAIL;
    }

    cJSON_Delete(root);
    return ESP_OK;
}

/* Transform only the selected CURRENT user message, in the transport-owned
 * copy. History and Agent Core never own or serialize these Base64 strings. */
static esp_err_t attach_web_images(const openai_compatible_backend_ctx_t *ctx,
                                   const claw_llm_model_profile_t *profile,
                                   const claw_llm_chat_request_t *request,
                                   cJSON *message, char **out_error_message)
{
    const cJSON *paths = cJSON_GetObjectItemCaseSensitive(request->image_input, "paths");
    const char *prompt = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request->image_input, "prompt"));
    const char *role = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(message, "role"));
    if (!role || strcmp(role, "user") != 0 || !prompt || !cJSON_IsArray(paths) ||
            !cJSON_GetArraySize(paths) || cJSON_GetArraySize(paths) > (int)CLAW_WEB_IMAGE_MAX_COUNT) {
        *out_error_message = dup_printf("Invalid image attachment message");
        return ESP_ERR_INVALID_ARG;
    }
    cJSON *content = cJSON_CreateArray();
    cJSON *block = cJSON_CreateObject();
    cJSON *value = NULL;
    esp_err_t err = ESP_ERR_NO_MEM;
    if (!content || !block || !cJSON_AddStringToObject(block, "type", "text") ||
            !cJSON_AddStringToObject(block, "text", prompt) ||
            !cJSON_AddItemToArray(content, block)) goto cleanup;
    block = NULL;
    size_t remaining = CLAW_WEB_IMAGE_MAX_TOTAL_BYTES;
    cJSON *path;
    cJSON_ArrayForEach(path, paths) {
        if (!remaining) { err = ESP_ERR_INVALID_SIZE; goto cleanup; }
        size_t limit = ctx->image_max_bytes < remaining ? ctx->image_max_bytes : remaining;
        claw_media_asset_t asset = {
            .kind = CLAW_MEDIA_ASSET_KIND_LOCAL_PATH,
            .path = cJSON_GetStringValue(path),
        };
        claw_media_prepared_t prepared = {0};
        err = claw_media_prepare_asset(&asset, profile, limit, &prepared, out_error_message);
        if (err != ESP_OK) { claw_media_prepared_free(&prepared); goto cleanup; }
        if (prepared.original_size > remaining) {
            claw_media_prepared_free(&prepared);
            err = ESP_ERR_INVALID_SIZE;
            goto cleanup;
        }
        remaining -= prepared.original_size;
        block = cJSON_CreateObject();
        value = cJSON_CreateObject();
        bool ok = block && value && cJSON_AddStringToObject(block, "type", "image_url") &&
                  cJSON_AddStringToObject(value, "url", prepared.payload);
        claw_media_prepared_free(&prepared);
        err = ESP_ERR_NO_MEM;
        if (!ok || !cJSON_AddItemToObject(block, "image_url", value)) goto cleanup;
        value = NULL;
        if (!cJSON_AddItemToArray(content, block)) goto cleanup;
        block = NULL;
    }
    if (!cJSON_ReplaceItemInObjectCaseSensitive(message, "content", content)) goto cleanup;
    content = NULL;
    err = ESP_OK;

cleanup:
    cJSON_Delete(value);
    cJSON_Delete(block);
    cJSON_Delete(content);
    if (err != ESP_OK && !*out_error_message) {
        *out_error_message = dup_printf("Could not prepare image attachments: %s", esp_err_to_name(err));
    }
    return err;
}

static esp_err_t build_chat_body(const openai_compatible_backend_ctx_t *ctx,
                                 const claw_llm_model_profile_t *profile,
                                 const claw_llm_chat_request_t *request,
                                 char **out_post_data,
                                 char **out_error_message)
{
    cJSON *body = NULL;
    cJSON *messages = NULL;
    cJSON *system_msg = NULL;
    cJSON *message = NULL;
    cJSON *tools = NULL;
    cJSON *item;
    char *post_data = NULL;
    const char *failure = "Out of memory building request";
    esp_err_t err = ESP_ERR_NO_MEM;

    body = cJSON_CreateObject();
    messages = cJSON_CreateArray();
    system_msg = cJSON_CreateObject();
    if (!body || !messages || !system_msg) {
        goto cleanup;
    }

    uint32_t max_tokens = ctx->max_tokens;

    if (request->max_output_tokens && request->max_output_tokens < max_tokens) {
        max_tokens = request->max_output_tokens;
    }
    if (!cJSON_AddStringToObject(body, "model", ctx->model) ||
            !cJSON_AddNumberToObject(body, profile->max_tokens_field, max_tokens)) {
        goto cleanup;
    }
    if (ctx->reasoning_effort && ctx->reasoning_effort[0] &&
            !cJSON_AddStringToObject(body, "reasoning_effort", ctx->reasoning_effort)) {
        goto cleanup;
    }

    if (!cJSON_AddStringToObject(system_msg, "role", "system") ||
            !cJSON_AddStringToObject(system_msg, "content", request->system_prompt) ||
            !cJSON_AddItemToArray(messages, system_msg)) {
        goto cleanup;
    }
    system_msg = NULL;

    int message_index = 0;
    bool images_attached = false;
    cJSON_ArrayForEach(item, request->messages) {
        message = cJSON_Duplicate(item, true);
        if (!message) {
            failure = "Out of memory copying messages";
            goto cleanup;
        }
        if (request->image_input && message_index == request->image_message_index) {
            esp_err_t image_err = attach_web_images(ctx, profile, request, message, out_error_message);
            if (image_err != ESP_OK) {
                err = image_err;
                goto cleanup;
            }
            images_attached = true;
        }
        message_index++;
        if (!cJSON_AddItemToArray(messages, message)) {
            failure = "Out of memory appending message";
            goto cleanup;
        }
        message = NULL;
    }
    if (request->image_input && !images_attached) {
        failure = "Image attachment message is missing";
        err = ESP_ERR_INVALID_ARG;
        goto cleanup;
    }

    /* A failed object-key allocation leaves ownership with the caller. */
    if (!cJSON_AddItemToObject(body, "messages", messages)) goto cleanup;
    messages = NULL;

    if (request->tools_json && request->tools_json[0]) {
        if (!profile->supports_tools) {
            failure = "Selected backend does not support tool calls";
            err = ESP_ERR_NOT_SUPPORTED;
            goto cleanup;
        }
        tools = cJSON_Parse(request->tools_json);

        if (!tools || !cJSON_IsArray(tools)) {
            failure = "Invalid tools JSON";
            err = ESP_ERR_INVALID_ARG;
            goto cleanup;
        }
        if (!cJSON_AddItemToObject(body, "tools", tools)) goto cleanup;
        tools = NULL;
    }

    post_data = cJSON_PrintUnformatted(body);
    if (!post_data) {
        failure = "Out of memory serializing request";
        goto cleanup;
    }

    claw_llm_diag_checkpoint(41, strlen(post_data) > UINT32_MAX ? UINT32_MAX : (uint32_t)strlen(post_data)); /* serialized */
    *out_post_data = post_data;
    post_data = NULL;
    err = ESP_OK;

cleanup:
    cJSON_Delete(message);
    cJSON_Delete(tools);
    cJSON_Delete(system_msg);
    cJSON_Delete(messages);
    cJSON_Delete(body);
    free(post_data);
    if (err != ESP_OK && !*out_error_message) *out_error_message = dup_printf("%s", failure);
    return err;
}

static esp_err_t openai_compatible_init(const claw_llm_backend_config_t *config,
                                        const claw_llm_model_profile_t *profile,
                                        claw_endpoint_handle_t endpoint,
                                        void **out_backend_ctx,
                                        char **out_error_message)
{
    openai_compatible_backend_ctx_t *ctx;

    if (!config || !profile || !endpoint || !out_backend_ctx || !out_error_message) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!config->model || !config->model[0]) {
        *out_error_message = dup_printf("LLM model is empty");
        return ESP_ERR_INVALID_ARG;
    }

    ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        *out_error_message = dup_printf("Out of memory allocating backend context");
        return ESP_ERR_NO_MEM;
    }

    ctx->endpoint = endpoint;
    ctx->model = strdup(config->model);
    ctx->reasoning_effort = config->reasoning_effort ? strdup(config->reasoning_effort) : NULL;
    ctx->timeout_ms = config->timeout_ms;
    ctx->max_tokens = config->max_tokens;
    ctx->image_max_bytes = config->image_max_bytes;
    ctx->opencode_go = config->opencode_go;
    if (!ctx->model || (config->reasoning_effort && !ctx->reasoning_effort)) {
        *out_error_message = dup_printf("Out of memory copying backend config");
        free(ctx->model);
        free(ctx->reasoning_effort);
        free(ctx);
        return ESP_ERR_NO_MEM;
    }

    *out_backend_ctx = ctx;
    return ESP_OK;
}

static esp_err_t openai_compatible_chat(void *backend_ctx,
                                        const claw_llm_model_profile_t *profile,
                                        const claw_llm_chat_request_t *request,
                                        claw_llm_response_t *out_response,
                                        char **out_error_message)
{
    openai_compatible_backend_ctx_t *ctx = (openai_compatible_backend_ctx_t *)backend_ctx;
    claw_llm_http_json_request_t http_request = {0};
    claw_llm_http_response_t http_response = {0};
    claw_llm_http_header_t headers[2] = {0};
    char session_header_value[OPENCODE_SESSION_HEADER_VALUE_SIZE] = {0};
    char *post_data = NULL;
    esp_err_t err;

    if (!ctx || !profile || !request || !request->system_prompt || !request->messages ||
            !out_response || !out_error_message) {
        return ESP_ERR_INVALID_ARG;
    }

    if (ctx->opencode_go) {
        if (!request->session_id || !request->session_id[0]) {
            *out_error_message = dup_printf("OpenCode Go requires a stable conversation session ID");
            return ESP_ERR_INVALID_ARG;
        }
        err = add_opencode_headers(request->session_id, headers, session_header_value);
        if (err != ESP_OK) {
            *out_error_message = dup_printf("Failed to create OpenCode session ID");
            return err;
        }
    }

    err = build_chat_body(ctx, profile, request, &post_data, out_error_message);
    if (err != ESP_OK) {
        return err;
    }

    http_request.body = post_data;
    http_request.timeout_ms = ctx->timeout_ms;
    http_request.abort_flag = request->abort_flag;
    if (ctx->opencode_go) {
        http_request.headers = headers;
        http_request.header_count = 2;
    }

    err = claw_llm_http_post_endpoint(ctx->endpoint, profile->chat_path, &http_request,
                                      &http_response, out_error_message);
    free(post_data);
    if (err != ESP_OK) {
        return err;
    }

    claw_llm_diag_checkpoint(44, strlen(http_response.body) > UINT32_MAX ? UINT32_MAX : (uint32_t)strlen(http_response.body));
    err = parse_chat_response(http_response.body, out_response, out_error_message);
    claw_llm_http_response_free(&http_response);
    return err;
}

static esp_err_t openai_compatible_infer_media(void *backend_ctx,
                                               const claw_llm_model_profile_t *profile,
                                               const claw_llm_media_request_t *request,
                                               char **out_text,
                                               char **out_error_message)
{
    openai_compatible_backend_ctx_t *ctx = (openai_compatible_backend_ctx_t *)backend_ctx;
    claw_media_prepared_t prepared = {0};
    claw_llm_response_t response = {0};
    cJSON *messages = NULL;
    cJSON *system_msg = NULL;
    cJSON *user_msg = NULL;
    cJSON *content = NULL;
    cJSON *text_block = NULL;
    cJSON *image_block = NULL;
    cJSON *image_value = NULL;
    cJSON *image_url = NULL;
    char *post_data = NULL;
    claw_llm_http_json_request_t http_request = {0};
    claw_llm_http_response_t http_response = {0};
    cJSON *body = NULL;
    esp_err_t err;

    if (out_text) {
        *out_text = NULL;
    }
    if (out_error_message) {
        *out_error_message = NULL;
    }
    if (!ctx || !profile || !request || !out_text || !out_error_message) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!profile->supports_vision) {
        *out_error_message = dup_printf("Selected profile does not support media inference");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!request->user_prompt || !request->user_prompt[0] || !request->media || request->media_count == 0) {
        *out_error_message = dup_printf("media request is incomplete");
        return ESP_ERR_INVALID_ARG;
    }

    claw_llm_diag_checkpoint(46, 0); /* vision preparation */
    err = claw_media_prepare_asset(&request->media[0],
                                   profile,
                                   ctx->image_max_bytes,
                                   &prepared,
                                   out_error_message);
    if (err != ESP_OK) {
        return err;
    }

    body = cJSON_CreateObject();
    messages = cJSON_CreateArray();
    system_msg = cJSON_CreateObject();
    user_msg = cJSON_CreateObject();
    content = cJSON_CreateArray();
    text_block = cJSON_CreateObject();
    image_block = cJSON_CreateObject();
    image_value = cJSON_CreateObject();
    if (!body || !messages || !system_msg || !user_msg || !content ||
            !text_block || !image_block || !image_value) {
        goto build_failed;
    }

    uint32_t max_tokens = ctx->max_tokens;
    if (!cJSON_AddStringToObject(body, "model", ctx->model) ||
            !cJSON_AddNumberToObject(body, profile->max_tokens_field, max_tokens)) {
        goto build_failed;
    }
    if (ctx->reasoning_effort && ctx->reasoning_effort[0] &&
            !cJSON_AddStringToObject(body, "reasoning_effort", ctx->reasoning_effort)) {
        goto build_failed;
    }

    if (!cJSON_AddStringToObject(system_msg, "role", "system") ||
            !cJSON_AddStringToObject(system_msg, "content", request->system_prompt ? request->system_prompt : "") ||
            !cJSON_AddItemToArray(messages, system_msg)) {
        goto build_failed;
    }
    system_msg = NULL;

    if (!cJSON_AddStringToObject(user_msg, "role", "user") ||
            !cJSON_AddStringToObject(text_block, "type", "text") ||
            !cJSON_AddStringToObject(text_block, "text", request->user_prompt) ||
            !cJSON_AddItemToArray(content, text_block)) {
        goto build_failed;
    }
    text_block = NULL;

    /* prepared owns the data URL through serialization; the JSON node only
     * borrows it so building the body does not duplicate the Base64 payload. */
    image_url = cJSON_CreateStringReference(prepared.payload);
    if (!image_url || !cJSON_AddItemToObject(image_value, "url", image_url)) {
        goto build_failed;
    }
    image_url = NULL;
    if (!cJSON_AddStringToObject(image_block, "type", "image_url") ||
            !cJSON_AddItemToObject(image_block, "image_url", image_value)) {
        goto build_failed;
    }
    image_value = NULL;
    if (!cJSON_AddItemToArray(content, image_block)) {
        goto build_failed;
    }
    image_block = NULL;

    if (!cJSON_AddItemToObject(user_msg, "content", content)) {
        goto build_failed;
    }
    content = NULL;
    if (!cJSON_AddItemToArray(messages, user_msg)) {
        goto build_failed;
    }
    user_msg = NULL;
    if (!cJSON_AddItemToObject(body, "messages", messages)) {
        goto build_failed;
    }
    messages = NULL;

    post_data = cJSON_PrintUnformatted(body);
    if (!post_data) {
        err = ESP_ERR_NO_MEM;
        *out_error_message = dup_printf("Out of memory serializing media request");
        goto cleanup;
    }
    /* The body and the prepared base64 are no longer needed once post_data
     * owns the serialized copy. Releasing both here keeps only one Base64
     * payload alive during the network request. */
    cJSON_Delete(body);
    body = NULL;
    claw_media_prepared_free(&prepared);

    http_request.body = post_data;
    http_request.timeout_ms = ctx->timeout_ms;
    claw_llm_http_header_t headers[2] = {0};
    char session_header_value[OPENCODE_SESSION_HEADER_VALUE_SIZE] = {0};
    if (ctx->opencode_go) {
        if (!request->session_id || !request->session_id[0]) {
            err = ESP_ERR_INVALID_ARG;
            *out_error_message = dup_printf("OpenCode Go requires a stable conversation session ID");
            goto cleanup;
        }
        err = add_opencode_headers(request->session_id, headers, session_header_value);
        if (err != ESP_OK) {
            *out_error_message = dup_printf("Failed to create OpenCode session ID");
            goto cleanup;
        }
        http_request.headers = headers;
        http_request.header_count = 2;
    }

    err = claw_llm_http_post_endpoint(ctx->endpoint, profile->chat_path, &http_request,
                                      &http_response, out_error_message);
    free(post_data);
    post_data = NULL;
    if (err != ESP_OK) {
        goto cleanup;
    }

    err = parse_chat_response(http_response.body, &response, out_error_message);
    if (err != ESP_OK) {
        goto cleanup;
    }
    if (response.incomplete || response.cancelled || response.tool_call_count ||
            !response.text || !response.text[0]) {
        err = ESP_FAIL;
        *out_error_message = dup_printf("LLM returned an incomplete or empty media response");
        goto cleanup;
    }

    *out_text = response.text;
    response.text = NULL;
    err = ESP_OK;
    goto cleanup;

build_failed:
    err = ESP_ERR_NO_MEM;
    *out_error_message = dup_printf("Out of memory building media request");

cleanup:
    free(post_data);
    claw_llm_http_response_free(&http_response);
    claw_llm_response_free(&response);
    cJSON_Delete(body);
    cJSON_Delete(messages);
    cJSON_Delete(system_msg);
    cJSON_Delete(user_msg);
    cJSON_Delete(content);
    cJSON_Delete(text_block);
    cJSON_Delete(image_block);
    cJSON_Delete(image_value);
    cJSON_Delete(image_url);
    claw_media_prepared_free(&prepared);
    return err;
}

static void openai_compatible_deinit(void *backend_ctx)
{
    openai_compatible_backend_ctx_t *ctx = (openai_compatible_backend_ctx_t *)backend_ctx;

    if (!ctx) {
        return;
    }

    free(ctx->model);
    free(ctx->reasoning_effort);
    free(ctx);
}

static const claw_llm_backend_vtable_t s_openai_compatible_vtable = {
    .id = CLAW_LLM_BACKEND_OPENAI_COMPATIBLE_ID,
    .init = openai_compatible_init,
    .chat = openai_compatible_chat,
    .infer_media = openai_compatible_infer_media,
    .deinit = openai_compatible_deinit,
};

static const claw_llm_backend_registration_t s_openai_compatible_registration = {
    .id = CLAW_LLM_BACKEND_OPENAI_COMPATIBLE_ID,
    .vtable = &s_openai_compatible_vtable,
    .defaults = {
        .chat_path = CLAW_LLM_BACKEND_OPENAI_COMPATIBLE_CHAT_PATH,
        .max_tokens_field = CLAW_LLM_BACKEND_OPENAI_COMPATIBLE_DEFAULT_MAX_TOKENS_FIELD,
    },
};

const claw_llm_backend_vtable_t *claw_llm_backend_openai_compatible_vtable(void)
{
    return &s_openai_compatible_vtable;
}

const claw_llm_backend_registration_t *claw_llm_backend_openai_compatible_registration(void)
{
    return &s_openai_compatible_registration;
}
