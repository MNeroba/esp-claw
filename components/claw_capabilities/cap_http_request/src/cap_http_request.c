/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "cap_http_request.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "claw_cap.h"
#include "claw_utils_file.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"

static const char *TAG = "cap_http_request";

#define CAP_HTTP_REQUEST_TIMEOUT_MS_DEFAULT 15000
#define CAP_HTTP_REQUEST_MAX_BODY_DEFAULT   (16 * 1024)
#define CAP_HTTP_REQUEST_MAX_BODY_LIMIT     ((64 * 1024) - 1)
#define CAP_HTTP_REQUEST_MAX_FILE_LIMIT     2147483647
#define CAP_HTTP_REQUEST_ALLOWLIST_MAX      320
#define CAP_HTTP_REQUEST_REDIRECT_URL_MAX   512

typedef struct {
    char *data;
    size_t len;
    size_t cap;
    size_t max_len;
    claw_utils_file_txn_t file_txn;
    size_t file_bytes;
    size_t max_file_bytes;
    bool file_write_failed;
    bool save_requires_200;
    bool redirect_failed;
    bool truncated;
    bool check_redirect_allowlist;
    char redirect_location[CAP_HTTP_REQUEST_REDIRECT_URL_MAX];
} cap_http_request_buf_t;

typedef struct {
    char allowlist[CAP_HTTP_REQUEST_ALLOWLIST_MAX];
} cap_http_request_state_t;

static EXT_RAM_BSS_ATTR cap_http_request_state_t s_http_request = {0};

static bool cap_http_request_extract_url_host(const char *url, char *host, size_t host_size);
static bool cap_http_request_extract_redirect_host(const char *location,
                                                   esp_http_client_handle_t client,
                                                   char *host, size_t host_size);
static bool cap_http_request_host_allowed(const char *host);

/* Saving a GET result is a full download, not a range or error response.
 * Other body-bearing methods may return a complete successful 2xx body. */
static bool cap_http_request_save_status_allowed(const cap_http_request_buf_t *buf, int status)
{
    return buf->save_requires_200 ? status == 200 :
           (status >= 200 && status < 300 && status != 206);
}

static esp_err_t cap_http_request_event_handler(esp_http_client_event_t *event)
{
    cap_http_request_buf_t *buf = NULL;
    size_t append_len;

    if (!event) {
        return ESP_OK;
    }

    buf = (cap_http_request_buf_t *)event->user_data;

    switch (event->event_id) {
    case HTTP_EVENT_ON_HEADER:
        if (buf && buf->check_redirect_allowlist &&
                event->header_key && event->header_value &&
                strcasecmp(event->header_key, "Location") == 0) {
            strlcpy(buf->redirect_location, event->header_value, sizeof(buf->redirect_location));
        }
        break;

    case HTTP_EVENT_REDIRECT:
        if (buf && buf->check_redirect_allowlist) {
            char host[128] = {0};

            if (!buf->redirect_location[0] ||
                    !cap_http_request_extract_redirect_host(buf->redirect_location, event->client,
                            host, sizeof(host)) ||
                    !cap_http_request_host_allowed(host)) {
                ESP_LOGW(TAG, "Redirect to '%s' blocked by allowlist", buf->redirect_location);
                buf->redirect_failed = true;
                return ESP_FAIL;
            }
            ESP_LOGI(TAG, "Redirect to host '%s' allowed by allowlist", host);
            buf->redirect_location[0] = '\0';
            esp_err_t err = esp_http_client_set_redirection(event->client);
            if (err != ESP_OK) buf->redirect_failed = true;
            return err;
        }
        break;

    case HTTP_EVENT_ON_DATA:
        if (!buf || event->data_len <= 0) {
            break;
        }
        append_len = (size_t)event->data_len;

        if (buf->file_txn) {
            /* The SDK may dispatch bodies from redirects/auth challenges, and
             * may ignore this callback's return code. Keep failures sticky. */
            if (buf->file_write_failed || buf->truncated || buf->redirect_failed) return ESP_FAIL;
            if (!cap_http_request_save_status_allowed(buf, esp_http_client_get_status_code(event->client))) {
                break;
            }
            if (append_len > SIZE_MAX - buf->file_bytes ||
                    (buf->max_file_bytes && append_len > buf->max_file_bytes - buf->file_bytes)) {
                buf->truncated = true;
                return ESP_ERR_INVALID_SIZE;
            }
            if (claw_utils_file_txn_write(buf->file_txn, event->data, append_len) != ESP_OK) {
                buf->file_write_failed = true;
                return ESP_FAIL;
            }
            buf->file_bytes += append_len;
            break;
        }

        if (!buf->data) {
            break;
        }
        if (buf->max_len > 0 && buf->len + append_len > buf->max_len) {
            if (buf->len >= buf->max_len) {
                buf->truncated = true;
                break;
            }
            append_len = buf->max_len - buf->len;
            buf->truncated = true;
        }
        if (buf->len + append_len + 1 > buf->cap) {
            size_t new_cap = buf->cap * 2;
            char *new_data = NULL;

            if (new_cap < buf->len + append_len + 1) {
                new_cap = buf->len + append_len + 1;
            }
            new_data = realloc(buf->data, new_cap);
            if (!new_data) {
                return ESP_ERR_NO_MEM;
            }
            buf->data = new_data;
            buf->cap = new_cap;
        }
        memcpy(buf->data + buf->len, event->data, append_len);
        buf->len += append_len;
        buf->data[buf->len] = '\0';
        break;

    default:
        break;
    }

    return ESP_OK;
}

