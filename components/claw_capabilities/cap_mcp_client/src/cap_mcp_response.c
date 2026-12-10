/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cap_mcp_response.h"

/* The status line is written after the bounded body. Its longest form is
 * "[mcp-status: truncated; nextCursor=" + 127-byte cursor + "]" (~163 bytes).
 * Reserving this tail keeps a complete, usable cursor from being clipped. */
#define CAP_MCP_STATUS_RESERVE 176u
/* Below this size even a fallback status line does not fit. */
#define CAP_MCP_MIN_OUTPUT 32u

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
    bool truncated;
} cap_mcp_writer_t;

static size_t cap_mcp_utf8_sequence_length(const unsigned char *text, size_t remaining)
{
    unsigned char lead = text[0];
    size_t length;

    if (lead < 0x80) {
        return 1;
    }
    if ((lead & 0xE0) == 0xC0) {
        if (lead < 0xC2) {
            return 0;
        }
        length = 2;
    } else if ((lead & 0xF0) == 0xE0) {
        length = 3;
    } else if ((lead & 0xF8) == 0xF0) {
        if (lead > 0xF4) {
            return 0;
        }
        length = 4;
    } else {
        return 0;
    }
    if (length > remaining) {
        return 0;
    }
    for (size_t i = 1; i < length; ++i) {
        if ((text[i] & 0xC0) != 0x80) {
            return 0;
        }
    }
    if (length == 3 && lead == 0xE0 && text[1] < 0xA0) {
        return 0;
    }
    if (length == 3 && lead == 0xED && text[1] >= 0xA0) {
        return 0;
    }
    if (length == 4 && lead == 0xF0 && text[1] < 0x90) {
        return 0;
    }
    if (length == 4 && lead == 0xF4 && text[1] > 0x8F) {
        return 0;
    }
    return length;
}

static bool cap_mcp_has_string(const cJSON *object, const char *key, bool allow_empty)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);

    if (!cJSON_IsString(item) || !item->valuestring) {
        return false;
    }
    return allow_empty || item->valuestring[0] != '\0';
}

static bool cap_mcp_optional_string(const cJSON *object, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);

    return !item || (cJSON_IsString(item) && item->valuestring);
}

static cap_mcp_result_status_t cap_mcp_validate_initialize(const cJSON *result)
{
    const cJSON *capabilities = cJSON_GetObjectItemCaseSensitive(result, "capabilities");
    const cJSON *server_info = cJSON_GetObjectItemCaseSensitive(result, "serverInfo");

    if (!cJSON_IsObject(capabilities) || !cJSON_IsObject(server_info)) {
        return CAP_MCP_RESULT_MALFORMED;
    }
    if (!cap_mcp_has_string(result, "protocolVersion", false) ||
        !cap_mcp_has_string(server_info, "name", false) ||
        !cap_mcp_has_string(server_info, "version", false)) {
        return CAP_MCP_RESULT_MALFORMED;
    }
    return CAP_MCP_RESULT_VALID;
}

static cap_mcp_result_status_t cap_mcp_validate_tools_list(const cJSON *result)
{
    const cJSON *tools = cJSON_GetObjectItemCaseSensitive(result, "tools");
    const cJSON *tool = NULL;

    if (!cJSON_IsArray(tools) ||
        !cap_mcp_optional_string(result, "nextCursor")) {
        return CAP_MCP_RESULT_MALFORMED;
    }
    cJSON_ArrayForEach(tool, tools) {
        if (!cJSON_IsObject(tool) ||
            !cap_mcp_has_string(tool, "name", false) ||
            !cap_mcp_optional_string(tool, "description")) {
            return CAP_MCP_RESULT_MALFORMED;
        }
    }
    return CAP_MCP_RESULT_VALID;
}

