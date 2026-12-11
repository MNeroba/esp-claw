/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_json_body.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* Small objects are checked without touching the heap. Larger objects sort a
 * pointer array by key, which is bounded by the document and avoids the
 * quadratic comparison cost of a naive pairwise scan. */
#define HTTP_SERVER_JSON_INLINE_KEYS 8U

static bool json_body_is_whitespace(char value)
{
    return value == ' ' || value == '\t' || value == '\r' || value == '\n';
}

static int compare_object_keys(const void *left, const void *right)
{
    const cJSON *const *left_item = (const cJSON *const *)left;
    const cJSON *const *right_item = (const cJSON *const *)right;

    return strcmp((*left_item)->string, (*right_item)->string);
}

static bool object_has_duplicate_keys(const cJSON *object)
{
    size_t count = 0;

    for (const cJSON *item = object->child; item; item = item->next) {
        count++;
    }
    if (count < 2) {
        return false;
    }

    const cJSON *inline_keys[HTTP_SERVER_JSON_INLINE_KEYS];
    const cJSON **keys = inline_keys;
    bool heap_keys = false;

    if (count > HTTP_SERVER_JSON_INLINE_KEYS) {
        keys = malloc(count * sizeof(*keys));
        if (!keys) {
            /* Allocation failure must not turn an ambiguous body into an
             * accepted one. The bounded fallback is still O(n^2) only for the
             * current object, and the whole request is capped at 32 KiB. */
            for (const cJSON *left = object->child; left; left = left->next) {
                for (const cJSON *right = left->next; right; right = right->next) {
                    if (strcmp(left->string, right->string) == 0) {
                        return true;
                    }
                }
            }
            return false;
        }
        heap_keys = true;
    }

    size_t index = 0;
    for (const cJSON *item = object->child; item; item = item->next) {
        keys[index++] = item;
    }
    qsort(keys, count, sizeof(*keys), compare_object_keys);

    bool duplicate = false;
    for (index = 1; index < count; index++) {
        if (strcmp(keys[index - 1]->string, keys[index]->string) == 0) {
            duplicate = true;
            break;
        }
    }

    if (heap_keys) {
        free(keys);
    }
    return duplicate;
}

/* Walk every container, including objects nested in arrays. The raw-body
 * depth check below keeps this recursion bounded; scalar values need no
 * further scan. */
static bool node_has_duplicate_keys(const cJSON *node)
{
    if (!node) {
        return false;
    }
    if (cJSON_IsObject(node) && object_has_duplicate_keys(node)) {
        return true;
    }
    if (!cJSON_IsObject(node) && !cJSON_IsArray(node)) {
        return false;
    }
    for (const cJSON *child = node->child; child; child = child->next) {
        if (node_has_duplicate_keys(child)) {
            return true;
        }
    }
    return false;
}

/* cJSON decodes \u0000 to a NUL byte inside the string and keeps writing
 * after it, so the tree no longer reveals the full value to strlen()-based
 * readers. Reject the escape at the raw-body boundary, including in keys.
 * Escaped backslashes are consumed as one escape, so the literal text
 * "\\u0000" remains an ordinary accepted string. */
static bool string_has_nul_escape(const char *body, size_t length)
{
    bool in_string = false;
    size_t index = 0;

    while (index < length) {
        unsigned char c = (unsigned char)body[index];
        if (!in_string) {
            if (c == '"') {
                in_string = true;
            }
            index++;
            continue;
        }
        if (c == '"') {
            in_string = false;
            index++;
            continue;
        }
        if (c != '\\') {
            index++;
            continue;
        }
        if (index + 1 >= length) {
            return false; /* malformed; the parser rejects it */
        }
        if (body[index + 1] != 'u') {
            index += 2;
            continue;
        }
        if (index + 5 >= length) {
            return false; /* malformed; the parser rejects it */
        }
        bool all_zero = true;
        for (size_t i = 2; i <= 5; i++) {
            char hex = body[index + i];
            if (!((hex >= '0' && hex <= '9') ||
                  (hex >= 'a' && hex <= 'f') ||
                  (hex >= 'A' && hex <= 'F'))) {
                return false; /* malformed; the parser rejects it */
            }
            if (hex != '0') {
                all_zero = false;
            }
        }
        if (all_zero) {
            return true;
        }
        index += 6;
    }
    return false;
}

