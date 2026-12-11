/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_core_internal.h"
#include "claw_context_budget.h"
#include "llm/claw_llm_profile.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

static const char *TAG = "claw_core_llm";

#ifndef CLAW_CORE_LOG_FULL_LLM_REQUEST
#define CLAW_CORE_LOG_FULL_LLM_REQUEST 0
#endif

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

void claw_core_llm_config_free(claw_core_llm_config_t *config)
{
    if (!config) {
        return;
    }

    free((char *)config->api_key);
    free((char *)config->backend_type);
    free((char *)config->endpoint_provider);
    free((char *)config->model);
    free((char *)config->base_url);
    free((char *)config->auth_type);
    free((char *)config->max_tokens_field);
    free((char *)config->reasoning_effort);
    memset(config, 0, sizeof(*config));
}

esp_err_t claw_core_llm_config_copy(claw_core_llm_config_t *dst,
                                    const claw_core_llm_config_t *src)
{
    if (!dst || !src) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(dst, 0, sizeof(*dst));
    dst->api_key = src->api_key ? strdup(src->api_key) : NULL;
    dst->backend_type = src->backend_type ? strdup(src->backend_type) : NULL;
    dst->endpoint_provider = src->endpoint_provider ? strdup(src->endpoint_provider) : NULL;
    dst->model = src->model ? strdup(src->model) : NULL;
    dst->base_url = src->base_url ? strdup(src->base_url) : NULL;
    dst->auth_type = src->auth_type ? strdup(src->auth_type) : NULL;
    dst->max_tokens_field = src->max_tokens_field ? strdup(src->max_tokens_field) : NULL;
    dst->reasoning_effort = src->reasoning_effort ? strdup(src->reasoning_effort) : NULL;
    dst->timeout_ms = src->timeout_ms;
    dst->max_tokens = src->max_tokens;
    dst->image_max_bytes = src->image_max_bytes;
    dst->supports_tools = src->supports_tools;
    dst->supports_vision = src->supports_vision;
    dst->image_remote_url_only = src->image_remote_url_only;

    if ((src->api_key && !dst->api_key) ||
            (src->backend_type && !dst->backend_type) ||
            (src->endpoint_provider && !dst->endpoint_provider) ||
            (src->model && !dst->model) ||
            (src->base_url && !dst->base_url) ||
            (src->auth_type && !dst->auth_type) ||
            (src->max_tokens_field && !dst->max_tokens_field) ||
            (src->reasoning_effort && !dst->reasoning_effort)) {
        claw_core_llm_config_free(dst);
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

static claw_llm_runtime_config_t runtime_config_from_core(const claw_core_llm_config_t *config)
{
    return (claw_llm_runtime_config_t) {
        .api_key = config->api_key,
        .backend_type = config->backend_type,
        .endpoint_provider = config->endpoint_provider,
        .model = config->model,
        .base_url = config->base_url,
        .auth_type = config->auth_type,
        .max_tokens_field = config->max_tokens_field,
        .reasoning_effort = config->reasoning_effort,
        .timeout_ms = config->timeout_ms,
        .max_tokens = config->max_tokens,
        .image_max_bytes = config->image_max_bytes,
        .supports_tools = config->supports_tools,
        .supports_vision = config->supports_vision,
        .image_remote_url_only = config->image_remote_url_only,
    };
}

bool claw_core_llm_config_ready(claw_core_state_t *core,
                                char *message,
                                size_t message_size)
{
    bool ready = false;
    const char *reason = NULL;

    if (!core || !message || message_size == 0) {
        return false;
    }

    message[0] = '\0';
    if (core->llm_lock) {
        xSemaphoreTake(core->llm_lock, portMAX_DELAY);
    }
    claw_llm_runtime_config_t runtime_config = runtime_config_from_core(&core->llm_config);
    if (!core->llm_config.backend_type || !core->llm_config.backend_type[0]) {
        reason = "LLM backend is not configured. Open the device settings page and select an LLM backend before chatting.";
    } else if (!claw_llm_backend_registry_contains(core->llm_config.backend_type)) {
        reason = "Unknown LLM backend type. Open the device settings page and select a supported LLM backend before chatting.";
    } else if (!core->llm_config.model || !core->llm_config.model[0]) {
        reason = "LLM model is not configured. Open the device settings page and set an LLM model before chatting.";
    } else if (core->llm_config.endpoint_provider &&
               core->llm_config.endpoint_provider[0] &&
               !claw_endpoint_provider_registry_contains(core->llm_config.endpoint_provider)) {
        reason = "Unknown LLM endpoint provider. Open the device settings page and select a supported endpoint provider before chatting.";
    } else if (!claw_llm_runtime_endpoint_is_configured(&runtime_config)) {
        reason = "LLM endpoint is not configured. Open the device settings page and configure its connection settings before chatting.";
    } else {
        ready = true;
    }
    if (!ready && reason) {
        strlcpy(message, reason, message_size);
    }
    if (core->llm_lock) {
        xSemaphoreGive(core->llm_lock);
    }
    return ready;
}

esp_err_t claw_core_llm_init(const claw_core_llm_config_t *config,
                             claw_llm_runtime_t **out_runtime,
                             char **out_error_message)
{
    claw_llm_runtime_config_t runtime_config;
    esp_err_t err;

    if (out_runtime) {
        *out_runtime = NULL;
    }
    if (out_error_message) {
        *out_error_message = NULL;
    }
    if (!config || !config->model || !out_runtime || !out_error_message) {
        return ESP_ERR_INVALID_ARG;
    }

    runtime_config = runtime_config_from_core(config);
    err = claw_llm_runtime_init(out_runtime, &runtime_config, out_error_message);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "init: runtime init failed err=0x%x", err);
    }
    return err;
}