static bool cap_http_request_is_valid_method(const char *method, esp_http_client_method_t *out_method)
{
    if (!method || !method[0]) {
        *out_method = HTTP_METHOD_GET;
        return true;
    }

    if (strcasecmp(method, "GET") == 0) {
        *out_method = HTTP_METHOD_GET;
        return true;
    }
    if (strcasecmp(method, "POST") == 0) {
        *out_method = HTTP_METHOD_POST;
        return true;
    }
    if (strcasecmp(method, "PUT") == 0) {
        *out_method = HTTP_METHOD_PUT;
        return true;
    }
    if (strcasecmp(method, "PATCH") == 0) {
        *out_method = HTTP_METHOD_PATCH;
        return true;
    }
    if (strcasecmp(method, "DELETE") == 0) {
        *out_method = HTTP_METHOD_DELETE;
        return true;
    }
    if (strcasecmp(method, "HEAD") == 0) {
        *out_method = HTTP_METHOD_HEAD;
        return true;
    }

    return false;
}

static bool cap_http_request_extract_url_host(const char *url, char *host, size_t host_size)
{
    const char *scheme = NULL;
    const char *authority = NULL;
    const char *authority_end = NULL;
    const char *start = NULL;
    const char *at = NULL;
    const char *host_end = NULL;
    size_t host_len = 0;

    if (!url || !host || host_size == 0) {
        return false;
    }
    host[0] = '\0';

    scheme = strstr(url, "://");
    if (!scheme || (strncasecmp(url, "http://", 7) != 0 && strncasecmp(url, "https://", 8) != 0)) {
        return false;
    }
    authority = scheme + 3;
    authority_end = authority + strcspn(authority, "/?#");
    if (authority >= authority_end) {
        return false;
    }

    start = authority;
    for (const char *p = authority; p < authority_end; p++) {
        if (*p == '@') {
            at = p;
        }
    }
    if (at) {
        start = at + 1;
    }

    if (start >= authority_end) {
        return false;
    }

    if (*start == '[') {
        const char *closing = NULL;
        for (const char *p = start + 1; p < authority_end; p++) {
            if (*p == ']') {
                closing = p;
                break;
            }
        }
        if (!closing || closing == start + 1) {
            return false;
        }
        host_len = (size_t)(closing - (start + 1));
        if (host_len + 1 > host_size) {
            return false;
        }
        memcpy(host, start + 1, host_len);
        host[host_len] = '\0';
        return true;
    }

    host_end = start;
    while (host_end < authority_end && *host_end != ':') {
        host_end++;
    }
    if (host_end <= start) {
        return false;
    }
    host_len = (size_t)(host_end - start);
    if (host_len + 1 > host_size) {
        return false;
    }
    memcpy(host, start, host_len);
    host[host_len] = '\0';
    return true;
}

