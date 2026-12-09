/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "llm/claw_llm_http_transport.h"

#include "llm/claw_llm_profile.h"
#include "llm/claw_llm_diag.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "claw_http.h"

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "llm_http";

#if defined(__GNUC__)
__attribute__((weak))
#endif
void claw_llm_diag_checkpoint(uint32_t stage, uint32_t detail)
{
    (void)stage;
    (void)detail;
}

#define CLAW_LLM_HTTP_RB_INITIAL_CAP 4096
#define CLAW_LLM_HTTP_RB_SHRINK_MIN_SAVINGS (4U * 1024U)
#define CLAW_LLM_HTTP_MAX_RESPONSE_BYTES (512U * 1024U)
#define CLAW_LLM_HTTP_MAX_REQUEST_BYTES (4U * 1024U * 1024U)
#define CLAW_LLM_HTTP_PSRAM_THRESHOLD 16384U
#define CLAW_LLM_HTTP_STATUS_UNAUTHORIZED 401

#define CLAW_LLM_HTTP_US_PER_MS 1000

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} response_buffer_t;

/** Receive callback context: the body buffer plus the optional profiling
 *  first-byte timestamp. Keeping the timestamp here avoids restructuring the
 *  HTTP path for time-to-first-byte measurement. */
typedef struct {
    response_buffer_t buffer;
    bool measure_ttfb;
    int64_t first_byte_us;
} response_receive_t;

static uint32_t size_to_u32(size_t value)
{
    return value > UINT32_MAX ? UINT32_MAX : (uint32_t)value;
}

/* Elapsed microseconds -> milliseconds; 0 means "not measured" for the profile
 * (a phase shorter than 1 ms cannot be distinguished from an unmeasured one). */
static uint32_t elapsed_us_to_ms(int64_t started_us, int64_t ended_us)
{
    int64_t elapsed_us = ended_us - started_us;

    if (elapsed_us <= 0) {
        return 0;
    }
    return size_to_u32((size_t)(elapsed_us / CLAW_LLM_HTTP_US_PER_MS));
}

static bool request_cancelled(void *ctx)
{
    return ctx && *(volatile bool *)ctx;
}

/* Upper bound for an excerpt of an untrusted provider error message. */
#define CLAW_LLM_ERROR_DETAIL_MAX_CHARS 160U

static char *dup_printf(const char *fmt, ...)
{
    va_list args;
    va_list copy;
    int needed;
    char *buf;

    va_start(args, fmt);
    va_copy(copy, args);
    needed = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (needed < 0) {
        va_end(args);
        return NULL;
    }

    buf = calloc(1, (size_t)needed + 1);
    if (!buf) {
        va_end(args);
        return NULL;
    }

    vsnprintf(buf, (size_t)needed + 1, fmt, args);
    va_end(args);
    return buf;
}

