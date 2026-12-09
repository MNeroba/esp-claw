/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Telegram Bot API transport: JSON calls, plain replies, HTML replies with a
 * plain-text fallback, inline keyboards, message editing, generated-file
 * uploads and long-message chunking.
 */
#include "cap_im_tg_internal.h"
#include "cap_im_tg_markdown.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_utils_string.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "cap_im_tg_http";

/* Telegram counts decoded visible text (UTF-16 units), not HTML bytes. Keep a
 * small margin below the 4096 API limit for entity/counting edge cases. */
#define CAP_IM_TG_HTML_VISIBLE_LIMIT 4000U

static char s_quick_chat_id[32];
static char s_quick_message_id[24];
static portMUX_TYPE s_quick_lock = portMUX_INITIALIZER_UNLOCKED;

static bool cap_im_tg_response_is_not_modified(const char *response);

#define CAP_IM_TG_API_BASE           "https://api.telegram.org"
#define CAP_IM_TG_HTTP_RESP_INIT     2048
#define CAP_IM_TG_HTTP_RESP_MAX      (512 * 1024)
#define CAP_IM_TG_HTTP_TIMEOUT_MS    25000
#define CAP_IM_TG_HTTP_RX_BUFFER     2048
#define CAP_IM_TG_RATE_LIMIT_RETRY_MAX_S 2U
#define CAP_IM_TG_MULTIPART_BOUNDARY "----espclawtgboundary"
#define CAP_IM_TG_CAPTION_MAX        1024
#define CAP_IM_TG_FILENAME_MAX       96
#define CAP_IM_TG_DOCUMENT_MAX_BYTES (256 * 1024)

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool overflow;
} cap_im_tg_http_resp_t;

static esp_err_t cap_im_tg_http_event_handler(esp_http_client_event_t *event)
{
    cap_im_tg_http_resp_t *resp = (cap_im_tg_http_resp_t *)event->user_data;

    if (!resp || event->event_id != HTTP_EVENT_ON_DATA || event->data_len <= 0) {
        return ESP_OK;
    }
    if (resp->len + (size_t)event->data_len + 1 > CAP_IM_TG_HTTP_RESP_MAX) {
        resp->overflow = true;
        return ESP_OK;
    }
    if (resp->len + (size_t)event->data_len + 1 > resp->cap) {
        size_t new_cap = resp->cap ? resp->cap * 2 : CAP_IM_TG_HTTP_RESP_INIT;

        while (new_cap < resp->len + (size_t)event->data_len + 1) {
            new_cap *= 2;
        }
        char *tmp = realloc(resp->buf, new_cap);
        if (!tmp) {
            return ESP_ERR_NO_MEM;
        }
        resp->buf = tmp;
        resp->cap = new_cap;
    }
    memcpy(resp->buf + resp->len, event->data, (size_t)event->data_len);
    resp->len += (size_t)event->data_len;
    resp->buf[resp->len] = '\0';
    return ESP_OK;
}

static char *cap_im_tg_http_build_url(const char *method)
{
    const char *token = cap_im_tg_bot_token();
    int needed;
    char *url;

    if (!method || !token || !token[0]) {
        return NULL;
    }
    needed = snprintf(NULL, 0, "%s/bot%s/%s", CAP_IM_TG_API_BASE, token, method);
    if (needed < 0) {
        return NULL;
    }
    url = calloc(1, (size_t)needed + 1);
    if (url) {
        snprintf(url, (size_t)needed + 1, "%s/bot%s/%s", CAP_IM_TG_API_BASE, token, method);
    }
    return url;
}

static void cap_im_tg_http_apply_config(esp_http_client_config_t *config,
                                        const char *url,
                                        cap_im_tg_http_resp_t *resp)
{
    memset(config, 0, sizeof(*config));
    config->url = url;
    config->event_handler = cap_im_tg_http_event_handler;
    config->user_data = resp;
    config->timeout_ms = CAP_IM_TG_HTTP_TIMEOUT_MS;
    config->buffer_size = CAP_IM_TG_HTTP_RX_BUFFER;
    config->buffer_size_tx = CAP_IM_TG_HTTP_RX_BUFFER;
    config->crt_bundle_attach = esp_crt_bundle_attach;
#ifdef CONFIG_HTTP_REUSE_ENABLE
    config->keep_alive_enable = true;
#endif
}

/* Only an explicit rejection is safe to repeat. In particular, a malformed
 * success response or a transport timeout may follow an accepted send. */
