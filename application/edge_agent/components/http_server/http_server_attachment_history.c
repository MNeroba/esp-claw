/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_attachment_history.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "claw_web_image_path.h"

#define HISTORY_FILES_PREFIX "/files"

typedef struct {
    char relative[sizeof(CLAW_WEB_IMAGE_PREFIX) + CLAW_WEB_IMAGE_MAX_LEAF];
    http_attachment_history_status_t status;
} history_reference_t;

const char *http_server_attachment_history_status_name(
    http_attachment_history_status_t status)
{
    switch (status) {
    case HTTP_ATTACHMENT_HISTORY_AVAILABLE:
        return "available";
    case HTTP_ATTACHMENT_HISTORY_MISSING:
        return "missing";
    case HTTP_ATTACHMENT_HISTORY_CHANGED:
        return "changed";
    case HTTP_ATTACHMENT_HISTORY_INVALID:
        return "invalid";
    case HTTP_ATTACHMENT_HISTORY_UNTRACKED:
    default:
        return "untracked";
    }
}

static bool history_reference_starts_at(const char *text, const char *match)
{
    if (match == text) return true;
    return isspace((unsigned char)match[-1]) || match[-1] == '(' ||
           match[-1] == '[' || match[-1] == '{' || match[-1] == '"' ||
           match[-1] == '\'';
}

static bool history_path_char(char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
           (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' ||
           ch == '.' || ch == '/';
}

/* Copy the /inbox/webim/<leaf> relative reference that follows "/files".
 * Returns the number of characters consumed from the text after the match. */
static size_t history_copy_reference(const char *cursor,
                                     char *out, size_t out_size)
{
    const char *end = cursor;
    size_t length;

    while (*end && history_path_char(*end)) end++;
    length = (size_t)(end - cursor);
    if (length == 0 || length >= out_size) return 0;
    memcpy(out, cursor, length);
    out[length] = '\0';
    return length;
}

static int history_find_reference(const history_reference_t *references,
                                  size_t count, const char *relative)
{
    for (size_t i = 0; i < count; i++) {
        if (strcmp(references[i].relative, relative) == 0) return (int)i;
    }
    return -1;
}

static bool history_message_annotated(cJSON *message, const char *relative,
                                      http_attachment_history_status_t status)
{
    cJSON *attachments = cJSON_GetObjectItem(message, "attachments");
    cJSON *entry;

    if (!cJSON_IsArray(attachments)) {
        attachments = cJSON_AddArrayToObject(message, "attachments");
        if (!attachments) return false;
    }
    cJSON_ArrayForEach(entry, attachments) {
        const char *existing =
            cJSON_GetStringValue(cJSON_GetObjectItem(entry, "path"));
        if (existing && strcmp(existing, relative) == 0) return true;
    }
    entry = cJSON_CreateObject();
    if (!entry) return false;
    if (!cJSON_AddStringToObject(entry, "path", relative) ||
            !cJSON_AddStringToObject(
                entry, "status",
                http_server_attachment_history_status_name(status)) ||
            !cJSON_AddItemToArray(attachments, entry)) {
        cJSON_Delete(entry);
        return false;
    }
    return true;
}

static bool history_annotation_capacity_message(cJSON *message)
{
    cJSON *truncated = cJSON_GetObjectItem(message, "attachments_truncated");

    if (cJSON_IsBool(truncated)) return true;
    return cJSON_AddBoolToObject(message, "attachments_truncated", true) != NULL;
}

static void history_annotate_message(cJSON *message,
                                     history_reference_t *references,
                                     size_t *reference_count,
                                     http_attachment_history_verify_fn verify,
                                     void *ctx)
{
    const char *role = cJSON_GetStringValue(cJSON_GetObjectItem(message, "role"));
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(message, "text"));
    const char *cursor;
    bool truncated = false;

    if (!role || strcmp(role, "user") != 0 || !text || !text[0]) return;

    cursor = text;
    while ((cursor = strstr(cursor, HISTORY_FILES_PREFIX)) != NULL) {
        const char *relative_start = cursor + strlen(HISTORY_FILES_PREFIX);
        char relative[sizeof(CLAW_WEB_IMAGE_PREFIX) + CLAW_WEB_IMAGE_MAX_LEAF];
        size_t consumed;
        int index;

        if (!history_reference_starts_at(text, cursor)) {
            cursor = relative_start;
            continue;
        }
        consumed = history_copy_reference(relative_start, relative,
                                          sizeof(relative));
        if (consumed == 0 ||
                !claw_web_image_relative_path_valid(relative)) {
            cursor = relative_start + (consumed ? consumed : 1);
            continue;
        }

        index = history_find_reference(references, *reference_count, relative);
        if (index < 0) {
            if (*reference_count >= HTTP_ATTACHMENT_HISTORY_MAX_REFS) {
                truncated = true;
                cursor = relative_start + consumed;
                continue;
            }
            index = (int)*reference_count;
            snprintf(references[index].relative,
                     sizeof(references[index].relative), "%s", relative);
            references[index].status = verify
                                       ? verify(relative, ctx)
                                       : HTTP_ATTACHMENT_HISTORY_UNTRACKED;
            (*reference_count)++;
        }
        char full_path[sizeof(HISTORY_FILES_PREFIX) +
                       sizeof(CLAW_WEB_IMAGE_PREFIX) + CLAW_WEB_IMAGE_MAX_LEAF];
        snprintf(full_path, sizeof(full_path), "%s%s", HISTORY_FILES_PREFIX,
                 relative);
        (void)history_message_annotated(message, full_path,
                                        references[index].status);
        cursor = relative_start + consumed;
    }
    if (truncated) {
        (void)history_annotation_capacity_message(message);
    }
}

void http_server_attachment_annotate_history(
    cJSON *messages, http_attachment_history_verify_fn verify, void *ctx)
{
    history_reference_t references[HTTP_ATTACHMENT_HISTORY_MAX_REFS];
    size_t reference_count = 0;
    cJSON *message;

    if (!cJSON_IsArray(messages)) return;
    memset(references, 0, sizeof(references));
    cJSON_ArrayForEach(message, messages) {
        if (cJSON_IsObject(message)) {
            history_annotate_message(message, references, &reference_count,
                                     verify, ctx);
        }
    }
}
