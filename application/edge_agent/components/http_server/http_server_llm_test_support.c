/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_llm_test_support.h"
#include "http_server_secrets.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_err.h"

#define LLM_TEST_SECRET_MASK        "***"
#define LLM_TEST_MIN_SECRET_LENGTH  4
#define LLM_TEST_MASK_SLACK         8
#define LLM_TEST_MARKER_MAX         32
#define LLM_TEST_REDACTED_MESSAGE \
    "Provider error details redacted because they contained a credential."
#define LLM_TEST_TOOL_NAME          "esp_claw_test"
#define LLM_TEST_TOOL_RESULT_JSON   "{\"ok\":true}"

const char HTTP_SERVER_LLM_TEST_SYSTEM_PROMPT[] =
    "You are running a small diagnostic on an embedded device. Follow the user instruction exactly.";
const char HTTP_SERVER_LLM_TEST_CONNECTION_PROMPT[] =
    "Reply with exactly ESP-CLAW-CONNECTION-OK and nothing else.";
const char HTTP_SERVER_LLM_TEST_TOOLS_PROMPT[] =
    "Call the esp_claw_test function now with the argument ok set to true. Do not reply with plain text. "
    "After the tool result arrives, reply with exactly ESP-CLAW-TOOL-OK and nothing else.";
const char HTTP_SERVER_LLM_TEST_VISION_PROMPT[] =
    "The attached PNG contains exactly three horizontal stripes of equal height. "
    "Reply with exactly the three stripe colors from top to bottom in the format "
    "#RRGGBB,#RRGGBB,#RRGGBB. Estimate each value as closely as you can; small "
    "deviations are acceptable. Use only that format and no other text.";
const char HTTP_SERVER_LLM_TEST_TOOLS_JSON[] =
    "[{\"type\":\"function\",\"function\":{\"name\":\"esp_claw_test\","
    "\"description\":\"Return ok=true to confirm tool calling works.\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{\"ok\":{\"type\":\"boolean\"}},"
    "\"required\":[\"ok\"],\"additionalProperties\":false}}}]";

typedef struct {
    const char *marker;
    bool mask_marker;
    bool mask_to_end;
} llm_test_secret_pattern_t;

static const llm_test_secret_pattern_t LLM_TEST_SECRET_PATTERNS[] = {
    { .marker = "sk-", .mask_marker = true, .mask_to_end = false },
    { .marker = "bearer ", .mask_marker = false, .mask_to_end = false },
    { .marker = "authorization:", .mask_marker = false, .mask_to_end = true },
    { .marker = "api_key=", .mask_marker = false, .mask_to_end = true },
    { .marker = "api-key=", .mask_marker = false, .mask_to_end = true },
    { .marker = "apikey=", .mask_marker = false, .mask_to_end = true },
    { .marker = "key=", .mask_marker = false, .mask_to_end = true },
    { .marker = "token=", .mask_marker = false, .mask_to_end = true },
    { .marker = "secret=", .mask_marker = false, .mask_to_end = true },
    { .marker = "password=", .mask_marker = false, .mask_to_end = true },
};

static bool secret_char(unsigned char value)
{
    return isalnum(value) != 0 || value == '-' || value == '_' || value == '.' ||
           value == '~' || value == '+' || value == '/';
}

static char *find_ci(const char *haystack, const char *needle)
{
    size_t needle_len;

    if (!haystack || !needle) {
        return NULL;
    }
    needle_len = strlen(needle);
    if (needle_len == 0) {
        return NULL;
    }
    for (const char *cursor = haystack; *cursor; cursor++) {
        if (strncasecmp(cursor, needle, needle_len) == 0) {
            return (char *)cursor;
        }
    }
    return NULL;
}

static bool mask_span(char *buffer, size_t capacity, char *start, char *end)
{
    const size_t mask_len = strlen(LLM_TEST_SECRET_MASK);
    size_t buffer_len;
    size_t tail_len;
    size_t new_len;

    if (!buffer || !start || !end || start < buffer || end < start) {
        return false;
    }
    buffer_len = strlen(buffer);
    if ((size_t)(start - buffer) > buffer_len || (size_t)(end - buffer) > buffer_len) {
        return false;
    }
    tail_len = strlen(end);
    new_len = (size_t)(start - buffer) + mask_len + tail_len;
    if (new_len >= capacity) {
        return false;
    }
    memmove(start + mask_len, end, tail_len + 1);
    memcpy(start, LLM_TEST_SECRET_MASK, mask_len);
    return true;
}

