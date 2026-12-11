/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "llm/claw_llm_runtime.h"

#include "llm/claw_llm_profile.h"
#include "llm/claw_llm_reservation.h"
#include "llm/claw_llm_diag.h"
#include "llm/media/claw_media_pipeline.h"
#include "llm/backends/claw_llm_backend_openai_compatible.h"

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

/* Older than any plausible epoch timestamp; guards against a clock that is
 * still unset (the same cutoff the previous implementation used). */
#define CLAW_LLM_VALID_UNIX_SECONDS_THRESHOLD 1600000000

#define CLAW_LLM_SCOPE_COUNT ((size_t)CLAW_LLM_SCOPE_DIAGNOSTIC + 1)

struct claw_llm_runtime {
    claw_llm_runtime_config_t config;
    claw_llm_model_profile_t profile;
    claw_endpoint_handle_t endpoint;
    const claw_llm_backend_vtable_t *backend;
    void *backend_ctx;
};

static portMUX_TYPE s_diagnostics_mux = portMUX_INITIALIZER_UNLOCKED;
/* One accumulator per scope. Diagnostic (test panel) requests never change
 * the production counters, and production requests never change diagnostics. */
static claw_llm_runtime_diagnostics_t s_diagnostics[CLAW_LLM_SCOPE_COUNT];

static uint32_t size_to_u32(size_t value)
{
    return value > UINT32_MAX ? UINT32_MAX : (uint32_t)value;
}

const char *claw_llm_request_status_name(claw_llm_request_status_t status)
{
    switch (status) {
    case CLAW_LLM_REQUEST_NEVER:
        return "never";
    case CLAW_LLM_REQUEST_RUNNING:
        return "running";
    case CLAW_LLM_REQUEST_SUCCESS:
        return "success";
    case CLAW_LLM_REQUEST_INCOMPLETE:
        return "incomplete";
    case CLAW_LLM_REQUEST_CANCELLED:
        return "cancelled";
    case CLAW_LLM_REQUEST_TIMEOUT:
        return "timeout";
    case CLAW_LLM_REQUEST_ERROR:
        return "error";
    }
    return "never";
}

static claw_llm_scope_t request_scope(claw_llm_scope_t scope)
{
    /* Only the explicit diagnostic value is diagnostic: zero-init and stray
     * values stay in production so they cannot index outside the array. */
    return scope == CLAW_LLM_SCOPE_DIAGNOSTIC ? CLAW_LLM_SCOPE_DIAGNOSTIC
                                              : CLAW_LLM_SCOPE_PRODUCTION;
}

static int64_t request_deadline_us(uint32_t timeout_ms)
{
    return esp_timer_get_time() + (int64_t)timeout_ms * 1000;
}

static bool abort_requested(const volatile bool *abort_flag)
{
    return abort_flag && *abort_flag;
}

static void diagnostics_mark_running(claw_llm_scope_t scope)
{
    taskENTER_CRITICAL(&s_diagnostics_mux);
    s_diagnostics[scope].has_request = true;
    s_diagnostics[scope].last_status = CLAW_LLM_REQUEST_RUNNING;
    taskEXIT_CRITICAL(&s_diagnostics_mux);
}

/** Map a finished chat call to the schema statuses.
 *  An OK response carrying incomplete=true is INCOMPLETE, never SUCCESS. An
 *  observed abort flag wins even when the backend returned OK: the caller
 *  asked to stop, so the result must not be treated as usable. A request that
 *  ran past its per-call deadline is TIMEOUT even when the transport surfaced
 *  another error code. */
static claw_llm_request_status_t classify_chat_result(esp_err_t err,
                                                      const claw_llm_chat_request_t *request,
                                                      const claw_llm_response_t *response,
                                                      int64_t deadline_us)
{
    if (abort_requested(request->abort_flag) || err == CLAW_ENDPOINT_ERR_CANCELLED) {
        return CLAW_LLM_REQUEST_CANCELLED;
    }
    if (err == ESP_OK) {
        return response && response->incomplete ? CLAW_LLM_REQUEST_INCOMPLETE
                                               : CLAW_LLM_REQUEST_SUCCESS;
    }
    if (err == ESP_ERR_TIMEOUT || esp_timer_get_time() >= deadline_us) {
        return CLAW_LLM_REQUEST_TIMEOUT;
    }
    return CLAW_LLM_REQUEST_ERROR;
}