static esp_err_t cap_im_tg_http_response_result(int status, const char *response,
                                                uint32_t *retry_delay_ms)
{
    esp_err_t err = ESP_FAIL;
    cJSON *root = cJSON_ParseWithOpts(response, NULL, true);
    const cJSON *ok = cJSON_GetObjectItemCaseSensitive(root, "ok");
    const cJSON *code = cJSON_GetObjectItemCaseSensitive(root, "error_code");
    const char *description = cJSON_GetStringValue(
        cJSON_GetObjectItemCaseSensitive(root, "description"));

    *retry_delay_ms = 0;
    if (status >= 200 && status < 300 && cJSON_IsTrue(ok)) {
        err = ESP_OK;
    } else if (cJSON_IsFalse(ok) && cJSON_IsNumber(code)) {
        if (status == 400 && code->valuedouble == 400 && description &&
                (strstr(description, "can't parse entities") ||
                 strstr(description, "can't find end of the entity"))) {
            /* This code is reserved for the confirmed HTML rejection below. */
            err = ESP_ERR_INVALID_RESPONSE;
        } else if (status == 429 && code->valuedouble == 429) {
            const cJSON *parameters = cJSON_GetObjectItemCaseSensitive(root, "parameters");
            const cJSON *delay = cJSON_GetObjectItemCaseSensitive(parameters, "retry_after");
            if (cJSON_IsNumber(delay) && delay->valuedouble >= 1 &&
                    delay->valuedouble <= CAP_IM_TG_RATE_LIMIT_RETRY_MAX_S &&
                    delay->valuedouble == (uint32_t)delay->valuedouble) {
                *retry_delay_ms = (uint32_t)delay->valuedouble * 1000U;
            }
        }
    }
    cJSON_Delete(root);
    return err;
}

static esp_err_t cap_im_tg_api_call_once(const char *method, const char *body_json,
                                         char **out_response, uint32_t *retry_delay_ms)
{
    cap_im_tg_http_resp_t resp = {0};
    esp_http_client_config_t config;
    esp_http_client_handle_t client = NULL;
    char *url = NULL;
    esp_err_t err;
    int status;

    *retry_delay_ms = 0;
    if (!method) {
        return ESP_ERR_INVALID_ARG;
    }
    if (out_response) {
        *out_response = NULL;
    }
    url = cap_im_tg_http_build_url(method);
    if (!url) {
        return ESP_ERR_INVALID_STATE;
    }
    resp.buf = calloc(1, CAP_IM_TG_HTTP_RESP_INIT);
    if (!resp.buf) {
        free(url);
        return ESP_ERR_NO_MEM;
    }
    resp.cap = CAP_IM_TG_HTTP_RESP_INIT;

    cap_im_tg_http_apply_config(&config, url, &resp);
    client = esp_http_client_init(&config);
    if (!client) {
        free(url);
        free(resp.buf);
        return ESP_FAIL;
    }
    if (body_json) {
        esp_http_client_set_method(client, HTTP_METHOD_POST);
        esp_http_client_set_header(client, "Content-Type", "application/json");
        esp_http_client_set_post_field(client, body_json, (int)strlen(body_json));
    }

    err = esp_http_client_perform(client);
    status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    free(url);

    if (err != ESP_OK) {
        free(resp.buf);
        /* An HTTP parser failure is not a Telegram HTML entity rejection. */
        return err == ESP_ERR_INVALID_RESPONSE ? ESP_FAIL : err;
    }
    if (resp.overflow) {
        free(resp.buf);
        return ESP_ERR_INVALID_SIZE;
    }
    err = cap_im_tg_http_response_result(status, resp.buf, retry_delay_ms);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Telegram API %s failed: http=%d (%s)", method, status,
                 esp_err_to_name(err));
        free(resp.buf);
        return err;
    }
    if (out_response) {
        *out_response = resp.buf;
    } else {
        free(resp.buf);
    }
    return ESP_OK;
}

esp_err_t cap_im_tg_api_call(const char *method, const char *body_json, char **out_response)
{
    uint32_t retry_delay_ms = 0;
    esp_err_t err = cap_im_tg_api_call_once(method, body_json, out_response, &retry_delay_ms);

    if (err != ESP_OK && retry_delay_ms) {
        /* All response/TLS resources are released before this short wait. One
         * retry stays local to the rejected API call, never the whole answer.
         * Longer flood-control waits fail promptly instead of blocking poll. */
        vTaskDelay(pdMS_TO_TICKS(retry_delay_ms));
        err = cap_im_tg_api_call_once(method, body_json, out_response, &retry_delay_ms);
    }
    return err;
}

