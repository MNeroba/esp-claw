/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include "i18n_test_keys.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "cJSON.h"

typedef int esp_err_t;
enum {
    ESP_OK = 0, ESP_FAIL = -1, ESP_ERR_NO_MEM = 0x101,
    ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_STATE, ESP_ERR_INVALID_SIZE,
    ESP_ERR_TIMEOUT, ESP_ERR_INVALID_RESPONSE,
};
const char *esp_err_to_name(esp_err_t err);
#define ESP_LOGW(tag, ...) ((void)(tag))
#define ESP_LOGD(tag, ...) ((void)(tag))

typedef unsigned portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define taskENTER_CRITICAL(lock) ((void)(lock))
#define taskEXIT_CRITICAL(lock) ((void)(lock))
#define pdMS_TO_TICKS(ms) (ms)
void vTaskDelay(uint32_t ticks);

typedef struct {
    int event_id;
    void *user_data;
    void *data;
    int data_len;
} esp_http_client_event_t;
enum { HTTP_EVENT_ON_DATA = 1, HTTP_METHOD_POST = 1 };
typedef struct {
    const char *url;
    esp_err_t (*event_handler)(esp_http_client_event_t *);
    void *user_data;
    int timeout_ms;
    int buffer_size;
    int buffer_size_tx;
    esp_err_t (*crt_bundle_attach)(void *);
    bool keep_alive_enable;
    int method;
} esp_http_client_config_t;
typedef struct mock_client *esp_http_client_handle_t;
esp_err_t esp_crt_bundle_attach(void *config);
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config);
esp_err_t esp_http_client_set_method(esp_http_client_handle_t client, int method);
esp_err_t esp_http_client_set_header(esp_http_client_handle_t client, const char *key, const char *value);
esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t client, const char *body, int length);
esp_err_t esp_http_client_perform(esp_http_client_handle_t client);
int esp_http_client_get_status_code(esp_http_client_handle_t client);
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client);
esp_err_t esp_http_client_open(esp_http_client_handle_t client, int length);
int esp_http_client_write(esp_http_client_handle_t client, const char *data, int length);
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t client);
esp_err_t esp_http_client_close(esp_http_client_handle_t client);

#define CAP_IM_TG_TEXT_CHUNK 4096
#define CAP_IM_TG_CALLBACK_DATA_MAX 64
typedef struct { bool quick_actions; bool live_progress; } cap_im_tg_ui_config_t;
const char *cap_im_tg_bot_token(void);
bool cap_im_tg_chat_is_admin(const char *chat_id);
cap_im_tg_ui_config_t cap_im_tg_ui_config(void);
int cap_im_tg_lang_current(void);
const char *cap_im_tg_tr(int lang, cap_im_tg_i18n_id_t id);
cJSON *cap_im_tg_kb_new(void);
esp_err_t cap_im_tg_kb_add(cJSON *keyboard, const char *text, const char *data);
char *cap_im_tg_kb_finish(cJSON *keyboard);
size_t claw_utils_utf8_prefix_len(const char *text, size_t max_bytes);

esp_err_t cap_im_tg_api_call(const char *method, const char *body_json, char **out_response);
esp_err_t cap_im_tg_api_send_markup(const char *chat_id, const char *text, const char *markup);
esp_err_t cap_im_tg_send_formatted(const char *chat_id, const char *text);
esp_err_t cap_im_tg_send_answer(const char *chat_id, const char *text, bool with_actions);
esp_err_t cap_im_tg_send_answer_bound(const char *chat_id, const char *text, const char *token);

static inline size_t transport_host_strlcpy(char *dst, const char *src, size_t size)
{
    size_t length = strlen(src);
    if (size) {
        size_t copied = length < size - 1 ? length : size - 1;
        memcpy(dst, src, copied);
        dst[copied] = '\0';
    }
    return length;
}
#define strlcpy transport_host_strlcpy