static claw_llm_request_status_t classify_media_result(esp_err_t err, int64_t deadline_us)
{
    if (err == ESP_OK) {
        return CLAW_LLM_REQUEST_SUCCESS;
    }
    if (err == ESP_ERR_TIMEOUT || esp_timer_get_time() >= deadline_us) {
        return CLAW_LLM_REQUEST_TIMEOUT;
    }
    return CLAW_LLM_REQUEST_ERROR;
}

static void record_request_result(claw_llm_scope_t scope,
                                  claw_llm_request_status_t status,
                                  const claw_llm_response_t *response,
                                  const char *error_message,
                                  int64_t started_us,
                                  size_t psram_free_before,
                                  size_t psram_free_after,
                                  size_t psram_largest_after)
{
    claw_llm_runtime_diagnostics_t *diag = &s_diagnostics[scope];
    int64_t elapsed_us = esp_timer_get_time() - started_us;
    uint32_t duration_ms = elapsed_us > 0 ? size_to_u32((size_t)(elapsed_us / 1000)) : 0;
    bool has_usage = response && response->has_usage;
    bool has_cost = response && response->cost_available;
    bool has_cached = response && response->cached_input_available;
    time_t now = time(NULL);

    taskENTER_CRITICAL(&s_diagnostics_mux);
    diag->has_request = true;
    diag->last_status = status;
    diag->last_success = status == CLAW_LLM_REQUEST_SUCCESS;
    diag->last_incomplete = response && response->incomplete;
    diag->last_tokens_available = has_usage;
    diag->last_cost_available = has_cost;
    diag->last_prompt_tokens = has_usage ? response->prompt_tokens : 0;
    diag->last_completion_tokens = has_usage ? response->completion_tokens : 0;
    diag->last_reasoning_tokens = has_usage ? response->reasoning_tokens : 0;
    /* Unknown stays unknown: 0 is only reported when the provider told us. */
    diag->last_cached_input_tokens = has_cached ? response->cached_input_tokens : 0;
    diag->last_duration_ms = duration_ms;
    diag->last_psram_free_before_bytes = size_to_u32(psram_free_before);
    diag->last_psram_free_bytes = size_to_u32(psram_free_after);
    diag->last_psram_largest_free_block_bytes = size_to_u32(psram_largest_after);
    diag->last_cost_usd = has_cost ? response->cost_usd : 0.0;
    diag->last_finish_reason[0] = '\0';
    if (response && response->finish_reason) {
        strlcpy(diag->last_finish_reason,
                response->finish_reason,
                sizeof(diag->last_finish_reason));
    }

    /* Tokens and cost were really consumed even when the response was
     * incomplete, so they are accumulated for every terminal status. Only
     * provider-reported values are counted; absence is never turned into 0. */
    if (has_usage) {
        diag->input_tokens_total += response->prompt_tokens;
        diag->output_tokens_total += response->completion_tokens;
        diag->reasoning_tokens_total += response->reasoning_tokens;
        diag->all_tokens_total += response->total_tokens;
        if (has_cached) {
            diag->cached_input_available = true;
            diag->cached_input_tokens_total += response->cached_input_tokens;
        }
    }
    if (has_cost) {
        diag->total_cost_usd += response->cost_usd;
        diag->total_cost_available = true;
    }

    switch (status) {
    case CLAW_LLM_REQUEST_SUCCESS: {
        uint64_t count = ++diag->success_count;

        diag->average_duration_ms = size_to_u32(
            (size_t)(((uint64_t)diag->average_duration_ms * (count - 1) + duration_ms) / count));
        if (now > CLAW_LLM_VALID_UNIX_SECONDS_THRESHOLD) {
            diag->last_success_unix_seconds = (int64_t)now;
        }
        diag->last_error[0] = '\0';
        break;
    }
    case CLAW_LLM_REQUEST_INCOMPLETE:
        diag->incomplete_count++;
        diag->last_error[0] = '\0';
        break;
    case CLAW_LLM_REQUEST_CANCELLED:
        diag->cancelled_count++;
        diag->last_error[0] = '\0';
        break;
    case CLAW_LLM_REQUEST_TIMEOUT:
        diag->timeout_count++;
        diag->last_error[0] = '\0';
        break;
    case CLAW_LLM_REQUEST_ERROR:
    default:
        diag->failure_count++;
        strlcpy(diag->last_error,
                error_message && error_message[0] ? error_message : "LLM request failed",
                sizeof(diag->last_error));
        break;
    }
    taskEXIT_CRITICAL(&s_diagnostics_mux);

    if (response) {
        claw_llm_response_t *mutable_response = (claw_llm_response_t *)response;

        mutable_response->duration_ms = duration_ms;
        mutable_response->psram_free_before_bytes = size_to_u32(psram_free_before);
        mutable_response->psram_free_after_bytes = size_to_u32(psram_free_after);
        mutable_response->psram_largest_free_block_bytes = size_to_u32(psram_largest_after);
        if (status == CLAW_LLM_REQUEST_CANCELLED) {
            mutable_response->cancelled = true;
        }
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
    } else if (err == ESP_ERR_NOT_FOUND) {
        *out_error_message = strdup("Unknown LLM endpoint provider");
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


#define CLAW_LLM_CONTEXT_MAX_BYTES (4U * 1024U * 1024U)
#define CLAW_LLM_CONTEXT_HEADROOM (192U * 1024U)
#define CLAW_LLM_CONTEXT_LARGEST_HEADROOM (128U * 1024U)

static size_t size_add_sat(size_t a, size_t b)
{
    return a > SIZE_MAX - b ? SIZE_MAX : a + b;
}

/* Upper-bound estimate of the JSON tree that cJSON will allocate for the
 * request. It is deliberately cheap and does not serialize anything. */
static size_t json_string_bound(const char *text)
{
    if (!text) return 4;
    const size_t len = strlen(text);
    /* cJSON may escape control characters as six-byte \u00XX sequences. */
    if (len > (SIZE_MAX - 8) / 6) return SIZE_MAX;
    return len * 6 + 8;
}

static size_t cjson_estimate(const cJSON *item, unsigned depth)
{
    if (!item) return 32;
    if (depth > 64) return SIZE_MAX; /* reject pathological nesting */
    size_t total = 32; /* node header + allocator slack */
    if (cJSON_IsString(item) || cJSON_IsRaw(item)) {
        return size_add_sat(total, json_string_bound(item->valuestring));
    }
    if (cJSON_IsNumber(item)) return 64;
    if (cJSON_IsBool(item) || cJSON_IsNull(item)) return 32;
    for (const cJSON *child = item->child; child; child = child->next) {
        total = size_add_sat(total, 32); /* member separator/bookkeeping */
        if (child->string) {
            total = size_add_sat(total, json_string_bound(child->string));
        }
        total = size_add_sat(total, cjson_estimate(child, depth + 1));
        if (total == SIZE_MAX) break;
    }
    return total;
}

static size_t estimate_text_request(const claw_llm_chat_request_t *request)
{
    size_t total = 4096; /* envelope, model, role and usage fields */
    total = size_add_sat(total, json_string_bound(request->system_prompt));
    total = size_add_sat(total, json_string_bound(request->tools_json));
    total = size_add_sat(total, cjson_estimate(request->messages, 0));
    return total;
}

static size_t estimate_media_request(const claw_llm_runtime_t *runtime,
                                     const claw_llm_media_request_t *request)
{
    size_t total = 4096;
    total = size_add_sat(total, json_string_bound(request->system_prompt));
    total = size_add_sat(total, json_string_bound(request->user_prompt));
    for (size_t i = 0; i < request->media_count; i++) {
        const claw_media_asset_t *asset = &request->media[i];
        size_t raw = asset->byte_count;
        if (!raw && asset->path) raw = runtime->config.image_max_bytes;
        /* Compute ceil(raw/3)*4 without overflowing on multiplication. */
        size_t encoded = SIZE_MAX;
        if (raw <= SIZE_MAX - 2) {
            const size_t groups = raw / 3;
            const size_t rem = raw % 3;
            if (groups <= (SIZE_MAX - 4) / 4) {
                encoded = groups * 4 + (rem ? 4 : 0);
            }
        }
        total = size_add_sat(total, size_add_sat(encoded, 512));
    }
    return total;
}

static esp_err_t check_context_budget(size_t estimated, char **out_error_message)
{
    if (estimated > CLAW_LLM_CONTEXT_MAX_BYTES) {
        if (out_error_message) *out_error_message = strdup("LLM context exceeds the 4 MiB limit");
        return ESP_ERR_INVALID_SIZE;
    }
    size_t free_bytes = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    if (!free_bytes) {
        free_bytes = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    size_t required = size_add_sat(size_add_sat(estimated, estimated), CLAW_LLM_CONTEXT_HEADROOM);
    if (required > free_bytes ||
            size_add_sat(estimated, CLAW_LLM_CONTEXT_LARGEST_HEADROOM) > largest) {
        if (out_error_message) {
            *out_error_message = strdup("LLM context does not fit the available memory budget");
        }
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static esp_err_t claw_llm_runtime_chat_impl(claw_llm_runtime_t *runtime,
                                const claw_llm_chat_request_t *request,
                                claw_llm_response_t *out_response,
                                char **out_error_message)
{
    claw_llm_scope_t scope;
    claw_llm_request_status_t status;
    int64_t started_us;
    int64_t deadline_us;
    size_t psram_free_before;
    size_t psram_free_after;
    size_t psram_largest_after;
    uint32_t internal_free_before = 0;
    bool profiling;
    esp_err_t err;

    if (!runtime || !runtime->backend || !runtime->backend->chat) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!request) {
        return ESP_ERR_INVALID_ARG;
    }

    scope = request_scope(request->scope);
    size_t estimated = estimate_text_request(request);
    if (request->image_input) {
        if (!runtime->profile.supports_vision || runtime->profile.image_remote_url_only ||
                strcmp(runtime->backend->id, CLAW_LLM_BACKEND_OPENAI_COMPATIBLE_ID) != 0) {
            if (out_error_message) *out_error_message = strdup("Vision unavailable for local attachments on the active backend");
            return ESP_ERR_NOT_SUPPORTED;
        }
        const cJSON *paths = cJSON_GetObjectItemCaseSensitive(request->image_input, "paths");
        const char *prompt = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request->image_input, "prompt"));
        if (!prompt || request->image_message_index < 0 ||
                request->image_message_index >= cJSON_GetArraySize(request->messages)) {
            if (out_error_message) *out_error_message = strdup("Invalid image attachment message");
            return ESP_ERR_INVALID_ARG;
        }
        size_t raw_bytes = 0;
        err = claw_media_validate_web_images(paths, runtime->config.image_max_bytes, &raw_bytes,
                                             out_error_message);
        if (err != ESP_OK) return err;
        estimated = size_add_sat(estimated, ((raw_bytes + 2U) / 3U) * 4U + 2048U);
        estimated = size_add_sat(estimated, strlen(prompt) * 6U);
    }
    err = check_context_budget(estimated, out_error_message);
    if (err != ESP_OK) return err;
    claw_llm_diag_checkpoint(40, request->messages ? (uint32_t)cJSON_GetArraySize(request->messages) : 0);
    deadline_us = request_deadline_us(runtime->config.timeout_ms);
    diagnostics_mark_running(scope);

    started_us = esp_timer_get_time();
    /* Optional profiling side channel (off by default): one predictable branch
     * on the normal path. Internal/PSRAM free sizes are instant values, not
     * peaks; the profile module and the status API document the granularity.
     * The agent loop may already have opened this sample with the request
     * sizes, so the begin here may merge into it instead of restarting it. */
    profiling = claw_llm_profile_is_enabled();
    if (profiling) {
        internal_free_before = size_to_u32(
                                   heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        claw_llm_profile_request_begin(scope, 0, 0);
    }
    psram_free_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (abort_requested(request->abort_flag)) {
        /* Poll before the call too: the transport also polls while doing I/O. */
        err = CLAW_ENDPOINT_ERR_CANCELLED;
        if (out_error_message) {
            *out_error_message = strdup("LLM request was cancelled before it was sent");
        }
    } else {
        err = runtime->backend->chat(runtime->backend_ctx,
                                     &runtime->profile,
                                     request,
                                     out_response,
                                     out_error_message);
    }
    psram_free_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    psram_largest_after = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    status = classify_chat_result(err, request, out_response, deadline_us);
    if (profiling) {
        int64_t elapsed_us = esp_timer_get_time() - started_us;
        uint32_t internal_free_after = size_to_u32(
                                           heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

        /* request_end() reads the PSRAM heap watermark and largest free block
         * at commit time: the allocator lock must not be taken inside the
         * profiler's ring critical section, so those two reads live there
         * instead of here (a few microseconds later, same request). */
        claw_llm_profile_request_end(status,
                                     elapsed_us > 0 ? size_to_u32((size_t)(elapsed_us / 1000)) : 0,
                                     internal_free_before,
                                     internal_free_after,
                                     size_to_u32(psram_free_before),
                                     size_to_u32(psram_free_after));
    }
    record_request_result(scope,
                          status,
                          out_response,
                          out_error_message ? *out_error_message : NULL,
                          started_us,
                          psram_free_before,
                          psram_free_after,
                          psram_largest_after);
    return err;
}

static esp_err_t claw_llm_runtime_infer_media_impl(claw_llm_runtime_t *runtime,
                                       const claw_llm_media_request_t *request,
                                       char **out_text,
                                       char **out_error_message)
{
    claw_llm_scope_t scope;
    claw_llm_request_status_t status;
    int64_t started_us;
    int64_t deadline_us;
    size_t psram_free_before;
    size_t psram_free_after;
    size_t psram_largest_after;
    esp_err_t err;

    if (!runtime || !runtime->backend || !runtime->backend->infer_media) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!request) {
        return ESP_ERR_INVALID_ARG;
    }

    scope = request_scope(request->scope);
    err = check_context_budget(estimate_media_request(runtime, request), out_error_message);
    if (err != ESP_OK) return err;
    claw_llm_diag_checkpoint(46, 0);
    deadline_us = request_deadline_us(runtime->config.timeout_ms);
    diagnostics_mark_running(scope);

    started_us = esp_timer_get_time();
    psram_free_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    err = runtime->backend->infer_media(runtime->backend_ctx,
                                        &runtime->profile,
                                        request,
                                        out_text,
                                        out_error_message);
    psram_free_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    psram_largest_after = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    status = classify_media_result(err, deadline_us);
    record_request_result(scope,
                          status,
                          NULL,
                          out_error_message ? *out_error_message : NULL,
                          started_us,
                          psram_free_before,
                          psram_free_after,
                          psram_largest_after);
    return err;
}

esp_err_t claw_llm_runtime_get_diagnostics(claw_llm_scope_t scope,
                                           claw_llm_runtime_diagnostics_t *out_snapshot)
{
    if (!out_snapshot) {
        return ESP_ERR_INVALID_ARG;
    }
    if (scope != CLAW_LLM_SCOPE_PRODUCTION && scope != CLAW_LLM_SCOPE_DIAGNOSTIC) {
        memset(out_snapshot, 0, sizeof(*out_snapshot));
        return ESP_ERR_INVALID_ARG;
    }
    taskENTER_CRITICAL(&s_diagnostics_mux);
    *out_snapshot = s_diagnostics[scope];
    taskEXIT_CRITICAL(&s_diagnostics_mux);
    return ESP_OK;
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


static esp_err_t reserve_for_request(claw_llm_scope_t scope, char **out_error_message)
{
    uint32_t timeout_ms = scope == CLAW_LLM_SCOPE_DIAGNOSTIC ? 0U : 2000U;
    esp_err_t err = claw_llm_heavy_acquire(timeout_ms);
    if (err != ESP_OK && out_error_message) {
        *out_error_message = strdup(err == ESP_ERR_TIMEOUT
            ? "Another memory-heavy operation is active"
            : "Could not reserve memory for the LLM request");
    }
    return err;
}

esp_err_t claw_llm_runtime_chat(claw_llm_runtime_t *runtime,
                                const claw_llm_chat_request_t *request,
                                claw_llm_response_t *out_response,
                                char **out_error_message)
{
    esp_err_t err = reserve_for_request(request ? request->scope : CLAW_LLM_SCOPE_PRODUCTION,
                                        out_error_message);
    if (err != ESP_OK) return err;
    err = claw_llm_runtime_chat_impl(runtime, request, out_response, out_error_message);
    claw_llm_heavy_release();
    return err;
}

esp_err_t claw_llm_runtime_infer_media(claw_llm_runtime_t *runtime,
                                       const claw_llm_media_request_t *request,
                                       char **out_text,
                                       char **out_error_message)
{
    esp_err_t err = reserve_for_request(request ? request->scope : CLAW_LLM_SCOPE_PRODUCTION,
                                        out_error_message);
    if (err != ESP_OK) return err;
    err = claw_llm_runtime_infer_media_impl(runtime, request, out_text, out_error_message);
    claw_llm_heavy_release();
    return err;
}