static bool json_body_utf8_is_valid(const char *body)
{
    const unsigned char *s = (const unsigned char *)body;

    if (!body) return false;
    while (*s) {
        unsigned char c = *s++;
        if (c < 0x20 || c == 0x7f) return false;
        if (c < 0x80) continue;
        size_t remaining;
        uint32_t cp;
        if ((c & 0xe0) == 0xc0) {
            remaining = 1;
            cp = c & 0x1f;
            if (cp < 2) return false;
        } else if ((c & 0xf0) == 0xe0) {
            remaining = 2;
            cp = c & 0x0f;
        } else if ((c & 0xf8) == 0xf0) {
            remaining = 3;
            cp = c & 0x07;
        } else {
            return false;
        }
        for (size_t i = 0; i < remaining; i++) {
            if ((*s & 0xc0) != 0x80) return false;
            cp = (cp << 6) | (*s++ & 0x3f);
        }
        if ((remaining == 2 && cp < 0x800) ||
                (remaining == 3 && cp < 0x10000) ||
                (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) {
            return false;
        }
    }
    return true;
}

static char *sanitize_utf8_body_copy(const char *body)
{
    size_t src = 0;
    size_t dst = 0;
    size_t len = 0;
    char *sanitized = NULL;

    if (!body) {
        return NULL;
    }

    len = strlen(body);
    sanitized = calloc(1, len + 1);
    if (!sanitized) {
        return NULL;
    }

    while (body[src]) {
        unsigned char c = (unsigned char)body[src];

        if (c < 0x80) {
            sanitized[dst++] = body[src++];
        } else if (c >= 0xC2 && c <= 0xDF) {
            if (body[src + 1] && ((unsigned char)body[src + 1] & 0xC0) == 0x80) {
                sanitized[dst++] = body[src++];
                sanitized[dst++] = body[src++];
            } else {
                sanitized[dst++] = ' ';
                src++;
            }
        } else if (c >= 0xE0 && c <= 0xEF) {
            if (body[src + 1] && body[src + 2] &&
                    ((unsigned char)body[src + 1] & 0xC0) == 0x80 &&
                    ((unsigned char)body[src + 2] & 0xC0) == 0x80) {
                sanitized[dst++] = body[src++];
                sanitized[dst++] = body[src++];
                sanitized[dst++] = body[src++];
            } else {
                sanitized[dst++] = ' ';
                src++;
            }
        } else if (c >= 0xF0 && c <= 0xF4) {
            if (body[src + 1] && body[src + 2] && body[src + 3] &&
                    ((unsigned char)body[src + 1] & 0xC0) == 0x80 &&
                    ((unsigned char)body[src + 2] & 0xC0) == 0x80 &&
                    ((unsigned char)body[src + 3] & 0xC0) == 0x80) {
                sanitized[dst++] = body[src++];
                sanitized[dst++] = body[src++];
                sanitized[dst++] = body[src++];
                sanitized[dst++] = body[src++];
            } else {
                sanitized[dst++] = ' ';
                src++;
            }
        } else {
            sanitized[dst++] = ' ';
            src++;
        }
    }

    sanitized[dst] = '\0';
    return sanitized;
}

static esp_err_t response_buffer_init(response_buffer_t *buffer)
{
    if (!buffer) return ESP_ERR_INVALID_ARG;
    buffer->data = calloc(1, CLAW_LLM_HTTP_RB_INITIAL_CAP);
    if (!buffer->data) return ESP_ERR_NO_MEM;
    buffer->cap = CLAW_LLM_HTTP_RB_INITIAL_CAP;
    buffer->len = 0;
    return ESP_OK;
}

static char *response_buffer_grow(char *old, size_t old_cap, size_t new_cap)
{
    if (new_cap <= CLAW_LLM_HTTP_PSRAM_THRESHOLD) {
        return realloc(old, new_cap);
    }
    if (old && old_cap > CLAW_LLM_HTTP_PSRAM_THRESHOLD) {
        /* Already in PSRAM: realloc can extend/move without a second explicit
         * full-size allocation from this layer. */
        return heap_caps_realloc(old, new_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    char *next = heap_caps_malloc(new_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!next) return NULL;
    if (old && old_cap) memcpy(next, old, old_cap);
    free(old);
    return next;
}

static esp_err_t response_buffer_append(response_buffer_t *buffer, const char *data, size_t len)
{
    if (!buffer || !data || !buffer->data) return ESP_ERR_INVALID_ARG;
    if (len > CLAW_LLM_HTTP_MAX_RESPONSE_BYTES - buffer->len ||
            buffer->len + len + 1 > CLAW_LLM_HTTP_MAX_RESPONSE_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t needed = buffer->len + len + 1;
    if (needed > buffer->cap) {
        size_t cap = buffer->cap;
        while (cap < needed) {
            if (cap > CLAW_LLM_HTTP_MAX_RESPONSE_BYTES / 2) {
                cap = CLAW_LLM_HTTP_MAX_RESPONSE_BYTES;
                break;
            }
            cap *= 2;
        }
        if (cap < needed) return ESP_ERR_INVALID_SIZE;
        char *grown = response_buffer_grow(buffer->data, buffer->cap, cap);
        if (!grown) return ESP_ERR_NO_MEM;
        buffer->data = grown;
        buffer->cap = cap;
    }
    memcpy(buffer->data + buffer->len, data, len);
    buffer->len += len;
    buffer->data[buffer->len] = '\0';
    return ESP_OK;
}

/* Receiving is complete. Release significant growth slack before the parser
 * allocates its JSON tree; failed shrinking must never discard a valid reply.
 * Buffers above the transition threshold were allocated in PSRAM by grow(). */
static void response_buffer_trim(response_buffer_t *buffer)
{
    if (!buffer || !buffer->data || buffer->len >= buffer->cap) return;
    size_t needed = buffer->len + 1;
    if (buffer->cap - needed < CLAW_LLM_HTTP_RB_SHRINK_MIN_SAVINGS) return;

    char *trimmed = buffer->cap > CLAW_LLM_HTTP_PSRAM_THRESHOLD
        ? heap_caps_realloc(buffer->data, needed, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
        : realloc(buffer->data, needed);
    if (trimmed) {
        buffer->data = trimmed;
        buffer->cap = needed;
    }
}

static void response_buffer_free(response_buffer_t *buffer)
{
    if (!buffer) {
        return;
    }

    free(buffer->data);
    memset(buffer, 0, sizeof(*buffer));
}

static esp_err_t receive_body(const char *data, size_t size, void *ctx)
{
    response_receive_t *receive = (response_receive_t *)ctx;

    if (!receive) {
        return ESP_ERR_INVALID_ARG;
    }
    /* First body byte of the final response; redirects are followed inside
     * claw_http_send(), so this is the time to the first byte the caller could
     * ever parse. */
    if (receive->measure_ttfb && receive->first_byte_us == 0 && size > 0) {
        receive->first_byte_us = esp_timer_get_time();
    }
    return response_buffer_append(&receive->buffer, data, size);
}

static char *join_url(const char *base_url, const char *path)
{
    bool base_has_slash = base_url[0] && base_url[strlen(base_url) - 1] == '/';
    bool path_has_slash = path[0] == '/';

    if (!path[0]) {
        return strdup(base_url);
    }
    if (base_has_slash && path_has_slash) {
        return dup_printf("%s%s", base_url, path + 1);
    }
    if (!base_has_slash && !path_has_slash) {
        return dup_printf("%s/%s", base_url, path);
    }
    return dup_printf("%s%s", base_url, path);
}

/** Copy at most `max_chars` characters of a provider message, replacing
 *  control characters so the result is a single printable line. Provider
 *  bodies are untrusted and can be large or contain echoed request data, so
 *  the excerpt is bounded here and masked later by the presentation layer. */
static char *bounded_provider_text(const char *text, size_t max_chars)
{
    size_t length;
    size_t i;
    char *out;

    if (!text) {
        return NULL;
    }
    length = strnlen(text, max_chars);
    out = calloc(1, length + 1);
    if (!out) {
        return NULL;
    }
    for (i = 0; i < length; i++) {
        unsigned char c = (unsigned char)text[i];

        out[i] = (c < 0x20 || c == 0x7F) ? ' ' : (char)c;
    }
    return out;
}

static char *parse_error_message_body(const char *body, int status)
{
    cJSON *root;
    cJSON *error;
    cJSON *message;
    char *detail;
    char *fallback;

    if (!body || !body[0]) {
        return dup_printf("HTTP %d", status);
    }

    root = cJSON_Parse(body);
    if (!root) {
        /* Never echo an unparseable provider body: it may contain request
         * fragments. The status code is enough to act on. */
        return dup_printf("HTTP %d (unparseable error body)", status);
    }

    error = cJSON_GetObjectItem(root, "error");
    if (error && cJSON_IsObject(error)) {
        message = cJSON_GetObjectItem(error, "message");
        if (message && cJSON_IsString(message) && message->valuestring[0]) {
            detail = bounded_provider_text(message->valuestring,
                                           CLAW_LLM_ERROR_DETAIL_MAX_CHARS);
            cJSON_Delete(root);
            if (!detail) {
                return NULL;
            }
            fallback = dup_printf("HTTP %d: %s", status, detail);
            free(detail);
            return fallback;
        }
    }

    message = cJSON_GetObjectItem(root, "message");
    if (message && cJSON_IsString(message) && message->valuestring[0]) {
        detail = bounded_provider_text(message->valuestring,
                                       CLAW_LLM_ERROR_DETAIL_MAX_CHARS);
        cJSON_Delete(root);
        if (!detail) {
            return NULL;
        }
        fallback = dup_printf("HTTP %d: %s", status, detail);
        free(detail);
        return fallback;
    }

    cJSON_Delete(root);
    return dup_printf("HTTP %d", status);
}

esp_err_t claw_llm_http_post_json(const claw_llm_http_json_request_t *request,
                                  claw_llm_http_response_t *out_response,
                                  char **out_error_message)
{
    response_receive_t receive = {0};
    claw_endpoint_request_t local_request;
    const claw_endpoint_request_t *budget;
    esp_http_client_config_t config = {0};
    esp_http_client_handle_t client = NULL;
    char *sanitized_body = NULL;
    bool sanitized_owned = false;
    int status_code = 0;
    uint32_t profile_request_bytes = 0;
    int64_t http_started_us = 0;
    esp_err_t err;

    if (out_response) {
        memset(out_response, 0, sizeof(*out_response));
    }
    if (out_error_message) {
        *out_error_message = NULL;
    }
    if (!request || !request->url || !request->body || !out_response || !out_error_message) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t request_len = strlen(request->body);
    if (request_len > CLAW_LLM_HTTP_MAX_REQUEST_BYTES) {
        *out_error_message = dup_printf("LLM request body exceeds %u-byte limit",
                                        (unsigned)CLAW_LLM_HTTP_MAX_REQUEST_BYTES);
        return ESP_ERR_INVALID_SIZE;
    }
    if (json_body_utf8_is_valid(request->body)) {
        /* The transport only reads the body; keep the caller's immutable buffer
         * instead of duplicating a potentially multi-hundred-KiB JSON string. */
        sanitized_body = (char *)request->body;
    } else {
        sanitized_body = sanitize_utf8_body_copy(request->body);
        sanitized_owned = true;
        if (!sanitized_body) {
            *out_error_message = dup_printf("Out of memory sanitizing HTTP request body");
            ESP_LOGE(TAG, "OOM sanitizing HTTP request body");
            return ESP_ERR_NO_MEM;
        }
    }

    err = response_buffer_init(&receive.buffer);
    if (err != ESP_OK) {
        *out_error_message = dup_printf("Out of memory allocating HTTP buffer");
        ESP_LOGE(TAG, "OOM allocating HTTP response buffer");
        goto cleanup;
    }
    /* Profiling is opt-in and measured in milliseconds. http_total covers the
     * send plus the response-body read of one attempt; request setup, context
     * building and JSON parsing stay outside it. time_to_first_byte needs the
     * receive callback, so the flag is set before the send. */
    receive.measure_ttfb = claw_llm_profile_is_enabled();
    if (receive.measure_ttfb) {
        profile_request_bytes = size_to_u32(strlen(sanitized_body));
        claw_llm_profile_note_request_json(profile_request_bytes);
    }

    claw_endpoint_request_init(&local_request, request->timeout_ms,
                                request_cancelled, (void *)request->abort_flag);
    budget = request->endpoint_request ? request->endpoint_request : &local_request;
    err = claw_endpoint_request_check(budget);
    if (err != ESP_OK) {
        *out_error_message = dup_printf("HTTP request stopped: %s", claw_endpoint_err_to_name(err));
        goto cleanup;
    }
    config.url = request->url;
    config.is_async = true;
    config.timeout_ms = claw_endpoint_request_remaining_ms(budget);
    config.buffer_size = 4096;
    config.buffer_size_tx = 4096;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    /* This async streaming client owns its lifecycle. The perform-based reuse
     * pool may contain synchronous clients, so this path does not opt in. */

    client = esp_http_client_init(&config);
    if (!client) {
        *out_error_message = dup_printf("Failed to create HTTP client");
        ESP_LOGE(TAG, "Failed to create HTTP client for %s", request->url);
        err = ESP_FAIL;
        goto cleanup;
    }

    err = esp_http_client_set_method(client, HTTP_METHOD_POST);
    if (err == ESP_OK) err = esp_http_client_set_header(client, "Content-Type", "application/json");
    if (err != ESP_OK) {
        *out_error_message = dup_printf("Failed to configure HTTP request");
        goto cleanup;
    }
    if (request->headers && request->header_count > 0) {
        size_t i;

        for (i = 0; i < request->header_count; i++) {
            const claw_llm_http_header_t *header = &request->headers[i];

            if (!header->name || !header->name[0] || !header->value) {
                continue;
            }
            err = esp_http_client_set_header(client, header->name, header->value);
            if (err != ESP_OK) {
                *out_error_message = dup_printf("Failed to set HTTP request header: %s", header->name);
                goto cleanup;
            }
        }
    }

    ESP_LOGD(TAG, "POST %s", request->url);
    if (receive.measure_ttfb) {
        http_started_us = esp_timer_get_time();
    }
    claw_llm_diag_checkpoint(42, profile_request_bytes); /* TLS/HTTP */
    err = claw_http_send(client, sanitized_body, budget, receive_body, &receive);
    claw_llm_diag_checkpoint(43, size_to_u32(receive.buffer.len)); /* response received */
    if (err == ESP_ERR_INVALID_SIZE) {
        *out_error_message = dup_printf("LLM response exceeds %u-byte limit",
                                        (unsigned)CLAW_LLM_HTTP_MAX_RESPONSE_BYTES);
        goto cleanup;
    }
    if (receive.measure_ttfb) {
        int64_t http_ended_us = esp_timer_get_time();
        uint32_t http_ms = elapsed_us_to_ms(http_started_us, http_ended_us);
        uint32_t ttfb_ms = receive.first_byte_us > 0 ?
                           elapsed_us_to_ms(http_started_us, receive.first_byte_us) : 0;

        /* Response bytes actually received (before parsing), including a
         * provider error body. A request that failed before any body byte was
         * received reports 0 response bytes. */
        claw_llm_profile_note_http(profile_request_bytes,
                                   size_to_u32(receive.buffer.len),
                                   http_ms,
                                   ttfb_ms);
    }
    if (err != ESP_OK) {
        *out_error_message = dup_printf("HTTP request failed: %s", claw_endpoint_err_to_name(err));
        goto cleanup;
    }

    status_code = esp_http_client_get_status_code(client);
    out_response->status_code = status_code;
    ESP_LOGD(TAG, "HTTP status=%d", status_code);
    response_buffer_trim(&receive.buffer);
    if (status_code != 200) {
        err = ESP_FAIL;
        *out_error_message = parse_error_message_body(receive.buffer.data, status_code);
        /* Log the status only: the provider message is untrusted and may
         * carry request fragments. The error string is redacted by the
         * presentation layer before it reaches any API response. */
        ESP_LOGE(TAG, "LLM request failed with HTTP status %d", status_code);
        goto cleanup;
    }

    out_response->status_code = status_code;
    out_response->body = receive.buffer.data;
    receive.buffer.data = NULL;
    err = ESP_OK;

cleanup:
    if (sanitized_owned) free(sanitized_body);
    if (client) {
        esp_http_client_cleanup(client);
    }
    response_buffer_free(&receive.buffer);
    return err;
}

static char *endpoint_error_message(esp_err_t err)
{
    if (err == CLAW_ENDPOINT_ERR_CREDENTIAL_EXCHANGE) {
        return dup_printf("LLM key exchange failed");
    }
    return dup_printf("LLM endpoint is unavailable: %s", claw_endpoint_err_to_name(err));
}

static esp_err_t credentials_rejected(char **error_message)
{
    char *detail = *error_message;

    *error_message = dup_printf("LLM verification failed: %s", detail ? detail : "HTTP 401");
    free(detail);
    return CLAW_ENDPOINT_ERR_CREDENTIAL_REJECTED;
}

static esp_err_t post_endpoint_once(claw_endpoint_handle_t endpoint,
                                    const char *path,
                                    const claw_llm_http_json_request_t *request,
                                    const claw_endpoint_request_t *budget,
                                    claw_llm_http_response_t *out_response,
                                    char **out_error_message,
                                    bool *out_retry)
{
    claw_endpoint_resolved_t resolved = {0};
    claw_llm_http_json_request_t resolved_request = *request;
    claw_llm_http_header_t *headers = NULL;
    size_t header_count;
    char *url = NULL;
    esp_err_t err;

    *out_retry = false;
    err = claw_endpoint_acquire(endpoint, budget, &resolved);
    if (err != ESP_OK) {
        *out_error_message = endpoint_error_message(err);
        ESP_LOGE(TAG, "%s", *out_error_message ? *out_error_message : "LLM endpoint is unavailable");
        return err;
    }

    header_count = resolved.header_count + request->header_count;
    url = join_url(resolved.url, path);
    headers = header_count ? calloc(header_count, sizeof(*headers)) : NULL;
    if (!url || (header_count && !headers)) {
        *out_error_message = dup_printf("Out of memory building HTTP request");
        err = ESP_ERR_NO_MEM;
        goto cleanup;
    }
    for (size_t i = 0; i < resolved.header_count; i++) {
        headers[i].name = resolved.headers[i].name;
        headers[i].value = resolved.headers[i].value;
    }
    for (size_t i = 0; i < request->header_count; i++) {
        for (size_t j = 0; j < resolved.header_count; j++) {
            if (request->headers[i].name &&
                    strcasecmp(request->headers[i].name, resolved.headers[j].name) == 0) {
                *out_error_message = dup_printf("Protocol header conflicts with endpoint header: %s",
                                                resolved.headers[j].name);
                err = ESP_ERR_INVALID_ARG;
                goto cleanup;
            }
        }
        headers[resolved.header_count + i] = request->headers[i];
    }

    resolved_request.url = url;
    resolved_request.endpoint_request = budget;
    resolved_request.headers = headers;
    resolved_request.header_count = header_count;
    err = claw_llm_http_post_json(&resolved_request, out_response, out_error_message);
    if (err == ESP_OK) {
        (void)claw_endpoint_report(endpoint, &resolved, CLAW_ENDPOINT_OUTCOME_ACCEPTED);
    } else if (out_response->status_code == CLAW_LLM_HTTP_STATUS_UNAUTHORIZED) {
        *out_retry = claw_endpoint_report(endpoint, &resolved, CLAW_ENDPOINT_OUTCOME_REJECTED);
        if (!*out_retry) {
            err = credentials_rejected(out_error_message);
        }
    }

cleanup:
    free(headers);
    free(url);
    claw_endpoint_resolved_free(&resolved);
    return err;
}

esp_err_t claw_llm_http_post_endpoint(claw_endpoint_handle_t endpoint,
                                      const char *path,
                                      const claw_llm_http_json_request_t *request,
                                      claw_llm_http_response_t *out_response,
                                      char **out_error_message)
{
    bool retry = false;
    esp_err_t err;
    claw_endpoint_request_t budget;

    if (out_response) {
        memset(out_response, 0, sizeof(*out_response));
    }
    if (out_error_message) {
        *out_error_message = NULL;
    }
    if (!endpoint || !path || !request || request->url || !request->body ||
            (request->header_count && !request->headers) || !out_response || !out_error_message) {
        return ESP_ERR_INVALID_ARG;
    }

    claw_endpoint_request_init(&budget, request->timeout_ms,
                                request_cancelled, (void *)request->abort_flag);
    err = post_endpoint_once(endpoint, path, request, &budget, out_response, out_error_message, &retry);
    if (!retry) {
        return err;
    }

    ESP_LOGW(TAG, "Endpoint credentials rejected, retrying once with new credentials");
    free(*out_error_message);
    *out_error_message = NULL;
    err = post_endpoint_once(endpoint, path, request, &budget, out_response, out_error_message, &retry);
    if (retry) {
        err = credentials_rejected(out_error_message);
    }
    return err;
}

void claw_llm_http_response_free(claw_llm_http_response_t *response)
{
    if (!response) {
        return;
    }

    free(response->body);
    memset(response, 0, sizeof(*response));
}