static void mask_literal(char *buffer, size_t capacity, const char *secret)
{
    size_t secret_len;
    char *cursor = buffer;

    if (!buffer || !secret) {
        return;
    }
    secret_len = strlen(secret);
    if (secret_len < LLM_TEST_MIN_SECRET_LENGTH) {
        return;
    }
    while (cursor && *cursor) {
        char *found = strstr(cursor, secret);

        if (!found) {
            break;
        }
        if (!mask_span(buffer, capacity, found, found + secret_len)) {
            break;
        }
        cursor = found + strlen(LLM_TEST_SECRET_MASK);
    }
}

static void mask_pattern(char *buffer, size_t capacity, const llm_test_secret_pattern_t *pattern)
{
    size_t marker_len;
    char *cursor = buffer;

    if (!buffer || !pattern || !pattern->marker) {
        return;
    }
    marker_len = strlen(pattern->marker);
    if (marker_len == 0) {
        return;
    }

    while (cursor && *cursor) {
        char *found = find_ci(cursor, pattern->marker);
        char *value_start;
        char *value_end;

        if (!found) {
            break;
        }
        if (found != buffer && isalnum((unsigned char)found[-1])) {
            cursor = found + marker_len;
            continue;
        }
        value_start = found + (pattern->mask_marker ? 0 : marker_len);
        if (!pattern->mask_marker) {
            while (*value_start == ' ' || *value_start == '\t') {
                value_start++;
            }
        }
        value_end = value_start;
        if (pattern->mask_to_end) {
            while (*value_end != '\0' && *value_end != '\n' && *value_end != '\r' &&
                    *value_end != ',' && *value_end != ';' && *value_end != ')' &&
                    *value_end != '"' && *value_end != '\'' &&
                    *value_end != '{' && *value_end != '[' && *value_end != '<') {
                value_end++;
            }
        } else {
            while (*value_end != '\0' && secret_char((unsigned char)*value_end)) {
                value_end++;
            }
        }
        if (value_end == value_start) {
            cursor = found + marker_len;
            continue;
        }
        if (!mask_span(buffer, capacity, value_start, value_end)) {
            break;
        }
        cursor = value_start + strlen(LLM_TEST_SECRET_MASK);
    }
}

static void strip_url_credentials(char *buffer, size_t capacity)
{
    char *scheme = buffer;

    while (scheme && (scheme = strstr(scheme, "://")) != NULL) {
        char *authority = scheme + 3;
        char *at = NULL;
        char *scan;

        for (scan = authority; *scan; scan++) {
            if (*scan == '/' || *scan == '?' || *scan == '#' ||
                    isspace((unsigned char)*scan) || *scan == '"' || *scan == '\'') {
                break;
            }
            if (*scan == '@') {
                at = scan;
                break;
            }
        }
        if (at && !mask_span(buffer, capacity, authority, at)) {
            return;
        }
        scheme = at ? authority + strlen(LLM_TEST_SECRET_MASK) : scan;
    }
}

static void sanitize_configured_secrets(const app_config_t *config,
                                        char *out,
                                        size_t out_size)
{
    if (!config || !out || out_size == 0) {
        return;
    }
    /* Secrets shorter than the safe masking threshold cannot be replaced
     * without corrupting unrelated text; redact the whole diagnostic instead
     * of leaving a fragment of a configured credential in it. */
#define MASK_CONFIG_SECRET(field) \
    do { \
        if (config->field[0] != '\0') { \
            if (strlen(config->field) < LLM_TEST_MIN_SECRET_LENGTH) { \
                if (strstr(out, config->field) != NULL) { \
                    strlcpy(out, LLM_TEST_REDACTED_MESSAGE, out_size); \
                    return; \
                } \
            } else { \
                mask_literal(out, out_size, config->field); \
            } \
        } \
    } while (0);
    HTTP_SERVER_SECRET_CONFIG_FIELDS(MASK_CONFIG_SECRET)
#undef MASK_CONFIG_SECRET
}