static bool cap_http_request_extract_redirect_host(const char *location,
                                                   esp_http_client_handle_t client,
                                                   char *host, size_t host_size)
{
    char current_url[CAP_HTTP_REQUEST_REDIRECT_URL_MAX];
    char protocol_relative_url[CAP_HTTP_REQUEST_REDIRECT_URL_MAX + 8];

    if (!location || !location[0] || !host || host_size == 0) {
        return false;
    }

    if (cap_http_request_extract_url_host(location, host, host_size)) {
        return true;
    }

    if (location[0] == '/' && location[1] == '/') {
        if (snprintf(protocol_relative_url, sizeof(protocol_relative_url), "https:%s", location) >=
                (int)sizeof(protocol_relative_url)) {
            return false;
        }
        return cap_http_request_extract_url_host(protocol_relative_url, host, host_size);
    }

    if (!client) {
        return false;
    }

    if (esp_http_client_get_url(client, current_url, sizeof(current_url)) != ESP_OK) {
        return false;
    }

    return cap_http_request_extract_url_host(current_url, host, host_size);
}

static bool cap_http_request_host_matches_allowlist_token(const char *host, const char *token)
{
    size_t host_len;
    size_t token_len;

    if (!host || !token || !host[0] || !token[0]) {
        return false;
    }

    host_len = strlen(host);
    token_len = strlen(token);

    if (token_len == 1 && token[0] == '*') {
        return true;
    }

    if (token_len >= 3 && token[0] == '*' && token[1] == '.') {
        const char *base = token + 2;
        const char *suffix = token + 1;
        size_t suffix_len = token_len - 1;

        if (strcasecmp(host, base) == 0) {
            return true;
        }
        return host_len > suffix_len &&
               strcasecmp(host + host_len - suffix_len, suffix) == 0;
    }

    if (token[0] == '.') {
        const char *exact = token + 1;
        size_t token_with_dot_len = token_len;

        if (strcasecmp(host, exact) == 0) {
            return true;
        }
        return host_len > token_with_dot_len &&
               strcasecmp(host + host_len - token_with_dot_len, token) == 0;
    }

    return strcasecmp(host, token) == 0;
}

static bool cap_http_request_host_allowed(const char *host)
{
    char allowlist_copy[CAP_HTTP_REQUEST_ALLOWLIST_MAX];
    char *saveptr = NULL;
    char *token = NULL;

    if (!host || !host[0] || !s_http_request.allowlist[0]) {
        return false;
    }

    strlcpy(allowlist_copy, s_http_request.allowlist, sizeof(allowlist_copy));
    for (token = strtok_r(allowlist_copy, ",", &saveptr);
            token;
            token = strtok_r(NULL, ",", &saveptr)) {
        char *start = token;
        char *end = NULL;

        while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n') {
            start++;
        }
        end = start + strlen(start);
        while (end > start &&
                (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) {
            end--;
        }
        *end = '\0';
        if (!start[0]) {
            continue;
        }
        if (start[0] == '[' && end > start + 1 && end[-1] == ']') {
            start++;
            end[-1] = '\0';
        }
        if (cap_http_request_host_matches_allowlist_token(host, start)) {
            return true;
        }
    }

    return false;
}

