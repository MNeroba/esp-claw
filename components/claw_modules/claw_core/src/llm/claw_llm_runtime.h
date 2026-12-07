/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "claw_endpoint.h"
#include "llm/claw_llm_types.h"

typedef struct claw_llm_runtime claw_llm_runtime_t;

typedef struct {
    const char *id;
    /* `config` is borrowed for this call; copy retained strings.
     * `endpoint` is owned by the runtime and outlives the backend context. */
    esp_err_t (*init)(const claw_llm_backend_config_t *config,
                      const claw_llm_model_profile_t *profile,
                      claw_endpoint_handle_t endpoint,
                      void **out_backend_ctx,
                      char **out_error_message);
    esp_err_t (*chat)(void *backend_ctx,
                      const claw_llm_model_profile_t *profile,
                      const claw_llm_chat_request_t *request,
                      claw_llm_response_t *out_response,
                      char **out_error_message);
    esp_err_t (*infer_media)(void *backend_ctx,
                             const claw_llm_model_profile_t *profile,
                             const claw_llm_media_request_t *request,
                             char **out_text,
                             char **out_error_message);
    void (*deinit)(void *backend_ctx);
} claw_llm_backend_vtable_t;

typedef struct {
    const char *chat_path;
    const char *max_tokens_field;
} claw_llm_backend_defaults_t;

typedef struct {
    bool has_request;
    /** True only for the last request classified as CLAW_LLM_REQUEST_SUCCESS.
     *  Incomplete, cancelled and timed-out requests are not successes. */
    bool last_success;
    bool last_tokens_available;
    bool last_cost_available;
    /** True once any request reported a cost; total_cost_usd is unknown until then. */
    bool total_cost_available;
    bool last_incomplete;
    /** True once a provider reported cached input tokens for this runtime.
     *  While false, cached_input_tokens_total is unknown, not zero. */
    bool cached_input_available;
    claw_llm_request_status_t last_status;
    /** Counters are split per terminal status: success + failure (error) +
     *  incomplete + cancelled + timeout is the number of finished requests. */
    uint64_t success_count;
    uint64_t failure_count;
    uint64_t incomplete_count;
    uint64_t cancelled_count;
    uint64_t timeout_count;
    uint64_t input_tokens_total;
    uint64_t output_tokens_total;
    uint64_t reasoning_tokens_total;
    uint64_t cached_input_tokens_total;
    uint64_t all_tokens_total;
    uint32_t last_prompt_tokens;
    uint32_t last_completion_tokens;
    uint32_t last_reasoning_tokens;
    uint32_t last_cached_input_tokens;
    uint32_t last_duration_ms;
    /** Arithmetic mean over successful requests only, as before. */
    uint32_t average_duration_ms;
    uint32_t last_psram_free_before_bytes;
    uint32_t last_psram_free_bytes;
    uint32_t last_psram_largest_free_block_bytes;
    int64_t last_success_unix_seconds;
    double last_cost_usd;
    double total_cost_usd;
    char last_finish_reason[16];
    char last_error[160];
} claw_llm_runtime_diagnostics_t;

typedef struct {
    const char *id;
    const claw_llm_backend_vtable_t *vtable;
    claw_llm_backend_defaults_t defaults;
} claw_llm_backend_registration_t;

typedef claw_llm_backend_registration_t claw_llm_custom_backend_registration_t;

esp_err_t claw_llm_runtime_init(claw_llm_runtime_t **out_runtime,
                                const claw_llm_runtime_config_t *config,
                                char **out_error_message);
/** @brief Check whether the selected endpoint provider accepts the connection settings. */
bool claw_llm_runtime_endpoint_is_configured(const claw_llm_runtime_config_t *config);
esp_err_t claw_llm_runtime_chat(claw_llm_runtime_t *runtime,
                                const claw_llm_chat_request_t *request,
                                claw_llm_response_t *out_response,
                                char **out_error_message);
esp_err_t claw_llm_runtime_infer_media(claw_llm_runtime_t *runtime,
                                       const claw_llm_media_request_t *request,
                                       char **out_text,
                                       char **out_error_message);
/** @brief Snapshot the request statistics of one scope.
 *
 *  Production and diagnostic requests have independent accumulators; a
 *  diagnostic request never changes the production snapshot.
 *
 *  @param scope        CLAW_LLM_SCOPE_PRODUCTION or CLAW_LLM_SCOPE_DIAGNOSTIC.
 *  @param out_snapshot Plain struct (no owned pointers); zeroed and filled.
 *  @return ESP_OK, or ESP_ERR_INVALID_ARG for a NULL/invalid argument.
 */
esp_err_t claw_llm_runtime_get_diagnostics(claw_llm_scope_t scope,
                                           claw_llm_runtime_diagnostics_t *out_snapshot);
void claw_llm_runtime_deinit(claw_llm_runtime_t *runtime);

esp_err_t claw_llm_register_custom_backend(const claw_llm_custom_backend_registration_t *registration);
const claw_llm_backend_registration_t *claw_llm_find_backend_registration(const char *id);
const claw_llm_backend_vtable_t *claw_llm_find_custom_backend(const char *id);
void claw_llm_response_free(claw_llm_response_t *response);