/* ------------------------------------------------------------------------ */
/* Plain text sending                                                       */
/* ------------------------------------------------------------------------ */

static size_t cap_im_tg_chunk_length(const char *text, size_t remaining)
{
    if (remaining <= CAP_IM_TG_TEXT_CHUNK) {
        return remaining;
    }
    size_t len = claw_utils_utf8_prefix_len(text, CAP_IM_TG_TEXT_CHUNK);

    if (len == 0) {
        return 0;
    }
    /* Prefer a newline boundary in the last quarter of the chunk. */
    for (size_t i = len; i > len - len / 4 && i > 0; i--) {
        if (text[i - 1] == '\n') {
            return i;
        }
    }
    return len;
}

static esp_err_t cap_im_tg_send_json(const char *method,
                                     cJSON *body,
                                     char **out_response)
{
    char *body_json;
    esp_err_t err;

    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    body_json = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!body_json) {
        return ESP_ERR_NO_MEM;
    }
    err = cap_im_tg_api_call(method, body_json, out_response);
    free(body_json);
    return err;
}

static void cap_im_tg_add_markup(cJSON *body, const char *reply_markup_json)
{
    cJSON *markup;

    if (!body || !reply_markup_json || !reply_markup_json[0]) {
        return;
    }
    markup = cJSON_Parse(reply_markup_json);
    if (markup) {
        cJSON_AddItemToObject(body, "reply_markup", markup);
    }
}

esp_err_t cap_im_tg_api_send_text(const char *chat_id, const char *text)
{
    return cap_im_tg_api_send_markup(chat_id, text, NULL);
}

esp_err_t cap_im_tg_api_send_markup(const char *chat_id,
                                    const char *text,
                                    const char *reply_markup_json)
{
    size_t text_len;
    size_t offset = 0;
    esp_err_t last_err = ESP_OK;

    if (!chat_id || !text) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!cap_im_tg_chat_is_admin(chat_id)) {
        ESP_LOGW(TAG, "Blocked Telegram send to a non-admin chat");
        return ESP_ERR_INVALID_ARG;
    }
    if (!cap_im_tg_bot_token()[0]) {
        return ESP_ERR_INVALID_STATE;
    }

    text_len = strlen(text);
    if (text_len == 0) {
        return ESP_OK;
    }

    while (offset < text_len) {
        size_t chunk_len = cap_im_tg_chunk_length(text + offset, text_len - offset);
        char *chunk = NULL;
        cJSON *body = NULL;

        if (chunk_len == 0) {
            return ESP_ERR_INVALID_ARG;
        }
        chunk = calloc(1, chunk_len + 1);
        if (!chunk) {
            return ESP_ERR_NO_MEM;
        }
        memcpy(chunk, text + offset, chunk_len);

        body = cJSON_CreateObject();
        if (body) {
            cJSON_AddStringToObject(body, "chat_id", chat_id);
            cJSON_AddStringToObject(body, "text", chunk);
            cJSON_AddBoolToObject(body, "disable_web_page_preview", true);
            /* Attach the keyboard to the last chunk only: the reply_markup
             * belongs to the message the user should interact with. */
            if (offset + chunk_len >= text_len) {
                cap_im_tg_add_markup(body, reply_markup_json);
            }
        }
        /* cJSON owns its text copy; release the source before serialization/TLS. */
        free(chunk);
        last_err = cap_im_tg_send_json("sendMessage", body, NULL);
        if (last_err != ESP_OK) {
            ESP_LOGW(TAG, "sendMessage failed: %s", esp_err_to_name(last_err));
            return last_err;
        }
        offset += chunk_len;
    }
    return last_err;
}

esp_err_t cap_im_tg_api_send_menu(const char *chat_id,
                                  const char *text,
                                  const char *reply_markup_json,
                                  char *out_message_id,
                                  size_t out_size)
{
    cJSON *body;
    char *response = NULL;
    esp_err_t err;

    if (out_message_id && out_size > 0) {
        out_message_id[0] = '\0';
    }
    if (!chat_id || !text) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!cap_im_tg_chat_is_admin(chat_id)) {
        return ESP_ERR_INVALID_ARG;
    }
    body = cJSON_CreateObject();
    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(body, "chat_id", chat_id);
    cJSON_AddStringToObject(body, "text", text);
    cJSON_AddBoolToObject(body, "disable_web_page_preview", true);
    cap_im_tg_add_markup(body, reply_markup_json);
    err = cap_im_tg_send_json("sendMessage", body, &response);
    if (err == ESP_OK && response && out_message_id && out_size > 0) {
        cJSON *root = cJSON_Parse(response);
        cJSON *result = cJSON_GetObjectItem(root, "result");
        cJSON *id = cJSON_IsObject(result) ? cJSON_GetObjectItem(result, "message_id") : NULL;

        if (cJSON_IsNumber(id)) {
            snprintf(out_message_id, out_size, "%lld", (long long)id->valuedouble);
        }
        cJSON_Delete(root);
    }
    free(response);
    return err;
}