static esp_err_t claw_core_llm_ensure_runtime_locked(claw_core_handle_t core,
                                                     char **out_error_message)
{
    if (!core || !out_error_message) {
        return ESP_ERR_INVALID_ARG;
    }
    if (core->llm_runtime) {
        return ESP_OK;
    }
    return claw_core_llm_init(&core->llm_config, &core->llm_runtime, out_error_message);
}

esp_err_t claw_core_llm_chat_messages(claw_core_handle_t core,
                                      const char *system_prompt,
                                      const char *session_id,
                                      cJSON *messages,
                                      const char *tools_json,
                                      uint32_t max_output_tokens,
                                      claw_core_llm_response_t *out_response,
                                      char **out_error_message)
{
    return claw_core_llm_chat_messages_with_images(core, system_prompt, session_id,
            messages, tools_json, max_output_tokens, NULL, -1, out_response, out_error_message);
}

esp_err_t claw_core_llm_chat_messages_with_images(claw_core_handle_t core,
                                      const char *system_prompt,
                                      const char *session_id,
                                      cJSON *messages,
                                      const char *tools_json,
                                      uint32_t max_output_tokens,
                                      const cJSON *image_input,
                                      int image_message_index,
                                      claw_core_llm_response_t *out_response,
                                      char **out_error_message)
{
    claw_llm_chat_request_t request = {0};
#if CLAW_CORE_LOG_FULL_LLM_REQUEST
    char *messages_json = NULL;
#endif

    if (!core) {
        if (out_error_message) {
            *out_error_message = dup_printf("LLM runtime is not initialized");
        }
        ESP_LOGE(TAG, "chat_messages: runtime is not initialized");
        return ESP_ERR_INVALID_STATE;
    }
    if (!system_prompt || !messages || !out_response || !out_error_message || !cJSON_IsArray(messages)) {
        return ESP_ERR_INVALID_ARG;
    }

    request.system_prompt = system_prompt;
    request.messages = messages;
    request.tools_json = tools_json;
    request.session_id = session_id;
    request.abort_flag = &core->inflight_abort;
    request.max_output_tokens = max_output_tokens;
    request.image_input = image_input;
    request.image_message_index = image_message_index;

#if CLAW_CORE_LOG_FULL_LLM_REQUEST
    messages_json = cJSON_PrintUnformatted(messages);
    if (messages_json) {
        ESP_LOGI(TAG, "llm_request system_prompt=%s", system_prompt);
        ESP_LOGI(TAG, "llm_request messages=%s", messages_json);
        ESP_LOGI(TAG, "llm_request tools=%s", tools_json ? tools_json : "[]");
        free(messages_json);
    } else {
        ESP_LOGE(TAG, "failed to render full LLM request messages");
    }
#endif

    if (core->llm_lock) {
        xSemaphoreTake(core->llm_lock, portMAX_DELAY);
    }
    uint32_t estimated_input = 0;
    uint32_t limited_output = 0;
    esp_err_t err;
    if (!claw_context_budget_fit(core->context_target_tokens, core->llm_config.max_tokens,
                                 max_output_tokens, system_prompt, messages, tools_json,
                                 image_input, &estimated_input, &limited_output)) {
        *out_error_message = dup_printf(
            "Estimated context exceeds the configured %u-token target. Start a new conversation "
            "or adjust the context budget in Memory settings. History is unchanged by the guard.",
            (unsigned)core->context_target_tokens);
        err = ESP_ERR_INVALID_SIZE;
    } else {
        request.max_output_tokens = limited_output;
        err = claw_core_llm_ensure_runtime_locked(core, out_error_message);
        if (err == ESP_OK) {
            /* Open a profiling sample only after the preflight succeeds. */
            if (claw_llm_profile_is_enabled()) {
                claw_llm_profile_request_begin(CLAW_LLM_SCOPE_PRODUCTION,
                                               (uint32_t)strlen(system_prompt), 0);
            }
            err = claw_llm_runtime_chat(core->llm_runtime, &request, out_response, out_error_message);
        }
    }
    if (core->llm_lock) {
        xSemaphoreGive(core->llm_lock);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "chat_messages: runtime chat failed err=0x%x", err);
    }
    return err;
}

