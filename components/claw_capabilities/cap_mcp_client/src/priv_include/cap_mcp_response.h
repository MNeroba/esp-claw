/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"
#include "esp_err.h"

/**
 * @file cap_mcp_response.h
 * @brief Bounded, method-aware validation and presentation of MCP result objects.
 *
 * mcp-c-sdk delivers the JSON-RPC `result` object (not the enclosing envelope)
 * to the response callback for successful requests. These helpers therefore
 * validate the result shape expected by each outbound method instead of
 * treating any JSON object as success. They do not touch the transport, the
 * policy or the discovery parser.
 *
 * Presented output is always NUL terminated and always ends with an explicit
 * ASCII status line:
 *
 *   [mcp-status: complete]
 *   [mcp-status: partial; nextCursor=<cursor>]
 *   [mcp-status: partial; nextCursor=too-long]
 *   [mcp-status: partial; nextCursor=not-printable]
 *   [mcp-status: partial; nextCursor=omitted]  (buffer too small for the full form)
 *   [mcp-status: partial; unsupported=<n>]
 *   [mcp-status: truncated]
 *   [mcp-status: truncated; nextCursor=<cursor>]
 *   [mcp-status: truncated; nextCursor=too-long]
 *   [mcp-status: truncated; nextCursor=not-printable]
 *   [mcp-status: truncated; unsupported=<n>]
 *   [mcp-status: unsupported]
 *
 * `complete` means every item of the returned page was presented and no
 * continuation was offered. `partial` means the page was presented but the
 * result itself is incomplete (a next page exists, or unsupported blocks were
 * omitted). `truncated` means the bounded output buffer clipped content. A
 * cursor is only ever printed completely; `too-long` means the server cursor
 * cannot be fed back through the 127-byte request parser bound below, and
 * `not-printable` means it contains control/non-ASCII bytes that would break
 * the final status line.
 */

/** Longest `cursor` value accepted by cap_mcp_parse_common_input(). */
#define CAP_MCP_CURSOR_MAX 127

/** Method whose result shape is being validated or presented. */
typedef enum {
    CAP_MCP_METHOD_INITIALIZE = 0,
    CAP_MCP_METHOD_TOOLS_LIST,
    CAP_MCP_METHOD_TOOLS_CALL,
} cap_mcp_method_t;

/** Result shape classification. Only MALFORMED must be treated as failure. */
typedef enum {
    CAP_MCP_RESULT_VALID = 0,   /**< Shape is valid for the method. */
    CAP_MCP_RESULT_MALFORMED,   /**< Missing/wrong-typed/wrong-shaped result. */
    CAP_MCP_RESULT_UNSUPPORTED, /**< Valid, but has no supported text content. */
} cap_mcp_result_status_t;

/** Envelope classification for a callback payload. */
typedef enum {
    CAP_MCP_ENVELOPE_RESULT = 0, /**< Payload, or a validated JSON-RPC `result`, is usable. */
    CAP_MCP_ENVELOPE_ERROR,      /**< Valid JSON-RPC error object; must not be a success. */
    CAP_MCP_ENVELOPE_MALFORMED,  /**< Incomplete/inconsistent JSON-RPC response object. */
} cap_mcp_envelope_status_t;

/**
 * @brief Locate the method result inside an SDK payload or a JSON-RPC envelope.
 *
 * mcp-c-sdk normally passes the bare `result` object. This helper also accepts
 * a complete `{"jsonrpc":"2.0","id":...,"result":...}` response so a malformed
 * or unexpected envelope can never be mistaken for a method result:
 *
 * - a bare object without `jsonrpc`/`result`/`error` is the result itself;
 * - an envelope requires `jsonrpc` == "2.0", an `id` (number/string/null), and
 *   exactly one of an object `result` or an object `error`;
 * - an `error` envelope is reported as ERROR, never as success;
 * - missing/duplicated/non-object result or error members are MALFORMED.
 *
 * @param response   Callback payload (must be an object).
 * @param result_out Receives the bare method result when RESULT is returned.
 * @param error_out  Receives the JSON-RPC error object when ERROR is returned.
 */
cap_mcp_envelope_status_t cap_mcp_unwrap_response(const cJSON *response,
                                                  const cJSON **result_out,
                                                  const cJSON **error_out);

/**
 * @brief Validate a JSON-RPC `result` object for one method.
 *
 * initialize: requires non-empty `protocolVersion` string, `capabilities`
 *             object, and `serverInfo` object with non-empty `name`/`version`.
 * tools/list: requires a `tools` array; each item must be an object with a
 *             non-empty string `name`; `description`, when present, must be a
 *             string; `nextCursor`, when present, must be a string.
 * tools/call: requires a `content` array of objects with a string `type`;
 *             every `text` block must carry a string `text`; `isError`, when
 *             present, must be a boolean. A result without `content` is
 *             accepted as UNSUPPORTED only when `structuredContent` is an
 *             object; otherwise it is malformed.
 *
 * Empty arrays are valid (an empty page/result), not malformed.
 */
cap_mcp_result_status_t cap_mcp_validate_result(cap_mcp_method_t method, const cJSON *result);

/** @brief Stable ASCII method name for diagnostics ("initialize", "tools/list", "tools/call"). */
const char *cap_mcp_method_name(cap_mcp_method_t method);

/**
 * @brief Present a tools/list result into a bounded buffer.
 *
 * On ESP_OK the output is a list (or "(no tools)") followed by a status line.
 * A `nextCursor` is printed only in full, only when it fits
 * CAP_MCP_CURSOR_MAX, and never partially.
 *
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG for bad arguments,
 *         ESP_ERR_INVALID_RESPONSE for a malformed result,
 *         ESP_ERR_INVALID_SIZE when output_size is too small for a status.
 */
esp_err_t cap_mcp_format_tools_list(const cJSON *result, char *output, size_t output_size);

/**
 * @brief Present a tools/call result into a bounded buffer.
 *
 * Text blocks are joined with a newline and copied with UTF-8 boundary-safe
 * clipping. Empty `content` is a successful empty result. A result whose only
 * payload is non-text/structured content returns ESP_ERR_NOT_SUPPORTED with an
 * explicit `Error:` line; it is never reported as success. isError=true returns
 * ESP_FAIL with an explicit `Error:` line.
 *
 * @return ESP_OK, ESP_FAIL for an application error, ESP_ERR_NOT_SUPPORTED for
 *         a valid but non-text result, ESP_ERR_INVALID_RESPONSE for malformed
 *         shape, ESP_ERR_INVALID_SIZE for an unusably small output buffer.
 */
esp_err_t cap_mcp_format_tool_call(const cJSON *result, char *output, size_t output_size);