esp_err_t cap_im_tg_api_clear_markup(const char *chat_id, const char *message_id)
{
    cJSON *body;
    char *response = NULL;
    esp_err_t err;

    if (!chat_id || !message_id) {
        return ESP_ERR_INVALID_ARG;
    }
    body = cJSON_CreateObject();
    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(body, "chat_id", chat_id);
    cJSON_AddStringToObject(body, "message_id", message_id);
    cJSON *markup = cJSON_CreateObject();
    cJSON *empty = cJSON_CreateArray();

    if (!markup || !empty) {
        cJSON_Delete(markup);
        cJSON_Delete(empty);
        cJSON_Delete(body);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddItemToObject(markup, "inline_keyboard", empty);
    cJSON_AddItemToObject(body, "reply_markup", markup);
    err = cap_im_tg_send_json("editMessageReplyMarkup", body, &response);
    if (err != ESP_OK && cap_im_tg_response_is_not_modified(response)) {
        err = ESP_OK;
    }
    free(response);
    return err;
}

static bool cap_im_tg_response_is_not_modified(const char *response)
{
    return response && strstr(response, "message is not modified") != NULL;
}

esp_err_t cap_im_tg_api_edit_markup(const char *chat_id,
                                    const char *message_id,
                                    const char *text,
                                    const char *reply_markup_json,
                                    bool *out_unchanged)
{
    cJSON *body;
    char *response = NULL;
    esp_err_t err;

    if (out_unchanged) {
        *out_unchanged = false;
    }
    if (!chat_id || !message_id || !text) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!cap_im_tg_chat_is_admin(chat_id)) {
        return ESP_ERR_INVALID_ARG;
    }
    body = cJSON_CreateObject();
    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(body, "chat_id", chat_id);
    cJSON_AddStringToObject(body, "message_id", message_id);
    cJSON_AddStringToObject(body, "text", text);
    cJSON_AddBoolToObject(body, "disable_web_page_preview", true);
    cap_im_tg_add_markup(body, reply_markup_json);

    err = cap_im_tg_send_json("editMessageText", body, &response);
    if (err != ESP_OK && cap_im_tg_response_is_not_modified(response)) {
        if (out_unchanged) {
            *out_unchanged = true;
        }
        err = ESP_OK;
    }
    free(response);
    return err;
}

esp_err_t cap_im_tg_api_edit_text(const char *chat_id,
                                  const char *message_id,
                                  const char *text,
                                  bool *out_unchanged)
{
    return cap_im_tg_api_edit_markup(chat_id, message_id, text, NULL, out_unchanged);
}

esp_err_t cap_im_tg_api_answer_callback(const char *callback_id,
                                        const char *text,
                                        bool show_alert)
{
    cJSON *body;

    if (!callback_id) {
        return ESP_ERR_INVALID_ARG;
    }
    body = cJSON_CreateObject();
    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(body, "callback_query_id", callback_id);
    if (text && text[0]) {
        cJSON_AddStringToObject(body, "text", text);
    }
    cJSON_AddBoolToObject(body, "show_alert", show_alert);
    return cap_im_tg_send_json("answerCallbackQuery", body, NULL);
}

esp_err_t cap_im_tg_api_delete_message(const char *chat_id, const char *message_id)
{
    cJSON *body;

    if (!chat_id || !message_id) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!cap_im_tg_chat_is_admin(chat_id)) {
        return ESP_ERR_INVALID_ARG;
    }
    body = cJSON_CreateObject();
    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(body, "chat_id", chat_id);
    cJSON_AddStringToObject(body, "message_id", message_id);
    return cap_im_tg_send_json("deleteMessage", body, NULL);
}

esp_err_t cap_im_tg_api_send_chat_action(const char *chat_id, const char *action)
{
    cJSON *body;

    if (!chat_id || !action) {
        return ESP_ERR_INVALID_ARG;
    }
    body = cJSON_CreateObject();
    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(body, "chat_id", chat_id);
    cJSON_AddStringToObject(body, "action", action);
    return cap_im_tg_send_json("sendChatAction", body, NULL);
}