static bool cap_mcp_validate_content_block(const cJSON *block)
{
    const cJSON *type = NULL;
    const cJSON *text = NULL;

    if (!cJSON_IsObject(block)) {
        return false;
    }
    type = cJSON_GetObjectItemCaseSensitive(block, "type");
    if (!cJSON_IsString(type) || !type->valuestring || !type->valuestring[0]) {
        return false;
    }
    if (strcmp(type->valuestring, "text") != 0) {
        return true;
    }
    text = cJSON_GetObjectItemCaseSensitive(block, "text");
    return cJSON_IsString(text) && text->valuestring;
}

static cap_mcp_result_status_t cap_mcp_validate_tools_call(const cJSON *result)
{
    const cJSON *content = cJSON_GetObjectItemCaseSensitive(result, "content");
    const cJSON *structured = cJSON_GetObjectItemCaseSensitive(result, "structuredContent");
    const cJSON *is_error = cJSON_GetObjectItemCaseSensitive(result, "isError");
    const cJSON *block = NULL;

    if (is_error && !cJSON_IsBool(is_error)) {
        return CAP_MCP_RESULT_MALFORMED;
    }
    if (structured && !cJSON_IsObject(structured)) {
        return CAP_MCP_RESULT_MALFORMED;
    }
    if (content) {
        if (!cJSON_IsArray(content)) {
            return CAP_MCP_RESULT_MALFORMED;
        }
        cJSON_ArrayForEach(block, content) {
            if (!cap_mcp_validate_content_block(block)) {
                return CAP_MCP_RESULT_MALFORMED;
            }
        }
        return CAP_MCP_RESULT_VALID;
    }
    return cJSON_IsObject(structured) ? CAP_MCP_RESULT_UNSUPPORTED
                                      : CAP_MCP_RESULT_MALFORMED;
}

cap_mcp_result_status_t cap_mcp_validate_result(cap_mcp_method_t method, const cJSON *result)
{
    if (!cJSON_IsObject(result)) {
        return CAP_MCP_RESULT_MALFORMED;
    }
    switch (method) {
    case CAP_MCP_METHOD_INITIALIZE:
        return cap_mcp_validate_initialize(result);
    case CAP_MCP_METHOD_TOOLS_LIST:
        return cap_mcp_validate_tools_list(result);
    case CAP_MCP_METHOD_TOOLS_CALL:
        return cap_mcp_validate_tools_call(result);
    default:
        return CAP_MCP_RESULT_MALFORMED;
    }
}

const char *cap_mcp_method_name(cap_mcp_method_t method)
{
    switch (method) {
    case CAP_MCP_METHOD_INITIALIZE:
        return "initialize";
    case CAP_MCP_METHOD_TOOLS_LIST:
        return "tools/list";
    case CAP_MCP_METHOD_TOOLS_CALL:
        return "tools/call";
    default:
        return "unknown";
    }
}

cap_mcp_envelope_status_t cap_mcp_unwrap_response(const cJSON *response,
                                                  const cJSON **result_out,
                                                  const cJSON **error_out)
{
    const cJSON *jsonrpc;
    const cJSON *result;
    const cJSON *error;
    const cJSON *id;

    if (result_out) {
        *result_out = NULL;
    }
    if (error_out) {
        *error_out = NULL;
    }
    if (!cJSON_IsObject(response) || !result_out || !error_out) {
        return CAP_MCP_ENVELOPE_MALFORMED;
    }

    jsonrpc = cJSON_GetObjectItemCaseSensitive(response, "jsonrpc");
    result = cJSON_GetObjectItemCaseSensitive(response, "result");
    error = cJSON_GetObjectItemCaseSensitive(response, "error");
    if (!jsonrpc && !result && !error) {
        *result_out = response;
        return CAP_MCP_ENVELOPE_RESULT;
    }

    id = cJSON_GetObjectItemCaseSensitive(response, "id");
    if (!jsonrpc || !cJSON_IsString(jsonrpc) || !jsonrpc->valuestring ||
        strcmp(jsonrpc->valuestring, "2.0") != 0 ||
        !id || (!cJSON_IsNumber(id) && !cJSON_IsString(id) && !cJSON_IsNull(id))) {
        return CAP_MCP_ENVELOPE_MALFORMED;
    }
    if (result && error) {
        return CAP_MCP_ENVELOPE_MALFORMED;
    }
    if (error) {
        if (!cJSON_IsObject(error)) {
            return CAP_MCP_ENVELOPE_MALFORMED;
        }
        *error_out = error;
        return CAP_MCP_ENVELOPE_ERROR;
    }
    if (!cJSON_IsObject(result)) {
        return CAP_MCP_ENVELOPE_MALFORMED;
    }
    *result_out = result;
    return CAP_MCP_ENVELOPE_RESULT;
}

