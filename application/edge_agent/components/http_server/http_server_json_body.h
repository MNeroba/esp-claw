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

/* Structural bounds applied before cJSON parses the body.
 *
 * cJSON's own nesting limit is 1000, but the HTTP server task stack is only
 * 12 KiB. cJSON parses nested arrays/objects recursively, and this module also
 * walks the parsed tree recursively to find duplicate keys, so a tiny body
 * such as "[[[[..." can exhaust the task stack long before the cJSON limit.
 * Sixteen nested containers is far beyond any current HTTP request contract
 * (the deepest payloads are two or three levels) and keeps both recursions
 * inside the server stack.
 *
 * The token bound limits worst-case tree allocation. The count charges
 * container openers, string tokens, commas and colons, which is a conservative
 * proxy for cJSON nodes: an array of N scalars costs about N, an object with N
 * members about 3N (member key string, colon and value) while producing 2N+1
 * nodes. 2048 is still roughly ten times below the ~16K small nodes that a
 * maximally dense 32 KiB document could allocate, and current payloads
 * (45-field config update, automation definition with a tool/input object)
 * stay in the low hundreds. */
#define HTTP_SERVER_JSON_MAX_DEPTH 16
#define HTTP_SERVER_JSON_MAX_TOKENS 2048

typedef enum {
    HTTP_SERVER_JSON_BODY_OK = 0,
    /* Empty, malformed, incomplete, embedded-NUL, trailing-document,
     * duplicate-key or wrong-root-type body. The caller must not mutate
     * state. */
    HTTP_SERVER_JSON_BODY_INVALID,
    /* body_length exceeds HTTP_SERVER_JSON_MAX_BODY. */
    HTTP_SERVER_JSON_BODY_TOO_LARGE,
} http_server_json_body_result_t;

/* Root shape an endpoint requires. Mutation endpoints use OBJECT: every
 * current JSON mutation request body is an object. ARRAY is available only
 * for a future endpoint whose documented contract intentionally accepts an
 * array root, and ANY preserves the permissive parser contract for a caller
 * that does not mutate state. No current HTTP mutation reader intentionally
 * accepts an array or scalar root. */
typedef enum {
    HTTP_SERVER_JSON_ROOT_OBJECT = 0,
    HTTP_SERVER_JSON_ROOT_ARRAY,
    HTTP_SERVER_JSON_ROOT_ANY,
} http_server_json_root_t;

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
 *  The parsed root must match expected_root. A mismatch is reported as
 *  INVALID exactly like a malformed document, so a handler cannot consume a
 *  tree of an unexpected shape. HTTP_SERVER_JSON_ROOT_ANY skips only this
 *  root-shape check; trailing bytes, embedded NULs and duplicate keys remain
 *  rejected in every mode.
 *
 *  On success, *out_root owns the parsed tree and the caller must
 *  cJSON_Delete() it. On failure, *out_root is NULL. No allocation scales
 *  beyond the parsed document; the scan is bounded by
 *  HTTP_SERVER_JSON_MAX_BODY.
 *
 *  @param body          Received bytes. Must not be NULL.
 *  @param body_length   Exact received byte count.
 *  @param expected_root Root shape required by the endpoint contract.
 *  @param out_root      Receives the tree on success; NULL on failure.
 *  @return OK, INVALID or TOO_LARGE.
 */
http_server_json_body_result_t http_server_json_body_parse(
    const char *body,
    size_t body_length,
    http_server_json_root_t expected_root,
    cJSON **out_root);