void sanitize_error_message(const app_config_t *config,
                            const char *input,
                            char *out,
                            size_t out_size)
{
    size_t copy_limit;
    size_t i;

    if (!out || out_size == 0) {
        return;
    }
    out[0] = '\0';
    if (!input || !input[0]) {
        return;
    }

    /* Leave slack so masking URL userinfo cannot overflow the message budget. */
    copy_limit = out_size > LLM_TEST_MASK_SLACK ? out_size - LLM_TEST_MASK_SLACK : out_size;
    strlcpy(out, input, copy_limit);

    for (i = 0; out[i] != '\0'; i++) {
        if ((unsigned char)out[i] < 0x20 || (unsigned char)out[i] == 0x7F) {
            out[i] = ' ';
        }
    }

    if (config) {
        sanitize_configured_secrets(config, out, out_size);
    }
    for (i = 0; i < sizeof(LLM_TEST_SECRET_PATTERNS) / sizeof(LLM_TEST_SECRET_PATTERNS[0]); i++) {
        mask_pattern(out, out_size, &LLM_TEST_SECRET_PATTERNS[i]);
    }
    strip_url_credentials(out, out_size);

    /* Provider payload fragments (JSON bodies, HTML pages) are not user-facing. */
    for (i = 0; out[i] != '\0'; i++) {
        if (out[i] == '{' || out[i] == '[' || out[i] == '<') {
            out[i] = '\0';
            break;
        }
    }
    for (i = strlen(out); i > 0; i--) {
        if (out[i - 1] != ' ') {
            break;
        }
        out[i - 1] = '\0';
    }
    if (strlen(out) >= out_size) {
        out[out_size - 1] = '\0';
    }
}

bool http_server_llm_test_message_contains_any(const char *message,
                                               const char *const *markers,
                                               size_t count)
{
    size_t i;

    if (!message || !message[0] || !markers) {
        return false;
    }
    for (i = 0; i < count; i++) {
        if (markers[i] && find_ci(message, markers[i])) {
            return true;
        }
    }
    return false;
}

bool http_server_llm_test_text_contains_marker(const char *text, const char *marker)
{
    char normalized[LLM_TEST_MARKER_MAX];
    size_t marker_len = 0;
    size_t matched = 0;
    const char *cursor;

    if (!text || !marker) {
        return false;
    }
    for (cursor = marker; *cursor && marker_len + 1 < sizeof(normalized); cursor++) {
        if (isalnum((unsigned char)*cursor)) {
            normalized[marker_len++] = (char)toupper((unsigned char)*cursor);
        }
    }
    normalized[marker_len] = '\0';
    if (marker_len == 0) {
        return true;
    }

    for (cursor = text; *cursor; cursor++) {
        unsigned char value = (unsigned char)*cursor;
        char upper;

        if (!isalnum(value)) {
            continue;
        }
        upper = (char)toupper(value);
        if (upper == normalized[matched]) {
            matched++;
            if (matched == marker_len) {
                return true;
            }
        } else {
            matched = (upper == normalized[0]) ? 1 : 0;
        }
    }
    return false;
}

