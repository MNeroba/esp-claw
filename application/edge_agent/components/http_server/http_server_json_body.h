/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>

#include "cJSON.h"

/* Largest request body accepted by the common HTTP JSON reader. Endpoint
 * bodies still enforce their own text limits; 32 KiB leaves room for JSON
 * escaping around the 8 KiB WebIM message and file-editor limits. */
#define HTTP_SERVER_JSON_MAX_BODY (32 * 1024)

typedef enum {
    HTTP_SERVER_JSON_BODY_OK = 0,
    /* Empty, malformed, incomplete, embedded-NUL, trailing-document or
     * duplicate-key body. The caller must not mutate state. */
    HTTP_SERVER_JSON_BODY_INVALID,
    /* body_length exceeds HTTP_SERVER_JSON_MAX_BODY. */
    HTTP_SERVER_JSON_BODY_TOO_LARGE,
} http_server_json_body_result_t;

/** @brief Parse one complete and unambiguous JSON request document.
 *
 *  The whole [body, body + body_length) range must be a single JSON value
 *  followed only by JSON whitespace (space, tab, CR, LF). The input is never
 *  modified and does not need to be NUL-terminated.
 *
 *  Literal NULs and escaped \u0000 sequences are rejected, because cJSON
 *  decodes the latter to a NUL byte that later string readers cannot see.
 *
 *  Duplicate object keys are rejected recursively, including objects nested
 *  inside arrays. Keys are compared as cJSON stores them, after JSON escape
 *  decoding, so a literal key and its escaped spelling collide. This keeps
 *  cJSON's first-match lookup from hiding an ambiguous mutation payload.
 *
 *  On success, *out_root owns the parsed tree and the caller must
 *  cJSON_Delete() it. On failure, *out_root is NULL. No allocation scales
 *  beyond the parsed document; the scan is bounded by
 *  HTTP_SERVER_JSON_MAX_BODY.
 *
 *  @param body          Received bytes. Must not be NULL.
 *  @param body_length   Exact received byte count.
 *  @param out_root      Receives the tree on success; NULL on failure.
 *  @return OK, INVALID or TOO_LARGE.
 */
http_server_json_body_result_t http_server_json_body_parse(const char *body,
                                                           size_t body_length,
                                                           cJSON **out_root);