esp_err_t cap_im_tg_api_set_my_commands(const char *commands_json,
                                        const char *language_code,
                                        const char *scope_json)
{
    cJSON *body = NULL;
    cJSON *commands = NULL;
    cJSON *scope = NULL;

    if (!commands_json) {
        return ESP_ERR_INVALID_ARG;
    }
    commands = cJSON_Parse(commands_json);
    if (!cJSON_IsArray(commands)) {
        cJSON_Delete(commands);
        return ESP_ERR_INVALID_ARG;
    }
    body = cJSON_CreateObject();
    if (!body) {
        cJSON_Delete(commands);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddItemToObject(body, "commands", commands);
    if (language_code && language_code[0]) {
        cJSON_AddStringToObject(body, "language_code", language_code);
    }
    if (scope_json && scope_json[0]) {
        scope = cJSON_Parse(scope_json);
        if (scope) {
            cJSON_AddItemToObject(body, "scope", scope);
        }
    }
    return cap_im_tg_send_json("setMyCommands", body, NULL);
}

esp_err_t cap_im_tg_api_get_me(char *out_username, size_t out_size)
{
    char *response = NULL;
    cJSON *root = NULL;
    cJSON *result = NULL;
    cJSON *username;
    esp_err_t err;

    if (!out_username || out_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    out_username[0] = '\0';
    err = cap_im_tg_api_call("getMe", NULL, &response);
    if (err != ESP_OK) {
        return err;
    }
    root = cJSON_Parse(response);
    free(response);
    if (!root) {
        return ESP_FAIL;
    }
    result = cJSON_GetObjectItem(root, "result");
    username = cJSON_IsObject(result) ? cJSON_GetObjectItem(result, "username") : NULL;
    if (!cJSON_IsString(username) || !username->valuestring) {
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    strlcpy(out_username, username->valuestring, out_size);
    cJSON_Delete(root);
    return ESP_OK;
}

/* ------------------------------------------------------------------------ */
/* Multipart upload of generated text                                       */
/* ------------------------------------------------------------------------ */

static esp_err_t cap_im_tg_http_write_all(esp_http_client_handle_t client,
                                          const char *data,
                                          size_t len)
{
    size_t total = 0;

    while (total < len) {
        int written = esp_http_client_write(client, data + total, (int)(len - total));

        if (written <= 0) {
            return ESP_FAIL;
        }
        total += (size_t)written;
    }
    return ESP_OK;
}

esp_err_t cap_im_tg_api_send_text_document(const char *chat_id,
                                           const char *filename,
                                           const char *text,
                                           const char *caption)
{
    esp_http_client_config_t config;
    esp_http_client_handle_t client = NULL;
    cap_im_tg_http_resp_t resp = {0};
    char *url = NULL;
    char preamble[512];
    char file_header[256];
    char closing[96];
    size_t text_len;
    size_t content_length;
    int preamble_len;
    int header_len;
    int closing_len;
    int status;
    esp_err_t err = ESP_FAIL;
    const char *safe_name = (filename && filename[0]) ? filename : "esp-claw.txt";
    const char *safe_caption = (caption && caption[0]) ? caption : "ESP-Claw";

    if (!chat_id || !text) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!cap_im_tg_chat_is_admin(chat_id)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!cap_im_tg_bot_token()[0]) {
        return ESP_ERR_INVALID_STATE;
    }
    text_len = strlen(text);
    if (text_len == 0 || text_len > CAP_IM_TG_DOCUMENT_MAX_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }

    url = cap_im_tg_http_build_url("sendDocument");
    resp.buf = calloc(1, CAP_IM_TG_HTTP_RESP_INIT);
    if (!url || !resp.buf) {
        free(url);
        free(resp.buf);
        return ESP_ERR_NO_MEM;
    }
    resp.cap = CAP_IM_TG_HTTP_RESP_INIT;

    preamble_len = snprintf(preamble, sizeof(preamble),
                            "--" CAP_IM_TG_MULTIPART_BOUNDARY "\r\n"
                            "Content-Disposition: form-data; name=\"chat_id\"\r\n\r\n"
                            "%s\r\n"
                            "--" CAP_IM_TG_MULTIPART_BOUNDARY "\r\n"
                            "Content-Disposition: form-data; name=\"caption\"\r\n\r\n"
                            "%.*s\r\n",
                            chat_id,
                            CAP_IM_TG_CAPTION_MAX, safe_caption);
    header_len = snprintf(file_header, sizeof(file_header),
                          "--" CAP_IM_TG_MULTIPART_BOUNDARY "\r\n"
                          "Content-Disposition: form-data; name=\"document\"; filename=\"%s\"\r\n"
                          "Content-Type: text/plain; charset=utf-8\r\n\r\n",
                          safe_name);
    closing_len = snprintf(closing, sizeof(closing),
                           "\r\n--" CAP_IM_TG_MULTIPART_BOUNDARY "--\r\n");
    if (preamble_len <= 0 || (size_t)preamble_len >= sizeof(preamble) ||
            header_len <= 0 || (size_t)header_len >= sizeof(file_header) ||
            closing_len <= 0 || (size_t)closing_len >= sizeof(closing)) {
        free(url);
        free(resp.buf);
        return ESP_ERR_INVALID_SIZE;
    }
    content_length = (size_t)preamble_len + (size_t)header_len + text_len +
                     (size_t)closing_len;

    cap_im_tg_http_apply_config(&config, url, &resp);
    config.method = HTTP_METHOD_POST;
    client = esp_http_client_init(&config);
    if (!client) {
        free(url);
        free(resp.buf);
        return ESP_FAIL;
    }
    esp_http_client_set_header(client,
                               "Content-Type",
                               "multipart/form-data; boundary=" CAP_IM_TG_MULTIPART_BOUNDARY);

    err = esp_http_client_open(client, (int)content_length);
    if (err == ESP_OK) {
        err = cap_im_tg_http_write_all(client, preamble, (size_t)preamble_len);
    }
    if (err == ESP_OK) {
        err = cap_im_tg_http_write_all(client, file_header, (size_t)header_len);
    }
    if (err == ESP_OK) {
        err = cap_im_tg_http_write_all(client, text, text_len);
    }
    if (err == ESP_OK) {
        err = cap_im_tg_http_write_all(client, closing, (size_t)closing_len);
    }
    if (err == ESP_OK && esp_http_client_fetch_headers(client) < 0) {
        err = ESP_FAIL;
    }
    status = esp_http_client_get_status_code(client);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    free(url);

    if (err == ESP_OK && status != 200) {
        ESP_LOGW(TAG, "sendDocument failed: http=%d %s", status, resp.buf ? resp.buf : "");
        err = ESP_FAIL;
    }
    free(resp.buf);
    return err;
}

static esp_err_t cap_im_tg_send_html_part(const char *chat_id,
                                          const char *html,
                                          const char *reply_markup_json,
                                          bool *out_parse_error,
                                          char *out_message_id,
                                          size_t out_message_id_size)
{
    cJSON *body = cJSON_CreateObject();
    char *response = NULL;
    esp_err_t err;

    if (out_parse_error) *out_parse_error = false;
    if (out_message_id && out_message_id_size) out_message_id[0] = '\0';
    if (!body) return ESP_ERR_NO_MEM;

    cJSON_AddStringToObject(body, "chat_id", chat_id);
    cJSON_AddStringToObject(body, "text", html);
    cJSON_AddStringToObject(body, "parse_mode", "HTML");
    cJSON_AddBoolToObject(body, "disable_web_page_preview", true);
    cap_im_tg_add_markup(body, reply_markup_json);
    err = cap_im_tg_send_json("sendMessage", body, &response);
    if (err == ESP_ERR_INVALID_RESPONSE && out_parse_error) {
        *out_parse_error = true;
    }
    if (err == ESP_OK && response && out_message_id && out_message_id_size) {
        cJSON *root = cJSON_Parse(response);
        cJSON *result = cJSON_GetObjectItem(root, "result");
        cJSON *id = cJSON_IsObject(result) ? cJSON_GetObjectItem(result, "message_id") : NULL;

        if (cJSON_IsNumber(id)) {
            snprintf(out_message_id, out_message_id_size, "%lld", (long long)id->valuedouble);
        }
        cJSON_Delete(root);
    }
    free(response);
    return err;
}

static esp_err_t cap_im_tg_send_plain_part(const char *chat_id,
                                           const char *text,
                                           char *out_message_id,
                                           size_t out_message_id_size)
{
    cJSON *body = cJSON_CreateObject();
    char *response = NULL;
    esp_err_t err;

    if (out_message_id && out_message_id_size) out_message_id[0] = '\0';
    if (!body) return ESP_ERR_NO_MEM;
    cJSON_AddStringToObject(body, "chat_id", chat_id);
    cJSON_AddStringToObject(body, "text", text);
    cJSON_AddBoolToObject(body, "disable_web_page_preview", true);
    err = cap_im_tg_send_json("sendMessage", body, &response);
    if (err == ESP_OK && response && out_message_id && out_message_id_size) {
        cJSON *root = cJSON_Parse(response);
        cJSON *result = cJSON_GetObjectItem(root, "result");
        cJSON *id = cJSON_IsObject(result) ? cJSON_GetObjectItem(result, "message_id") : NULL;

        if (cJSON_IsNumber(id)) {
            snprintf(out_message_id, out_message_id_size, "%lld", (long long)id->valuedouble);
        }
        cJSON_Delete(root);
    }
    free(response);
    return err;
}

static void cap_im_tg_remember_quick_actions(const char *chat_id, const char *message_id)
{
    taskENTER_CRITICAL(&s_quick_lock);
    strlcpy(s_quick_chat_id, chat_id ? chat_id : "", sizeof(s_quick_chat_id));
    strlcpy(s_quick_message_id, message_id ? message_id : "", sizeof(s_quick_message_id));
    taskEXIT_CRITICAL(&s_quick_lock);
}

void cap_im_tg_clear_quick_actions(void)
{
    char chat_id[sizeof(s_quick_chat_id)];
    char message_id[sizeof(s_quick_message_id)];

    taskENTER_CRITICAL(&s_quick_lock);
    strlcpy(chat_id, s_quick_chat_id, sizeof(chat_id));
    strlcpy(message_id, s_quick_message_id, sizeof(message_id));
    s_quick_chat_id[0] = '\0';
    s_quick_message_id[0] = '\0';
    taskEXIT_CRITICAL(&s_quick_lock);

    if (chat_id[0] && message_id[0]) {
        (void)cap_im_tg_api_clear_markup(chat_id, message_id);
    }
}

static char *cap_im_tg_answer_markup(const char *action_token)
{
    if (!action_token || !action_token[0]) return NULL;
    cJSON *keyboard = cap_im_tg_kb_new();
    char *json;
    char data[CAP_IM_TG_CALLBACK_DATA_MAX + 1];

    if (!keyboard) {
        return NULL;
    }
    snprintf(data, sizeof(data), "dlg:retry:%s", action_token);
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(cap_im_tg_lang_current(), CAP_IM_TG_STR_BTN_RETRY), data);
    snprintf(data, sizeof(data), "dlg:cont:%s", action_token);
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(cap_im_tg_lang_current(), CAP_IM_TG_STR_BTN_CONTINUE), data);
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(cap_im_tg_lang_current(), CAP_IM_TG_STR_BTN_SAVE_SKILL),
                           "dlg:skill");
    json = cap_im_tg_kb_finish(keyboard);
    return json;
}