static esp_err_t cap_http_request_execute(const char *input_json,
                                          const claw_cap_call_context_t *ctx,
                                          char *output,
                                          size_t output_size)
{
    cJSON *input = NULL;
    cJSON *url_item = NULL;
    cJSON *method_item = NULL;
    cJSON *headers_item = NULL;
    cJSON *body_item = NULL;
    cJSON *timeout_item = NULL;
    cJSON *max_body_item = NULL;
    cJSON *save_path_item = NULL;
    cJSON *max_file_item = NULL;
    cap_http_request_buf_t buf = {0};
    esp_http_client_config_t config = {0};
    esp_http_client_handle_t client = NULL;
    esp_http_client_method_t method = HTTP_METHOD_GET;
    esp_err_t err = ESP_OK;
    int status = 0;
    int timeout_ms = CAP_HTTP_REQUEST_TIMEOUT_MS_DEFAULT;
    int max_body_bytes = CAP_HTTP_REQUEST_MAX_BODY_DEFAULT;
    int max_file_bytes = 0;
    const char *save_path = NULL;
    char host[128] = {0};

    (void)ctx;

    if (!output || output_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!s_http_request.allowlist[0]) {
        snprintf(output, output_size,
                 "Error: HTTP allowlist is empty; configure search_http_allowlist first");
        return ESP_ERR_INVALID_STATE;
    }

    input = cJSON_Parse(input_json);
    if (!input) {
        snprintf(output, output_size, "Error: invalid input JSON");
        return ESP_ERR_INVALID_ARG;
    }

    url_item = cJSON_GetObjectItem(input, "url");
    method_item = cJSON_GetObjectItem(input, "method");
    headers_item = cJSON_GetObjectItem(input, "headers");
    body_item = cJSON_GetObjectItem(input, "body");
    timeout_item = cJSON_GetObjectItem(input, "timeout_ms");
    max_body_item = cJSON_GetObjectItem(input, "max_body_bytes");
    save_path_item = cJSON_GetObjectItem(input, "save_path");
    max_file_item = cJSON_GetObjectItem(input, "max_file_bytes");

    if (!cJSON_IsString(url_item) || !url_item->valuestring || !url_item->valuestring[0]) {
        cJSON_Delete(input);
        snprintf(output, output_size, "Error: missing url");
        return ESP_ERR_INVALID_ARG;
    }
    if (strncasecmp(url_item->valuestring, "http://", 7) != 0 &&
            strncasecmp(url_item->valuestring, "https://", 8) != 0) {
        cJSON_Delete(input);
        snprintf(output, output_size, "Error: url must start with http:// or https://");
        return ESP_ERR_INVALID_ARG;
    }
    if (!cap_http_request_extract_url_host(url_item->valuestring, host, sizeof(host))) {
        cJSON_Delete(input);
        snprintf(output, output_size, "Error: invalid url host");
        return ESP_ERR_INVALID_ARG;
    }
    if (!cap_http_request_host_allowed(host)) {
        cJSON_Delete(input);
        snprintf(output, output_size, "Error: host '%s' is not in allowlist", host);
        return ESP_ERR_INVALID_STATE;
    }
    if (method_item && (!cJSON_IsString(method_item) ||
                        !cap_http_request_is_valid_method(method_item->valuestring, &method))) {
        cJSON_Delete(input);
        snprintf(output, output_size, "Error: method must be GET/POST/PUT/PATCH/DELETE/HEAD");
        return ESP_ERR_INVALID_ARG;
    }
    if (timeout_item) {
        if (!cJSON_IsNumber(timeout_item) ||
                timeout_item->valueint <= 0 ||
                timeout_item->valueint > 120000) {
            cJSON_Delete(input);
            snprintf(output, output_size, "Error: timeout_ms must be an integer in [1, 120000]");
            return ESP_ERR_INVALID_ARG;
        }
        timeout_ms = timeout_item->valueint;
    }
    if (max_body_item) {
        if (!cJSON_IsNumber(max_body_item) ||
                max_body_item->valueint <= 0 ||
                max_body_item->valueint > CAP_HTTP_REQUEST_MAX_BODY_LIMIT) {
            cJSON_Delete(input);
            snprintf(output,
                     output_size,
                     "Error: max_body_bytes must be an integer in [1, %d]",
                     CAP_HTTP_REQUEST_MAX_BODY_LIMIT);
            return ESP_ERR_INVALID_ARG;
        }
        max_body_bytes = max_body_item->valueint;
    }
    if (save_path_item) {
        if (!cJSON_IsString(save_path_item) ||
                !save_path_item->valuestring ||
                !save_path_item->valuestring[0]) {
            cJSON_Delete(input);
            snprintf(output, output_size, "Error: save_path must be a non-empty string");
            return ESP_ERR_INVALID_ARG;
        }
        save_path = save_path_item->valuestring;
        if (method == HTTP_METHOD_HEAD) {
            cJSON_Delete(input);
            snprintf(output, output_size, "Error: HEAD does not accept save_path");
            return ESP_ERR_INVALID_ARG;
        }
    }
    if (max_file_item) {
        if (!save_path) {
            cJSON_Delete(input);
            snprintf(output, output_size, "Error: max_file_bytes requires save_path");
            return ESP_ERR_INVALID_ARG;
        }
        if (!cJSON_IsNumber(max_file_item) ||
                max_file_item->valueint <= 0 ||
                max_file_item->valueint > CAP_HTTP_REQUEST_MAX_FILE_LIMIT) {
            cJSON_Delete(input);
            snprintf(output,
                     output_size,
                     "Error: max_file_bytes must be an integer in [1, %d]",
                     CAP_HTTP_REQUEST_MAX_FILE_LIMIT);
            return ESP_ERR_INVALID_ARG;
        }
        max_file_bytes = max_file_item->valueint;
    }
    if (body_item && !cJSON_IsString(body_item)) {
        cJSON_Delete(input);
        snprintf(output, output_size, "Error: body must be a string");
        return ESP_ERR_INVALID_ARG;
    }
    if (headers_item && !cJSON_IsObject(headers_item)) {
        cJSON_Delete(input);
        snprintf(output, output_size, "Error: headers must be an object");
        return ESP_ERR_INVALID_ARG;
    }
    if (body_item &&
            (method == HTTP_METHOD_GET || method == HTTP_METHOD_HEAD) &&
            body_item->valuestring &&
            body_item->valuestring[0]) {
        cJSON_Delete(input);
        snprintf(output, output_size, "Error: GET/HEAD does not accept body");
        return ESP_ERR_INVALID_ARG;
    }

    if (save_path) {
        err = claw_utils_file_txn_begin(save_path, &buf.file_txn);
        if (err != ESP_OK) {
            cJSON_Delete(input);
            snprintf(output, output_size, "Error: cannot stage save_path; check destination and recovery files");
            return err;
        }
        buf.max_file_bytes = (size_t)max_file_bytes;
        buf.save_requires_200 = method == HTTP_METHOD_GET;
    } else {
        buf.cap = ((size_t)max_body_bytes + 1 < 4096) ? (size_t)max_body_bytes + 1 : 4096;
        buf.data = calloc(1, buf.cap);
        if (!buf.data) {
            cJSON_Delete(input);
            snprintf(output, output_size, "Error: out of memory");
            return ESP_ERR_NO_MEM;
        }
        buf.max_len = (size_t)max_body_bytes;
    }
    buf.check_redirect_allowlist = true;

    config.url = url_item->valuestring;
    config.event_handler = cap_http_request_event_handler;
    config.user_data = &buf;
    config.timeout_ms = timeout_ms;
    config.buffer_size = 4096;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.disable_auto_redirect = true;

    client = esp_http_client_init(&config);
    if (!client) {
        claw_utils_file_txn_abort(buf.file_txn);
        free(buf.data);
        cJSON_Delete(input);
        snprintf(output, output_size, "Error: failed to init HTTP client");
        return ESP_FAIL;
    }

    err = esp_http_client_set_method(client, method);
    if (err == ESP_OK && headers_item) {
        cJSON *header = NULL;

        cJSON_ArrayForEach(header, headers_item) {
            if (header->string && cJSON_IsString(header) && header->valuestring) {
                err = esp_http_client_set_header(client, header->string, header->valuestring);
                if (err != ESP_OK) break;
            }
        }
    }
    if (err == ESP_OK && body_item && body_item->valuestring) {
        err = esp_http_client_set_post_field(client, body_item->valuestring, strlen(body_item->valuestring));
    }

    const char *failure = "http request failed";
    if (err == ESP_OK) {
        err = esp_http_client_perform(client);
        status = esp_http_client_get_status_code(client);
    }
    if (buf.file_txn) {
        if (buf.file_write_failed) {
            err = ESP_FAIL;
            failure = "failed to write response file";
        } else if (buf.truncated) {
            err = ESP_ERR_INVALID_SIZE;
            failure = "response file exceeds size limit";
        } else if (buf.redirect_failed) {
            err = ESP_FAIL;
            failure = "redirect rejected";
        } else if (err == ESP_OK) {
            int64_t length = esp_http_client_get_content_length(client);
            if (!cap_http_request_save_status_allowed(&buf, status)) {
                err = ESP_FAIL;
                failure = "HTTP status not eligible for save_path";
            } else if (!esp_http_client_is_complete_data_received(client) ||
                       (!esp_http_client_is_chunked_response(client) &&
                        (length < 0 || (uint64_t)length != (uint64_t)buf.file_bytes))) {
                err = ESP_FAIL;
                failure = "incomplete response file";
            }
        }
    }
    esp_err_t cleanup_err = esp_http_client_cleanup(client);
    if (err == ESP_OK && cleanup_err != ESP_OK) err = cleanup_err;

    if (err != ESP_OK) {
        claw_utils_file_txn_abort(buf.file_txn);
        free(buf.data);
        snprintf(output, output_size, "Error: %s (%s; HTTP %d)",
                 failure, esp_err_to_name(err), status);
        cJSON_Delete(input);
        return err;
    }

    if (save_path) {
        err = claw_utils_file_txn_commit(buf.file_txn);
        if (err != ESP_OK) {
            snprintf(output, output_size,
                     "Error: failed to finalize save_path; check destination and recovery files before retrying");
        } else {
            snprintf(output, output_size,
                     "HTTP %d\nSaved response body to %s (%zu bytes)", status, save_path, buf.file_bytes);
        }
    } else {
        snprintf(output, output_size, "HTTP %d%s\n%s",
                 status, buf.truncated ? " (body truncated)" : "", buf.data ? buf.data : "");
    }
    free(buf.data);
    cJSON_Delete(input);
    return err;
}