static bool cap_mcp_writer_init(cap_mcp_writer_t *writer, char *output, size_t output_size)
{
    if (!writer || !output || output_size < CAP_MCP_MIN_OUTPUT) {
        return false;
    }
    output[0] = '\0';
    writer->buf = output;
    writer->cap = output_size - 1u;
    writer->cap = writer->cap > CAP_MCP_STATUS_RESERVE
                      ? writer->cap - CAP_MCP_STATUS_RESERVE
                      : 0;
    writer->len = 0;
    writer->truncated = false;
    return true;
}

static bool cap_mcp_writer_append(cap_mcp_writer_t *writer, const char *text, size_t length)
{
    if (length == 0) {
        return true;
    }
    if (length > writer->cap - writer->len) {
        writer->truncated = true;
        return false;
    }
    memcpy(writer->buf + writer->len, text, length);
    writer->len += length;
    writer->buf[writer->len] = '\0';
    return true;
}

static bool cap_mcp_writer_append_str(cap_mcp_writer_t *writer, const char *text)
{
    return cap_mcp_writer_append(writer, text, strlen(text));
}

/* Copy UTF-8 text without splitting a code point. Invalid input bytes are
 * replaced with '?' so the presented text remains valid UTF-8. */
static bool cap_mcp_writer_append_utf8(cap_mcp_writer_t *writer, const char *text)
{
    size_t length;

    if (!text) {
        return true;
    }
    length = strlen(text);
    for (size_t offset = 0; offset < length;) {
        size_t sequence = cap_mcp_utf8_sequence_length(
            (const unsigned char *)text + offset, length - offset);

        if (sequence == 0) {
            if (!cap_mcp_writer_append(writer, "?", 1)) {
                return false;
            }
            ++offset;
            continue;
        }
        if (!cap_mcp_writer_append(writer, text + offset, sequence)) {
            return false;
        }
        offset += sequence;
    }
    return true;
}

/* Append the separating newline and return the writable status tail. */
static char *cap_mcp_writer_status_tail(cap_mcp_writer_t *writer,
                                         size_t output_size,
                                         size_t *available)
{
    size_t offset = writer->len;

    if (offset > 0 && writer->buf[offset - 1] != '\n') {
        writer->buf[offset++] = '\n';
    }
    writer->buf[offset] = '\0';
    *available = output_size - offset;
    return writer->buf + offset;
}

static esp_err_t cap_mcp_write_status_failure(char *output, size_t output_size)
{
    strlcpy(output, "Error: MCP output buffer too small", output_size);
    return ESP_ERR_INVALID_SIZE;
}

/* A cursor is printed verbatim only when it fits the request parser bound and
 * cannot break the final status line with control characters. */
static const char *cap_mcp_cursor_problem(const char *cursor)
{
    if (!cursor) {
        return NULL;
    }
    if (strlen(cursor) > CAP_MCP_CURSOR_MAX) {
        return "too-long";
    }
    for (const unsigned char *byte = (const unsigned char *)cursor; *byte; ++byte) {
        if (*byte < 0x20 || *byte > 0x7e) {
            return "not-printable";
        }
    }
    return NULL;
}

