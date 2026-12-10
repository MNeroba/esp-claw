/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Read-time attachment annotation for session-history JSON.
 *
 * Raw history is never rewritten. The HTTP history response is parsed in
 * memory: every user message that contains a /files/inbox/webim/<leaf>
 * reference gets an "attachments" array with that reference and its current
 * identity status. Missing or changed accepted bytes are therefore visible to
 * the client instead of appearing as usable history. Deduplicated references
 * are verified at most once per response; the bound is deliberately small
 * because a tracked reference is checked by streaming hash. */

#define HTTP_ATTACHMENT_HISTORY_MAX_REFS 8U

typedef enum {
    HTTP_ATTACHMENT_HISTORY_UNTRACKED = 0, /* Legacy reference: no manifest record. */
    HTTP_ATTACHMENT_HISTORY_AVAILABLE,     /* Recorded bytes still match. */
    HTTP_ATTACHMENT_HISTORY_MISSING,       /* Recorded file is absent. */
    HTTP_ATTACHMENT_HISTORY_CHANGED,       /* Recorded file has different bytes. */
    HTTP_ATTACHMENT_HISTORY_INVALID,       /* Metadata unusable or check failed. */
} http_attachment_history_status_t;

typedef http_attachment_history_status_t (*http_attachment_history_verify_fn)(
    const char *relative_path, void *ctx);

/** Human-readable status token for JSON ("available", "missing", ...). */
const char *http_server_attachment_history_status_name(
    http_attachment_history_status_t status);

/**
 * @brief Annotate user messages in a session history array in place.
 *
 *        Each annotated message receives:
 *          "attachments": [ { "path": "/files/inbox/webim/<leaf>",
 *                             "status": "available|missing|changed|invalid|untracked" } ]
 *        The original "text" is not changed. A user message with more unique
 *        references than the remaining response capacity gets
 *        "attachments_truncated": true instead of silently dropping them.
 *        Assistant messages, malformed references and non-arrays are ignored.
 */
void http_server_attachment_annotate_history(
    cJSON *messages, http_attachment_history_verify_fn verify, void *ctx);

#ifdef __cplusplus
}
#endif
