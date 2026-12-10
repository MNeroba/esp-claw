/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "cJSON.h"
#include "esp_err.h"
#include "mcp_mdns.h"

/**
 * @file cap_mcp_client_priv.h
 * @brief Internal helpers used by the cap_mcp_client capability callbacks.
 *
 * These functions parse capability input JSON, perform MCP HTTP client
 * operations or mDNS discovery, and return heap-owned cJSON results to the
 * caller. They are internal to the component and are not part of the public
 * application API.
 */

/**
 * @brief Call remote MCP `tools/list` over HTTP via mcp-c-sdk (`esp_mcp_mgr_post_tools_list`).
 *
 * @param input_json JSON object with required `"server_url"` (string). Optional: `"endpoint"`
 *                   (defaults to `MCP_MDNS_DEFAULT_ENDPOINT`), `"cursor"` for pagination
 *                   (at most `CAP_MCP_CURSOR_MAX` bytes).
 * @param result_out On success, receives a heap-allocated `cJSON` object with the validated
 *                   method-specific result (caller must free with `cJSON_Delete`). Set to NULL
 *                   on entry. A result without a `tools` array is rejected as malformed
 *                   (`ESP_ERR_INVALID_RESPONSE`), not reported as an empty list.
 *
 * @return ESP_OK on success; `ESP_ERR_INVALID_ARG` if JSON or pointers are invalid;
 *         `ESP_ERR_INVALID_RESPONSE` if the SDK payload is not valid JSON or lacks the
 *         required `tools` array; other codes from the MCP manager or transport on failure.
 */
esp_err_t cap_mcp_list_remote_tools(const char *input_json, cJSON **result_out);

/**
 * @brief Call remote MCP `tools/call` over HTTP via mcp-c-sdk (`esp_mcp_mgr_post_tools_call`).
 *
 * @param input_json JSON object with required `"server_url"` and `"tool_name"` (strings).
 *                   Optional: `"endpoint"` (defaults to `MCP_MDNS_DEFAULT_ENDPOINT`),
 *                   `"arguments"` (object; omitted becomes `{}`; a present non-object is
 *                   rejected).
 * @param result_out On success, receives a heap-allocated `cJSON` object with the validated
 *                   method-specific result (caller must free with `cJSON_Delete`). Set to NULL
 *                   on entry. A result with neither a `content` array nor a
 *                   `structuredContent` object, or with malformed content blocks, is rejected
 *                   as `ESP_ERR_INVALID_RESPONSE`; it is never reported as an empty result.
 *
 * @return ESP_OK on success; `ESP_ERR_INVALID_ARG` / `ESP_ERR_NO_MEM` on parse or allocation
 *         failure; `ESP_ERR_INVALID_RESPONSE` for a malformed result object; other codes from
 *         the MCP manager or transport on failure.
 */
esp_err_t cap_mcp_call_remote_tool(const char *input_json, cJSON **result_out);

/**
 * @brief Discover MCP HTTP services on the LAN via mDNS (`mcp_mdns_query_devices`).
 *
 * Optionally merges in the local device when the onboard MCP server is running (see
 * `mcp_mdns_get_config`).
 *
 * @param input_json Optional; NULL or empty uses defaults. Otherwise a JSON object with
 *                   optional `"timeout_ms"` (positive int) and `"include_self"` (bool).
 * @param result_out On success, receives a heap-allocated `cJSON` summary (typically
 *                   `count` and `devices`; caller must free with `cJSON_Delete`).
 *                   Set to NULL on entry.
 *
 * @return ESP_OK on success; `ESP_ERR_INVALID_ARG` if `result_out` is NULL or JSON is invalid.
 */
esp_err_t cap_mcp_discover_services(const char *input_json, cJSON **result_out);
