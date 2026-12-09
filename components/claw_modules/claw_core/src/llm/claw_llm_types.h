/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "claw_endpoint.h"
#include "esp_err.h"

typedef enum {
    CLAW_MEDIA_ASSET_KIND_LOCAL_PATH = 0,
    CLAW_MEDIA_ASSET_KIND_REMOTE_URL = 1,
    CLAW_MEDIA_ASSET_KIND_INLINE_BYTES = 2,
} claw_media_asset_kind_t;

/** Terminal state of the most recent LLM request.
 *  "running" is reported while a backend call is in flight; a request that
 *  returns finish_reason=length is incomplete and is never success. */
typedef enum {
    CLAW_LLM_REQUEST_NEVER = 0,
    CLAW_LLM_REQUEST_RUNNING,
    CLAW_LLM_REQUEST_SUCCESS,
    CLAW_LLM_REQUEST_INCOMPLETE,
    CLAW_LLM_REQUEST_CANCELLED,
    CLAW_LLM_REQUEST_TIMEOUT,
    CLAW_LLM_REQUEST_ERROR,
} claw_llm_request_status_t;

/** "never", "running", "success", "incomplete", "cancelled", "timeout", "error" */
const char *claw_llm_request_status_name(claw_llm_request_status_t status);

/** Statistics scope. Zero-initialized requests are production requests; only
 *  the LLM test panel submits diagnostic requests, which never touch the
 *  production counters. */
typedef enum {
    CLAW_LLM_SCOPE_PRODUCTION = 0,
    CLAW_LLM_SCOPE_DIAGNOSTIC = 1,
} claw_llm_scope_t;

typedef enum {
    CLAW_MEDIA_PREPARED_KIND_DATA_URL = 0,
    CLAW_MEDIA_PREPARED_KIND_REMOTE_URL = 1,
} claw_media_prepared_kind_t;

typedef struct {
    claw_media_asset_kind_t kind;
    const char *path;
    const char *url;
    const uint8_t *bytes;
    size_t byte_count;
    const char *mime_type;
} claw_media_asset_t;

typedef struct {
    claw_media_prepared_kind_t kind;
    char *payload;
    char mime_type[32];
    size_t original_size;
} claw_media_prepared_t;

typedef struct {
    const char *chat_path;
    const char *max_tokens_field;
    bool supports_tools;
    bool supports_vision;
    bool image_remote_url_only;
} claw_llm_model_profile_t;

/** Protocol/model settings only; connection settings belong to the endpoint. */
typedef struct {
    const char *model;
    const char *reasoning_effort;
    uint32_t timeout_ms;
    uint32_t max_tokens;
    size_t image_max_bytes;
    bool opencode_go;
} claw_llm_backend_config_t;

typedef struct {
    const char *api_key;
    const char *backend_type;
    const char *endpoint_provider;
    const char *model;
    const char *base_url;
    const char *auth_type;
    const char *max_tokens_field;
    const char *reasoning_effort;
    uint32_t timeout_ms;
    uint32_t max_tokens;
    size_t image_max_bytes;
    bool supports_tools;
    bool supports_vision;
    bool image_remote_url_only;
} claw_llm_runtime_config_t;

typedef struct {
    char *id;
    char *name;
    char *arguments_json;
} claw_llm_tool_call_t;

typedef struct {
    char *text;
    char *reasoning_content;
    char *raw_message_json;
    char *finish_reason;
    claw_llm_tool_call_t *tool_calls;
    size_t tool_call_count;
    bool incomplete;
    /** The request was aborted through the request's abort_flag. */
    bool cancelled;
    bool has_usage;
    bool cost_available;
    /** The provider reported prompt_tokens_details.cached_tokens (or the
     *  Anthropic equivalent). When false, cached_input_tokens is unknown and
     *  must not be reported as 0. */
    bool cached_input_available;
    uint32_t prompt_tokens;
    uint32_t completion_tokens;
    uint32_t reasoning_tokens;
    uint32_t cached_input_tokens;
    uint64_t total_tokens;
    double cost_usd;
    uint32_t duration_ms;
    uint32_t psram_free_before_bytes;
    uint32_t psram_free_after_bytes;
    uint32_t psram_largest_free_block_bytes;
} claw_llm_response_t;

typedef struct {
    const char *system_prompt;
    cJSON *messages;
    const char *tools_json;
    const char *session_id;
    volatile bool *abort_flag;
    claw_llm_scope_t scope;
    /* Optional per-request output cap (never raises the configured limit). */
    uint32_t max_output_tokens;
    const cJSON *image_input;
    int image_message_index;
} claw_llm_chat_request_t;

typedef struct {
    const char *system_prompt;
    const char *user_prompt;
    const char *session_id;
    const claw_media_asset_t *media;
    size_t media_count;
    claw_llm_scope_t scope;
} claw_llm_media_request_t;

typedef struct {
    const char *name;
    const char *value;
} claw_llm_http_header_t;

typedef struct {
    const char *url;
    const char *body;
    const claw_endpoint_request_t *endpoint_request;
    uint32_t timeout_ms;
    volatile bool *abort_flag;
    const claw_llm_http_header_t *headers;
    size_t header_count;
} claw_llm_http_json_request_t;

typedef struct {
    char *body;
    int status_code;
} claw_llm_http_response_t;
