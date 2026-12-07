/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "llm/claw_llm_runtime.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#define CLAW_LLM_DEFAULT_TIMEOUT_MS (120 * 1000)
#define CLAW_LLM_DEFAULT_MAX_TOKENS 8192
#define CLAW_LLM_DEFAULT_IMAGE_MAX_BYTES (512 * 1024)

struct claw_llm_runtime {
    claw_llm_runtime_config_t config;
    claw_llm_model_profile_t profile;
    claw_endpoint_handle_t endpoint;
    const claw_llm_backend_vtable_t *backend;
    void *backend_ctx;
};

static portMUX_TYPE s_diagnostics_mux = portMUX_INITIALIZER_UNLOCKED;
static claw_llm_runtime_diagnostics_t s_diagnostics;

static uint32_t size_to_u32(size_t value)
{
    return value > UINT32_MAX ? UINT32_MAX : (uint32_t)value;
}

static void record_request_result(bool success,
                                  const claw_llm_response_t *response,
                                  const char *error_message,
                                  int64_t started_us,
                                  size_t psram_free_before,
                                  size_t psram_free_after,
                                  size_t psram_largest_after)
{
    int64_t elapsed_us = esp_timer_get_time() - started_us;
    uint32_t duration_ms = elapsed_us > 0 ? size_to_u32((size_t)(elapsed_us / 1000)) : 0;
    uint64_t tokens = response && response->has_usage ? response->total_tokens : 0;
    time_t now = time(NULL);

    taskENTER_CRITICAL(&s_diagnostics_mux);
    s_diagnostics.has_request = true;
    s_diagnostics.last_success = success;
    s_diagnostics.last_tokens_available = response && response->has_usage;
    s_diagnostics.last_cost_available = response && response->cost_available;
    s_diagnostics.last_prompt_tokens = response && response->has_usage ? response->prompt_tokens : 0;
    s_diagnostics.last_completion_tokens = response && response->has_usage ? response->completion_tokens : 0;
    s_diagnostics.last_reasoning_tokens = response && response->has_usage ? response->reasoning_tokens : 0;
    s_diagnostics.last_duration_ms = duration_ms;
    s_diagnostics.last_psram_free_bytes = size_to_u32(psram_free_after);
    s_diagnostics.last_psram_largest_free_block_bytes = size_to_u32(psram_largest_after);
    s_diagnostics.last_cost_usd = response && response->cost_available ? response->cost_usd : 0.0;
    if (success) {
        uint64_t count = ++s_diagnostics.success_count;
        s_diagnostics.average_duration_ms = size_to_u32(
            (size_t)(((uint64_t)s_diagnostics.average_duration_ms * (count - 1) + duration_ms) / count));
        if (now > 1600000000) {
            s_diagnostics.last_success_unix_seconds = (int64_t)now;
        }
        s_diagnostics.last_error[0] = '\0';
        if (response && response->has_usage) {
            s_diagnostics.input_tokens_total += response->prompt_tokens;
            s_diagnostics.output_tokens_total += response->completion_tokens;
            s_diagnostics.reasoning_tokens_total += response->reasoning_tokens;
            s_diagnostics.all_tokens_total += tokens;
        }
    } else {
        s_diagnostics.failure_count++;
        strlcpy(s_diagnostics.last_error,
                error_message && error_message[0] ? error_message : "LLM request failed",
                sizeof(s_diagnostics.last_error));
    }
    taskEXIT_CRITICAL(&s_diagnostics_mux);

    if (response) {
        ((claw_llm_response_t *)response)->duration_ms = duration_ms;
        ((claw_llm_response_t *)response)->psram_free_before_bytes = size_to_u32(psram_free_before);
        ((claw_llm_response_t *)response)->psram_free_after_bytes = size_to_u32(psram_free_after);
        ((claw_llm_response_t *)response)->psram_largest_free_block_bytes = size_to_u32(psram_largest_after);
    }
}

static char *dup_or_null(const char *value)
{
    return value ? strdup(value) : NULL;
}

static bool string_is_empty(const char *value)
{
    return !value || value[0] == '\0';
}

static bool is_opencode_go_endpoint(const char *base_url)
{
    static const char prefix[] = "https://opencode.ai/inference/go/";

    return base_url && strncasecmp(base_url, prefix, sizeof(prefix) - 1) == 0;
}

static void runtime_config_free(claw_llm_runtime_config_t *config)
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