static esp_err_t cap_mcp_finish_list(cap_mcp_writer_t *writer,
                                     size_t output_size,
                                     const char *cursor)
{
    size_t available = 0;
    char *tail = cap_mcp_writer_status_tail(writer, output_size, &available);
    const char *base = writer->truncated ? "truncated" : (cursor ? "partial" : "complete");
    const char *cursor_problem = cap_mcp_cursor_problem(cursor);
    int needed;

    if (!cursor) {
        needed = snprintf(NULL, 0, "[mcp-status: %s]", base);
        if (needed >= 0 && (size_t)needed < available) {
            snprintf(tail, available, "[mcp-status: %s]", base);
            return ESP_OK;
        }
    } else if (!cursor_problem) {
        needed = snprintf(NULL, 0, "[mcp-status: %s; nextCursor=%s]", base, cursor);
        if (needed >= 0 && (size_t)needed < available) {
            snprintf(tail, available, "[mcp-status: %s; nextCursor=%s]", base, cursor);
            return ESP_OK;
        }
    } else {
        needed = snprintf(NULL, 0, "[mcp-status: %s; nextCursor=%s]",
                          base, cursor_problem);
        if (needed >= 0 && (size_t)needed < available) {
            snprintf(tail, available, "[mcp-status: %s; nextCursor=%s]",
                     base, cursor_problem);
            return ESP_OK;
        }
    }
    if (cursor) {
        /* A production-sized buffer always fits the full form above; this
         * fallback still tells the caller that pagination exists. */
        needed = snprintf(NULL, 0, "[mcp-status: %s; nextCursor=omitted]", base);
        if (needed >= 0 && (size_t)needed < available) {
            snprintf(tail, available, "[mcp-status: %s; nextCursor=omitted]", base);
            return ESP_OK;
        }
    }
    needed = snprintf(NULL, 0, "[mcp-status: %s]", base);
    if (needed >= 0 && (size_t)needed < available) {
        snprintf(tail, available, "[mcp-status: %s]", base);
        return ESP_OK;
    }
    return cap_mcp_write_status_failure(writer->buf, output_size);
}

static esp_err_t cap_mcp_finish_call(cap_mcp_writer_t *writer,
                                     size_t output_size,
                                     size_t unsupported,
                                     bool unsupported_only)
{
    size_t available = 0;
    char *tail = cap_mcp_writer_status_tail(writer, output_size, &available);
    const char *base;
    int needed;

    if (unsupported_only) {
        base = "unsupported";
    } else if (writer->truncated) {
        base = "truncated";
    } else {
        base = unsupported ? "partial" : "complete";
    }
    if (unsupported > 0 && !unsupported_only) {
        needed = snprintf(NULL, 0, "[mcp-status: %s; unsupported=%u]",
                          base, (unsigned)unsupported);
        if (needed >= 0 && (size_t)needed < available) {
            snprintf(tail, available, "[mcp-status: %s; unsupported=%u]",
                     base, (unsigned)unsupported);
            return ESP_OK;
        }
    }
    needed = snprintf(NULL, 0, "[mcp-status: %s]", base);
    if (needed >= 0 && (size_t)needed < available) {
        snprintf(tail, available, "[mcp-status: %s]", base);
        return ESP_OK;
    }
    return cap_mcp_write_status_failure(writer->buf, output_size);
}

static const char *cap_mcp_list_cursor(const cJSON *result)
{
    const cJSON *cursor = cJSON_GetObjectItemCaseSensitive(result, "nextCursor");

    if (!cJSON_IsString(cursor) || !cursor->valuestring || !cursor->valuestring[0]) {
        return NULL;
    }
    return cursor->valuestring;
}