esp_err_t http_server_llm_test_make_user_messages(const char *prompt, cJSON **out_messages)
{
    cJSON *messages;
    cJSON *message;

    if (!prompt || !out_messages) {
        return ESP_ERR_INVALID_ARG;
    }
    messages = cJSON_CreateArray();
    message = cJSON_CreateObject();
    if (!messages || !message) {
        cJSON_Delete(messages);
        cJSON_Delete(message);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(message, "role", "user");
    cJSON_AddStringToObject(message, "content", prompt);
    cJSON_AddItemToArray(messages, message);
    *out_messages = messages;
    return ESP_OK;
}

static cJSON *build_assistant_message(const claw_llm_response_t *response)
{
    cJSON *message;

    if (!response) {
        return NULL;
    }
    if (response->raw_message_json && response->raw_message_json[0]) {
        message = cJSON_Parse(response->raw_message_json);
        if (message) {
            if (!cJSON_IsObject(message)) {
                cJSON_Delete(message);
                message = NULL;
            } else {
                cJSON *role = cJSON_GetObjectItemCaseSensitive(message, "role");

                if (!cJSON_IsString(role) || !role->valuestring || !role->valuestring[0]) {
                    cJSON_AddStringToObject(message, "role", "assistant");
                }
                return message;
            }
        }
    }

    if (!response->tool_calls || response->tool_call_count == 0) {
        return NULL;
    }
    message = cJSON_CreateObject();
    cJSON *calls = cJSON_CreateArray();

    if (!message || !calls) {
        cJSON_Delete(message);
        cJSON_Delete(calls);
        return NULL;
    }
    cJSON_AddStringToObject(message, "role", "assistant");
    for (size_t i = 0; i < response->tool_call_count; i++) {
        const claw_llm_tool_call_t *call = &response->tool_calls[i];
        cJSON *entry = cJSON_CreateObject();
        cJSON *function = cJSON_CreateObject();

        if (!entry || !function) {
            cJSON_Delete(entry);
            cJSON_Delete(function);
            cJSON_Delete(calls);
            cJSON_Delete(message);
            return NULL;
        }
        cJSON_AddStringToObject(entry, "id", call->id ? call->id : "");
        cJSON_AddStringToObject(entry, "type", "function");
        cJSON_AddStringToObject(function, "name", call->name ? call->name : "");
        cJSON_AddStringToObject(function, "arguments",
                                call->arguments_json ? call->arguments_json : "{}");
        cJSON_AddItemToObject(entry, "function", function);
        cJSON_AddItemToArray(calls, entry);
    }
    cJSON_AddItemToObject(message, "tool_calls", calls);
    if (response->reasoning_content && response->reasoning_content[0]) {
        cJSON_AddStringToObject(message, "reasoning_content", response->reasoning_content);
    }
    return message;
}

cJSON *http_server_llm_test_build_tool_followup_messages(
    const claw_llm_response_t *response,
    const claw_llm_tool_call_t *call)
{
    cJSON *messages = cJSON_CreateArray();
    cJSON *user = cJSON_CreateObject();
    cJSON *assistant = build_assistant_message(response);
    cJSON *tool = cJSON_CreateObject();

    if (!messages || !user || !assistant || !tool || !call || !call->id) {
        cJSON_Delete(messages);
        cJSON_Delete(user);
        cJSON_Delete(assistant);
        cJSON_Delete(tool);
        return NULL;
    }
    cJSON_AddStringToObject(user, "role", "user");
    cJSON_AddStringToObject(user, "content", HTTP_SERVER_LLM_TEST_TOOLS_PROMPT);
    cJSON_AddItemToArray(messages, user);
    cJSON_AddItemToArray(messages, assistant);
    cJSON_AddStringToObject(tool, "role", "tool");
    cJSON_AddStringToObject(tool, "tool_call_id", call->id);
    cJSON_AddStringToObject(tool, "content", LLM_TEST_TOOL_RESULT_JSON);
    cJSON_AddItemToArray(messages, tool);
    return messages;
}

const char *http_server_llm_test_validate_tool_call(
    const claw_llm_response_t *response,
    const claw_llm_tool_call_t **out_call)
{
    const claw_llm_tool_call_t *call;
    cJSON *arguments;
    cJSON *ok;
    bool valid;

    if (out_call) {
        *out_call = NULL;
    }
    if (!response || !out_call) {
        return "The tool turn produced no response.";
    }
    if (response->incomplete) {
        return "The model answer was truncated before the tool call.";
    }
    if (response->tool_call_count == 0) {
        return "The model did not call the test tool.";
    }
    if (response->tool_call_count != 1 || !response->tool_calls) {
        return "The model returned an unexpected number of tool calls.";
    }
    call = &response->tool_calls[0];
    if (!call->id || !call->id[0]) {
        return "The test tool call had no id.";
    }
    if (!call->name || strcmp(call->name, LLM_TEST_TOOL_NAME) != 0) {
        return "The model called an unexpected tool.";
    }
    arguments = call->arguments_json ? cJSON_Parse(call->arguments_json) : NULL;
    if (!arguments || !cJSON_IsObject(arguments)) {
        cJSON_Delete(arguments);
        return "The test tool arguments were not valid JSON.";
    }
    ok = cJSON_GetObjectItemCaseSensitive(arguments, "ok");
    valid = cJSON_IsBool(ok) && cJSON_IsTrue(ok);
    cJSON_Delete(arguments);
    if (!valid) {
        return "The test tool arguments did not contain ok=true.";
    }
    *out_call = call;
    return NULL;
}