static esp_err_t runtime_config_copy(claw_llm_runtime_config_t *dst,
                                     const claw_llm_runtime_config_t *src)
{
    dst->api_key = dup_or_null(src->api_key);
    dst->backend_type = dup_or_null(src->backend_type);
    dst->endpoint_provider = dup_or_null(src->endpoint_provider);
    dst->model = dup_or_null(src->model);
    dst->base_url = dup_or_null(src->base_url);
    dst->auth_type = dup_or_null(src->auth_type);
    dst->max_tokens_field = dup_or_null(src->max_tokens_field);
    dst->reasoning_effort = dup_or_null(src->reasoning_effort);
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
        runtime_config_free(dst);
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

static claw_endpoint_config_t endpoint_config_from_runtime(const claw_llm_runtime_config_t *config)
{
    return (claw_endpoint_config_t) {
        .service = CLAW_ENDPOINT_SERVICE_LLM,
        .base_url = config->base_url,
        .api_key = config->api_key,
        .auth_type = config->auth_type,
    };
}

bool claw_llm_runtime_endpoint_is_configured(const claw_llm_runtime_config_t *config)
{
    const claw_llm_backend_registration_t *registration =
        config ? claw_llm_find_backend_registration(config->backend_type) : NULL;

    if (!registration) {
        return false;
    }
    claw_endpoint_config_t endpoint_config = endpoint_config_from_runtime(config);
    return claw_endpoint_is_configured(config->endpoint_provider, &endpoint_config);
}

static esp_err_t create_endpoint(claw_llm_runtime_t *runtime,
                                 char **out_error_message)
{
    claw_endpoint_config_t endpoint_config = endpoint_config_from_runtime(&runtime->config);
    esp_err_t err = claw_endpoint_create(runtime->config.endpoint_provider,
                                         &endpoint_config,
                                         &runtime->endpoint);

    if (err == ESP_ERR_INVALID_ARG) {
        *out_error_message = strdup("Invalid LLM endpoint settings");
    } else if (err != ESP_OK) {
        *out_error_message = strdup("Failed to create LLM endpoint");
    }
    return err;
}

esp_err_t claw_llm_runtime_init(claw_llm_runtime_t **out_runtime,
                                const claw_llm_runtime_config_t *config,
                                char **out_error_message)
{
    claw_llm_runtime_t *runtime;
    const claw_llm_backend_registration_t *backend_registration;
    esp_err_t err;

    if (out_runtime) {
        *out_runtime = NULL;
    }
    if (out_error_message) {
        *out_error_message = NULL;
    }
    if (!out_runtime || !config || !config->model ||
            !config->backend_type || !config->backend_type[0] || !out_error_message) {
        return ESP_ERR_INVALID_ARG;
    }

    backend_registration = claw_llm_find_backend_registration(config->backend_type);
    if (!backend_registration || !backend_registration->vtable) {
        *out_error_message = strdup("Unknown LLM backend type");
        return ESP_ERR_NOT_SUPPORTED;
    }

    runtime = calloc(1, sizeof(*runtime));
    if (!runtime) {
        *out_error_message = strdup("Out of memory allocating runtime");
        return ESP_ERR_NO_MEM;
    }

    err = runtime_config_copy(&runtime->config, config);
    if (err != ESP_OK) {
        free(runtime);
        *out_error_message = strdup("Out of memory copying runtime config");
        return err;
    }
    if (!runtime->config.timeout_ms) {
        runtime->config.timeout_ms = CLAW_LLM_DEFAULT_TIMEOUT_MS;
    }
    if (!runtime->config.max_tokens) {
        runtime->config.max_tokens = CLAW_LLM_DEFAULT_MAX_TOKENS;
    }
    if (!runtime->config.image_max_bytes) {
        runtime->config.image_max_bytes = CLAW_LLM_DEFAULT_IMAGE_MAX_BYTES;
    }
    if (string_is_empty(runtime->config.max_tokens_field)) {
        free((char *)runtime->config.max_tokens_field);
        runtime->config.max_tokens_field = dup_or_null(backend_registration->defaults.max_tokens_field);
    }
    if (!runtime->config.backend_type ||
            (backend_registration->defaults.max_tokens_field && !runtime->config.max_tokens_field)) {
        runtime_config_free(&runtime->config);
        free(runtime);
        *out_error_message = strdup("Out of memory finalizing runtime config");
        return ESP_ERR_NO_MEM;
    }

    runtime->profile.chat_path = backend_registration->defaults.chat_path ?
                                 backend_registration->defaults.chat_path : "";
    runtime->profile.max_tokens_field = runtime->config.max_tokens_field ?
                                        runtime->config.max_tokens_field : "";
    runtime->profile.supports_tools = runtime->config.supports_tools;
    runtime->profile.supports_vision = runtime->config.supports_vision;
    runtime->profile.image_remote_url_only = runtime->config.image_remote_url_only;
    runtime->backend = backend_registration->vtable;

    err = create_endpoint(runtime, out_error_message);
    if (err == ESP_OK) {
        const claw_llm_backend_config_t backend_config = {
            .model = runtime->config.model,
            .reasoning_effort = runtime->config.reasoning_effort,
            .timeout_ms = runtime->config.timeout_ms,
            .max_tokens = runtime->config.max_tokens,
            .image_max_bytes = runtime->config.image_max_bytes,
            .opencode_go = is_opencode_go_endpoint(runtime->config.base_url),
        };
        err = runtime->backend->init(&backend_config, &runtime->profile, runtime->endpoint,
                                     &runtime->backend_ctx, out_error_message);
    }
    if (err != ESP_OK) {
        claw_endpoint_delete(runtime->endpoint);
        runtime_config_free(&runtime->config);
        free(runtime);
        return err;
    }

    *out_runtime = runtime;
    return ESP_OK;
}

esp_err_t claw_llm_runtime_chat(claw_llm_runtime_t *runtime,
                                const claw_llm_chat_request_t *request,
                                claw_llm_response_t *out_response,
                                char **out_error_message)
{
    int64_t started_us;
    size_t psram_free_before;
    size_t psram_free_after;
    size_t psram_largest_after;
    esp_err_t err;

    if (!runtime || !runtime->backend || !runtime->backend->chat) {
        return ESP_ERR_INVALID_STATE;
    }

    started_us = esp_timer_get_time();
    psram_free_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    err = runtime->backend->chat(runtime->backend_ctx,
                                 &runtime->profile,
                                 request,
                                 out_response,
                                 out_error_message);
    psram_free_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    psram_largest_after = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    record_request_result(err == ESP_OK,
                          out_response,
                          out_error_message ? *out_error_message : NULL,
                          started_us,
                          psram_free_before,
                          psram_free_after,
                          psram_largest_after);
    return err;
}

esp_err_t claw_llm_runtime_infer_media(claw_llm_runtime_t *runtime,
                                       const claw_llm_media_request_t *request,
                                       char **out_text,
                                       char **out_error_message)
{
    int64_t started_us;
    size_t psram_free_before;
    size_t psram_free_after;
    size_t psram_largest_after;
    esp_err_t err;

    if (!runtime || !runtime->backend || !runtime->backend->infer_media) {
        return ESP_ERR_INVALID_STATE;
    }

    started_us = esp_timer_get_time();
    psram_free_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    err = runtime->backend->infer_media(runtime->backend_ctx,
                                        &runtime->profile,
                                        request,
                                        out_text,
                                        out_error_message);
    psram_free_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    psram_largest_after = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    record_request_result(err == ESP_OK,
                          NULL,
                          out_error_message ? *out_error_message : NULL,
                          started_us,
                          psram_free_before,
                          psram_free_after,
                          psram_largest_after);
    return err;
}

void claw_llm_runtime_get_diagnostics(claw_llm_runtime_diagnostics_t *out_snapshot)
{
    if (!out_snapshot) {
        return;
    }
    taskENTER_CRITICAL(&s_diagnostics_mux);
    *out_snapshot = s_diagnostics;
    taskEXIT_CRITICAL(&s_diagnostics_mux);
}

void claw_llm_runtime_deinit(claw_llm_runtime_t *runtime)
{
    if (!runtime) {
        return;
    }

    if (runtime->backend && runtime->backend->deinit) {
        runtime->backend->deinit(runtime->backend_ctx);
    }
    claw_endpoint_delete(runtime->endpoint);
    runtime_config_free(&runtime->config);
    free(runtime);
}

void claw_llm_response_free(claw_llm_response_t *response)
{
    size_t i;

    if (!response) {
        return;
    }

    free(response->text);
    free(response->reasoning_content);
    free(response->raw_message_json);
    free(response->finish_reason);
    for (i = 0; i < response->tool_call_count; i++) {
        free(response->tool_calls[i].id);
        free(response->tool_calls[i].name);
        free(response->tool_calls[i].arguments_json);
    }
    free(response->tool_calls);
    memset(response, 0, sizeof(*response));
}