static esp_err_t cap_im_tg_send_markdown_common(const char *chat_id,
                                                const char *markdown,
                                                bool with_actions,
                                                const char *action_token)
{
    char *html;
    cap_im_tg_html_stream_t stream = {0};
    const char *chunk = NULL;
    size_t chunk_len = 0;
    char *markup = NULL;
    char last_message_id[24] = {0};
    esp_err_t err = ESP_OK;
    bool sent_any = false;
    bool quick_enabled = cap_im_tg_ui_config().quick_actions;

    if (!chat_id || !markdown) return ESP_ERR_INVALID_ARG;
    if (!cap_im_tg_chat_is_admin(chat_id)) {
        ESP_LOGW(TAG, "Blocked Telegram send to a non-admin chat");
        return ESP_ERR_INVALID_ARG;
    }
    if (!cap_im_tg_bot_token()[0]) return ESP_ERR_INVALID_STATE;

    if (with_actions) {
        /* Old quick actions belong to the previous interactive answer. */
        cap_im_tg_clear_quick_actions();
    }

    html = cap_im_tg_markdown_to_html(markdown);
    if (!html || !html[0]) {
        free(html);
        return ESP_ERR_NO_MEM;
    }
    if (cap_im_tg_html_stream_init(&stream, html, CAP_IM_TG_HTML_VISIBLE_LIMIT) != 0) {
        free(html);
        return ESP_ERR_INVALID_ARG;
    }

    for (;;) {
        int next = cap_im_tg_html_stream_next(&stream, &chunk, &chunk_len);
        if (next == 0) break;
        if (next < 0) {
            err = (next == CAP_IM_TG_HTML_ERR_NOMEM) ? ESP_ERR_NO_MEM : ESP_ERR_INVALID_ARG;
            break;
        }
        bool parse_error = false;
        bool final = stream.done;
        markup = (with_actions && quick_enabled && final) ? cap_im_tg_answer_markup(action_token) : NULL;
        err = cap_im_tg_send_html_part(chat_id, chunk, markup, &parse_error,
                                       last_message_id, sizeof(last_message_id));
        if (parse_error) {
            free(markup);
            markup = NULL;
            /* Only this part is retried, as plain visible text. The raw
             * Markdown source is never sent and the rest of the answer is not
             * replayed. */
            char *plain = cap_im_tg_html_to_plain(chunk);
            if (!plain) {
                err = ESP_ERR_NO_MEM;
            } else {
                err = cap_im_tg_send_plain_part(chat_id, plain, last_message_id,
                                                sizeof(last_message_id));
                free(plain);
            }
        }
        if (err != ESP_OK) {
            free(markup);
            markup = NULL;
            if (sent_any) {
                /* Partial delivery: report the error, never resend the full
                 * answer and never treat a timeout as confirmation. */
                err = (err == ESP_ERR_TIMEOUT) ? ESP_ERR_TIMEOUT : ESP_FAIL;
            }
            break;
        }
        sent_any = true;
        if (markup && last_message_id[0]) {
            cap_im_tg_remember_quick_actions(chat_id, last_message_id);
        }
        free(markup);
        markup = NULL;
    }

    cap_im_tg_html_stream_free(&stream);
    free(html);
    if (err == ESP_OK && !sent_any) err = ESP_FAIL;
    return err;
}

