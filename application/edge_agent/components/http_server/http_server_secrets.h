/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Single source of truth for NVS-backed credential fields.
 *
 * Add a new secret here once; config GET masking, config POST
 * keep-placeholder handling and diagnostic redaction all derive from this
 * list. Keep it in sync with the field table in
 * app_config/app_config_validate.c and the Web UI's SECRET_CONFIG_FIELDS.
 */
#define HTTP_SERVER_SECRET_CONFIG_FIELDS(X) \
    X(wifi_password) \
    X(ap_password) \
    X(llm_api_key) \
    X(tg_bot_token) \
    X(search_brave_key) \
    X(search_tavily_key)

/*
 * Not credentials: llm_base_url and tg_admin_user_id are editable settings
 * identifiers. llm_base_url is still checked separately as credential-bearing
 * when provider error text is redacted, because it can embed URL userinfo.
 */

/*
 * Fully redacted presentation of a configured secret. It reveals neither the
 * value nor its length nor a prefix/suffix. The all-asterisk form is also what
 * config POST recognises as "keep the stored secret".
 */
#define HTTP_SERVER_SECRET_PLACEHOLDER     "********"
#define HTTP_SERVER_SECRET_PLACEHOLDER_LEN 8

/** @brief True when name is one of HTTP_SERVER_SECRET_CONFIG_FIELDS. */
bool http_server_config_field_is_secret(const char *name);

/** @brief True when a submitted value is a presentation placeholder.
 *
 * A non-empty all-asterisk value (including a placeholder truncated by a
 * smaller output buffer) must be treated as "keep the stored secret" and
 * never persisted as a new credential. The empty string is not a placeholder;
 * it is the explicit clear request.
 */
bool http_server_secret_is_placeholder(const char *value);

/** @brief Write the non-secret presentation of a stored secret.
 *
 * NULL or empty input produces an empty string (unconfigured). Any non-empty
 * input produces only '*' characters, never bytes copied from the input:
 * the full placeholder when out_size is large enough, otherwise as many '*'
 * as fit (possibly an empty string when out_size == 1). No error path can
 * expose the input.
 *
 * @param value      Stored secret; may be NULL.
 * @param out        Destination buffer; may be NULL only when out_size is 0.
 * @param out_size   Destination capacity in bytes.
 */
void http_server_secret_present(const char *value, char *out, size_t out_size);

#ifdef __cplusplus
}
#endif