/* Bounded pre-parse structure scan. This is deliberately not a JSON parser:
 * it only counts container depth and a conservative allocation proxy outside
 * strings, so malformed input is still rejected by cJSON with the same
 * external result. Escapes are skipped so brackets/commas inside strings never
 * affect the counts. A malformed trailing escape is left for cJSON to reject;
 * the scan stops before reading past the received range. */
static bool body_structure_within_limits(const char *body, size_t length)
{
    size_t depth = 0;
    size_t tokens = 0;
    bool in_string = false;

    for (size_t index = 0; index < length; index++) {
        char c = body[index];

        if (in_string) {
            if (c == '\\') {
                index++; /* Skip the escaped byte; it cannot close the string. */
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }

        switch (c) {
        case '"':
            in_string = true;
            tokens++;
            break;
        case '{':
        case '[':
            if (++depth > HTTP_SERVER_JSON_MAX_DEPTH) {
                return false;
            }
            tokens++;
            break;
        case '}':
        case ']':
            if (depth > 0) {
                depth--;
            }
            break;
        case ',':
        case ':':
            tokens++;
            break;
        default:
            break;
        }
        if (tokens > HTTP_SERVER_JSON_MAX_TOKENS) {
            return false;
        }
    }
    return true;
}

static bool root_type_matches(const cJSON *root,
                              http_server_json_root_t expected_root)
{
    switch (expected_root) {
    case HTTP_SERVER_JSON_ROOT_OBJECT:
        return cJSON_IsObject(root);
    case HTTP_SERVER_JSON_ROOT_ARRAY:
        return cJSON_IsArray(root);
    case HTTP_SERVER_JSON_ROOT_ANY:
        return true;
    default:
        /* An unknown expectation is never treated as permissive. */
        return false;
    }
}

http_server_json_body_result_t http_server_json_body_parse(
    const char *body,
    size_t body_length,
    http_server_json_root_t expected_root,
    cJSON **out_root)
{
    if (!out_root) {
        return HTTP_SERVER_JSON_BODY_INVALID;
    }
    *out_root = NULL;
    if (!body || body_length == 0) {
        return HTTP_SERVER_JSON_BODY_INVALID;
    }
    if (body_length > HTTP_SERVER_JSON_MAX_BODY) {
        return HTTP_SERVER_JSON_BODY_TOO_LARGE;
    }
    /* A literal NUL can never appear in valid JSON and would terminate the
     * C-string cJSON hands to later cJSON_GetObjectItem* lookups. An escaped
     * \u0000 is decoded to the same unusable NUL byte, so reject it too. */
    if (memchr(body, '\0', body_length) != NULL ||
            string_has_nul_escape(body, body_length) ||
            !body_structure_within_limits(body, body_length)) {
        return HTTP_SERVER_JSON_BODY_INVALID;
    }

    /* Do not ask cJSON to skip trailing bytes: parse one value with the exact
     * received length and verify the remainder here, so the declared request
     * body cannot hide a second document behind valid whitespace-like bytes. */
    const char *parse_end = NULL;
    cJSON *root = cJSON_ParseWithLengthOpts(body, body_length, &parse_end, false);
    if (!root || !parse_end || parse_end < body ||
        (size_t)(parse_end - body) > body_length) {
        cJSON_Delete(root);
        return HTTP_SERVER_JSON_BODY_INVALID;
    }

    const char *cursor = parse_end;
    const char *end = body + body_length;
    while (cursor < end && json_body_is_whitespace(*cursor)) {
        cursor++;
    }
    if (cursor != end || !root_type_matches(root, expected_root) ||
            node_has_duplicate_keys(root)) {
        cJSON_Delete(root);
        return HTTP_SERVER_JSON_BODY_INVALID;
    }

    *out_root = root;
    return HTTP_SERVER_JSON_BODY_OK;
}