esp_err_t cap_im_tg_send_html(const char *chat_id, const char *html)
{
    cap_im_tg_html_stream_t stream = {0};
    const char *chunk = NULL;
    size_t chunk_len = 0;
    esp_err_t err = ESP_OK;
    bool sent_any = false;

    if (!chat_id || !html) return ESP_ERR_INVALID_ARG;
    if (!cap_im_tg_chat_is_admin(chat_id)) {
        ESP_LOGW(TAG, "Blocked Telegram send to a non-admin chat");
        return ESP_ERR_INVALID_ARG;
    }
    if (!cap_im_tg_bot_token()[0]) return ESP_ERR_INVALID_STATE;
    if (cap_im_tg_html_stream_init(&stream, html, CAP_IM_TG_HTML_VISIBLE_LIMIT) != 0) {
        return ESP_ERR_INVALID_ARG;
    }

    for (;;) {
        int next = cap_im_tg_html_stream_next(&stream, &chunk, &chunk_len);
        if (next == 0) break;
        if (next < 0) {
            err = (next == CAP_IM_TG_HTML_ERR_NOMEM) ? ESP_ERR_NO_MEM : ESP_ERR_INVALID_ARG;
            break;
        }
        bool parse_error = false;
        err = cap_im_tg_send_html_part(chat_id, chunk, NULL, &parse_error, NULL, 0);
        if (parse_error) {
            char *plain = cap_im_tg_html_to_plain(chunk);
            if (!plain) {
                err = ESP_ERR_NO_MEM;
            } else {
                err = cap_im_tg_send_plain_part(chat_id, plain, NULL, 0);
                free(plain);
            }
        }
        if (err != ESP_OK) {
            if (sent_any) err = (err == ESP_ERR_TIMEOUT) ? ESP_ERR_TIMEOUT : ESP_FAIL;
            break;
        }
        sent_any = true;
    }
    cap_im_tg_html_stream_free(&stream);
    if (err == ESP_OK && !sent_any) err = ESP_FAIL;
    return err;
}

esp_err_t cap_im_tg_send_answer(const char *chat_id,
                                const char *markdown,
                                bool with_actions)
{
    return cap_im_tg_send_markdown_common(chat_id, markdown, with_actions, NULL);
}

esp_err_t cap_im_tg_send_answer_bound(const char *chat_id,
                                      const char *markdown,
                                      const char *action_token)
{
    return cap_im_tg_send_markdown_common(chat_id, markdown, true, action_token);
}

esp_err_t cap_im_tg_send_formatted(const char *chat_id, const char *markdown)
{
    return cap_im_tg_send_markdown_common(chat_id, markdown, false, NULL);
}

/* Public outbound entry point used by the event router binding. */
esp_err_t cap_im_tg_send_text(const char *chat_id, const char *text)
{
    if (!chat_id || !text) {
        return ESP_ERR_INVALID_ARG;
    }
    return cap_im_tg_send_formatted(chat_id, text);
}