static const claw_cap_descriptor_t s_http_request_descriptors[] = {
    {
        .id = "http_request",
        .name = "http_request",
        .family = "system",
        .description = "Call a standard HTTP endpoint with allowlist protection.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json =
        "{\"type\":\"object\",\"properties\":{\"url\":{\"type\":\"string\"},"
        "\"method\":{\"type\":\"string\",\"enum\":[\"GET\",\"POST\",\"PUT\",\"PATCH\",\"DELETE\",\"HEAD\"]},"
        "\"headers\":{\"type\":\"object\",\"additionalProperties\":{\"type\":\"string\"}},"
        "\"body\":{\"type\":\"string\"},"
        "\"save_path\":{\"type\":\"string\"},"
        "\"timeout_ms\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":120000},"
        "\"max_body_bytes\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":65535},"
        "\"max_file_bytes\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":2147483647}},"
        "\"required\":[\"url\"]}",
        .execute = cap_http_request_execute,
    },
};

static const claw_cap_group_t s_http_request_group = {
    .group_id = "cap_http_request",
    .descriptors = s_http_request_descriptors,
    .descriptor_count = sizeof(s_http_request_descriptors) / sizeof(s_http_request_descriptors[0]),
};

esp_err_t cap_http_request_register_group(void)
{
    if (claw_cap_group_exists(s_http_request_group.group_id)) {
        return ESP_OK;
    }

    return claw_cap_register_group(&s_http_request_group);
}

esp_err_t cap_http_request_set_allowlist(const char *allowlist_csv)
{
    if (!allowlist_csv) {
        return ESP_ERR_INVALID_ARG;
    }

    strlcpy(s_http_request.allowlist, allowlist_csv, sizeof(s_http_request.allowlist));
    return ESP_OK;
}