esp_err_t cap_mcp_format_tools_list(const cJSON *result, char *output, size_t output_size)
{
    cap_mcp_writer_t writer = {0};
    const cJSON *tools = NULL;
    const cJSON *tool = NULL;
    const char *cursor = NULL;

    if (!output || output_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!result) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cap_mcp_validate_result(CAP_MCP_METHOD_TOOLS_LIST, result) ==
        CAP_MCP_RESULT_MALFORMED) {
        snprintf(output, output_size, "Error: malformed MCP tools/list result");
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (!cap_mcp_writer_init(&writer, output, output_size)) {
        return cap_mcp_write_status_failure(output, output_size);
    }

    tools = cJSON_GetObjectItemCaseSensitive(result, "tools");
    if (cJSON_GetArraySize(tools) == 0) {
        (void)cap_mcp_writer_append_str(&writer, "(no tools)");
    } else {
        cJSON_ArrayForEach(tool, tools) {
            const char *name = cJSON_GetStringValue(
                cJSON_GetObjectItemCaseSensitive(tool, "name"));
            const char *description = cJSON_GetStringValue(
                cJSON_GetObjectItemCaseSensitive(tool, "description"));
            size_t name_length = strlen(name);
            size_t description_length = description ? strlen(description) : 0;
            size_t needed = 2 + name_length + 2 + description_length + 1;

            /* Emit only whole lines; a partial line would look like content. */
            if (needed > writer.cap - writer.len) {
                writer.truncated = true;
                break;
            }
            (void)cap_mcp_writer_append_str(&writer, "- ");
            (void)cap_mcp_writer_append(&writer, name, name_length);
            (void)cap_mcp_writer_append_str(&writer, ": ");
            if (description) {
                (void)cap_mcp_writer_append(&writer, description, description_length);
            }
            (void)cap_mcp_writer_append(&writer, "\n", 1);
        }
    }

    cursor = cap_mcp_list_cursor(result);
    return cap_mcp_finish_list(&writer, output_size, cursor);
}

esp_err_t cap_mcp_format_tool_call(const cJSON *result, char *output, size_t output_size)
{
    cap_mcp_writer_t writer = {0};
    const cJSON *content = NULL;
    const cJSON *structured = NULL;
    const cJSON *block = NULL;
    const cJSON *is_error = NULL;
    bool application_error;
    bool has_text = false;
    size_t unsupported = 0;

    if (!output || output_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!result) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cap_mcp_validate_result(CAP_MCP_METHOD_TOOLS_CALL, result) ==
        CAP_MCP_RESULT_MALFORMED) {
        snprintf(output, output_size, "Error: malformed MCP tools/call result");
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (!cap_mcp_writer_init(&writer, output, output_size)) {
        return cap_mcp_write_status_failure(output, output_size);
    }

    content = cJSON_GetObjectItemCaseSensitive(result, "content");
    structured = cJSON_GetObjectItemCaseSensitive(result, "structuredContent");
    is_error = cJSON_GetObjectItemCaseSensitive(result, "isError");
    application_error = cJSON_IsTrue(is_error);

    if (application_error) {
        (void)cap_mcp_writer_append_str(&writer, "Error: ");
    }
    cJSON_ArrayForEach(block, content) {
        const cJSON *type = cJSON_GetObjectItemCaseSensitive(block, "type");

        if (strcmp(type->valuestring, "text") != 0) {
            ++unsupported;
            continue;
        }
        if (has_text) {
            (void)cap_mcp_writer_append(&writer, "\n", 1);
        }
        if (!cap_mcp_writer_append_utf8(
                &writer, cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(block, "text")))) {
            break;
        }
        has_text = true;
    }
    if (cJSON_IsObject(structured)) {
        ++unsupported;
    }

    if (application_error) {
        if (!has_text) {
            if (unsupported > 0) {
                (void)cap_mcp_writer_append_str(
                    &writer, "Tool returned application error (non-text content)");
            } else {
                (void)cap_mcp_writer_append_str(&writer, "Tool returned application error");
            }
        }
        (void)cap_mcp_finish_call(&writer, output_size, unsupported, false);
        return ESP_FAIL;
    }
    if (!has_text) {
        if (unsupported > 0 || cJSON_IsObject(structured)) {
            (void)cap_mcp_writer_append_str(
                &writer, "Error: MCP tool result has no supported text content "
                         "(unsupported result type)");
            (void)cap_mcp_finish_call(&writer, output_size, 0, true);
            return ESP_ERR_NOT_SUPPORTED;
        }
        (void)cap_mcp_writer_append_str(&writer, "(empty)");
        return cap_mcp_finish_call(&writer, output_size, 0, false);
    }
    return cap_mcp_finish_call(&writer, output_size, unsupported, false);
}
