/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

#include "http_server_runtime_diag.h"

#define HTTP_SERVER_JSON_SMALL_BUFFER (64U * 1024U)
static char *s_json_small_buffer;

esp_err_t http_server_send_embedded_file(httpd_req_t *req,
                                         const uint8_t *start,
                                         const uint8_t *end,
                                         const char *content_type)
{
    size_t content_len = (size_t)(end - start);
    httpd_resp_set_type(req, content_type);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    httpd_resp_set_hdr(req, "Pragma", "no-cache");

    while (content_len > 0) {
        size_t chunk_len = content_len < HTTP_SERVER_SCRATCH_SIZE ? content_len : HTTP_SERVER_SCRATCH_SIZE;
        esp_err_t err = httpd_resp_send_chunk(req, (const char *)start, chunk_len);
        if (err != ESP_OK) {
            return err;
        }
        start += chunk_len;
        content_len -= chunk_len;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

void http_server_json_add_string(cJSON *root, const char *key, const char *value)
{
    cJSON_AddStringToObject(root, key, value ? value : "");
}

esp_err_t http_server_send_json_response(httpd_req_t *req, cJSON *root)
{
    http_server_runtime_diag_mark(HTTP_SERVER_DIAG_STAGE_JSON_SEND, 0);
    /* cJSON normally allocates an unbounded string after the tree already
     * exists. Use one reusable 64 KiB PSRAM buffer for ordinary responses and
     * the bounded 256 KiB buffer only for a genuinely large response. The HTTP
     * server is single-task, so the small buffer is not shared concurrently. */
    if (!s_json_small_buffer) {
        s_json_small_buffer = heap_caps_malloc(HTTP_SERVER_JSON_SMALL_BUFFER,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    char *payload = s_json_small_buffer;
    size_t capacity = s_json_small_buffer ? HTTP_SERVER_JSON_SMALL_BUFFER : 0;
    cJSON_bool printed = capacity ?
        cJSON_PrintPreallocated(root, payload, (int)capacity, false) : false;
    bool large = false;
    if (!printed) {
        capacity = HTTP_SERVER_JSON_MAX_RESPONSE + 8;
        payload = heap_caps_malloc(capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        large = true;
        if (!payload) {
            http_server_runtime_diag_note_alloc_tag(0x4a534f4eu);
            cJSON_Delete(root);
            httpd_resp_send_500(req);
            return ESP_ERR_NO_MEM;
        }
        printed = cJSON_PrintPreallocated(root, payload,
                                          (int)HTTP_SERVER_JSON_MAX_RESPONSE, false);
    }
    cJSON_Delete(root);
    if (!printed) {
        ESP_LOGE("http_server_json", "JSON response exceeds %u bytes",
                 (unsigned)HTTP_SERVER_JSON_MAX_RESPONSE);
        if (large) free(payload);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "JSON response too large");
        return ESP_ERR_INVALID_SIZE;
    }
    size_t payload_len = strlen(payload);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    esp_err_t err = httpd_resp_sendstr(req, payload);
    if (large) free(payload);
    http_server_runtime_diag_mark(HTTP_SERVER_DIAG_STAGE_JSON_SENT, (uint32_t)payload_len);
    return err;
}

esp_err_t http_server_parse_json_body(httpd_req_t *req, cJSON **out_root)
{
    http_server_runtime_diag_mark(HTTP_SERVER_DIAG_STAGE_JSON_PARSE, 0);
    if (!out_root) {
        return ESP_ERR_INVALID_ARG;
    }
    /* A rejected body never exposes a tree, so handlers cannot mutate state
     * from a partially accepted document. */
    *out_root = NULL;
    if (req->content_len <= 0 || req->content_len > HTTP_SERVER_JSON_MAX_BODY) {
        return ESP_ERR_INVALID_ARG;
    }

    char *body = calloc(1, req->content_len + 1);
    if (!body) {
        http_server_runtime_diag_note_alloc_tag(0x50415253u); /* PARS */
        return ESP_ERR_NO_MEM;
    }

    int received = 0;
    while (received < req->content_len) {
        int ret = httpd_req_recv(req, body + received, req->content_len - received);
        if (ret <= 0) {
            free(body);
            return (ret == HTTPD_SOCK_ERR_TIMEOUT) ? ESP_ERR_TIMEOUT : ESP_FAIL;
        }
        received += ret;
    }

    /* Reject embedded NULs, trailing documents, duplicate object keys and a
     * non-object root before the tree is exposed to a mutation handler.
     * Every current JSON mutation endpoint has an object contract; a future
     * endpoint that intentionally accepts another root must state that
     * expectation explicitly instead of weakening this shared reader. */
    cJSON *root = NULL;
    http_server_json_body_result_t parse_result =
        http_server_json_body_parse(body, (size_t)received,
                                    HTTP_SERVER_JSON_ROOT_OBJECT, &root);
    free(body);
    if (parse_result != HTTP_SERVER_JSON_BODY_OK) {
        /* Keep every invalid-body path on the same generic 400 contract; the
         * helper never returns a tree for a rejected document. */
        return ESP_ERR_INVALID_ARG;
    }

    *out_root = root;
    http_server_runtime_diag_mark(HTTP_SERVER_DIAG_STAGE_JSON_PARSED, (uint32_t)req->content_len);
    return ESP_OK;
}

void http_server_json_read_string(cJSON *root, const char *key, char *buffer, size_t buffer_size)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (cJSON_IsString(item)) {
        strlcpy(buffer, item->valuestring, buffer_size);
    }
}