esp_err_t claw_core_llm_infer_media(claw_core_handle_t core,
                                    const claw_llm_media_request_t *request,
                                    char **out_text,
                                    char **out_error_message)
{
    esp_err_t err;

    if (!core) {
        if (out_error_message) {
            *out_error_message = dup_printf("LLM runtime is not initialized");
        }
        ESP_LOGE(TAG, "infer_media: runtime is not initialized");
        return ESP_ERR_INVALID_STATE;
    }
    if (!request || !out_text || !out_error_message) {
        return ESP_ERR_INVALID_ARG;
    }
    if (core->llm_lock) {
        xSemaphoreTake(core->llm_lock, portMAX_DELAY);
    }
    err = claw_core_llm_ensure_runtime_locked(core, out_error_message);
    if (err == ESP_OK) {
        err = claw_llm_runtime_infer_media(core->llm_runtime, request, out_text, out_error_message);
    }
    if (core->llm_lock) {
        xSemaphoreGive(core->llm_lock);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "infer_media: runtime inference failed err=0x%x media_count=%zu",
                 err, request->media_count);
    }
    return err;
}

esp_err_t claw_core_llm_register_custom_backend(const claw_llm_custom_backend_registration_t *registration)
{
    esp_err_t err = claw_llm_register_custom_backend(registration);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "register_custom_backend: failed err=0x%x", err);
    }
    return err;
}

void claw_core_llm_response_free(claw_core_llm_response_t *response)
{
    claw_llm_response_free(response);
}


esp_err_t claw_core_generate_session_title(claw_core_handle_t core,
                                           const char *session_id,
                                           const char *user_text,
                                           char *out_title,
                                           size_t out_size)
{
    cJSON *messages = NULL;
    cJSON *message = NULL;
    claw_core_llm_response_t response = {0};
    char *error_message = NULL;
    esp_err_t err;

    if (!core || !session_id || !session_id[0] || !user_text || !user_text[0] ||
            !out_title || out_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    out_title[0] = '\0';
    messages = cJSON_CreateArray();
    message = cJSON_CreateObject();
    if (!messages || !message) {
        cJSON_Delete(messages);
        cJSON_Delete(message);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(message, "role", "user");
    cJSON_AddStringToObject(message, "content", user_text);
    cJSON_AddItemToArray(messages, message);
    char title_session[300];
    snprintf(title_session, sizeof(title_session), "session_title:%s", session_id);
    err = claw_core_llm_chat_messages(
        core,
        "Create a concise session title in the user's language. "
        "Use 2 to 5 words, no quotes, no punctuation at the end, no explanation.",
        title_session, messages, NULL, 128, &response, &error_message);
    cJSON_Delete(messages);
    if (err != ESP_OK) {
        free(error_message);
        claw_core_llm_response_free(&response);
        return err;
    }
    const char *text = response.text ? response.text : "";
    while (*text == ' ' || *text == '\n' || *text == '\t') text++;
    size_t n = strcspn(text, "\r\n");
    while (n && (text[n - 1] == ' ' || text[n - 1] == '"' || text[n - 1] == '\'')) n--;
    if (n >= out_size) n = out_size - 1;
    while (n && ((unsigned char)text[n] & 0xc0) == 0x80) n--;
    memcpy(out_title, text, n);
    out_title[n] = '\0';
    claw_core_llm_response_free(&response);
    free(error_message);
    if (!out_title[0]) return ESP_FAIL;
    return ESP_OK;
}
