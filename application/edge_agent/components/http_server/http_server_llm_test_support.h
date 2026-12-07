/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "app_config.h"
#include "cJSON.h"
#include "esp_err.h"
#include "llm/claw_llm_types.h"

extern const char HTTP_SERVER_LLM_TEST_SYSTEM_PROMPT[];
extern const char HTTP_SERVER_LLM_TEST_CONNECTION_PROMPT[];
extern const char HTTP_SERVER_LLM_TEST_TOOLS_PROMPT[];
extern const char HTTP_SERVER_LLM_TEST_VISION_PROMPT[];
extern const char HTTP_SERVER_LLM_TEST_TOOLS_JSON[];

/** Build a one-element messages array with a user prompt; caller owns it. */
esp_err_t http_server_llm_test_make_user_messages(const char *prompt, cJSON **out_messages);

/**
 * @brief Build the follow-up turn of the tool round trip.
 *
 * Includes the original user prompt, the assistant message reconstructed from
 * the raw provider message (or from the parsed tool call) and the tool result.
 * Returns NULL on allocation failure.
 */
cJSON *http_server_llm_test_build_tool_followup_messages(
    const claw_llm_response_t *response,
    const claw_llm_tool_call_t *call);

/**
 * @brief Validate the first tool turn.
 *
 * @param[out] out_call  Borrowed tool call when valid.
 * @return NULL when valid, otherwise a short static reason.
 */
const char *http_server_llm_test_validate_tool_call(
    const claw_llm_response_t *response,
    const claw_llm_tool_call_t **out_call);

/** Case-insensitive marker match ignoring punctuation and whitespace. */
bool http_server_llm_test_text_contains_marker(const char *text, const char *marker);

/** Case-insensitive substring search over a marker list. */
bool http_server_llm_test_message_contains_any(const char *message,
                                               const char *const *markers,
                                               size_t count);

/**
 * @brief Redact credentials and payload fragments from a provider error.
 *
 * Masks configured secrets, token-like patterns and URL userinfo, then drops
 * anything that looks like a JSON/HTML payload fragment. The result never
 * exceeds out_size - 1 characters.
 */
void sanitize_error_message(const app_config_t *config,
                            const char *input,
                            char *out,
                            size_t out_size);
