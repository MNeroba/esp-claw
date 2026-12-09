/* SPDX-License-Identifier: Apache-2.0
 * No network calls: test the actual transport and renderer against scripted
 * Bot API replies, checking attempts, payloads, cleanup and chunk boundaries.
 */
#include "http_transport_host.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct { int status; esp_err_t error; const char *body; } reply_t;
struct mock_client { esp_http_client_config_t config; const char *body; int status; };
static reply_t s_replies[8];
static char *s_bodies[8];
static size_t s_reply_count, s_calls, s_active;
static uint32_t s_delays, s_delay_ms;
static const char *OK = "{\"ok\":true,\"result\":{\"message_id\":42}}";
static const char *LIMIT = "{\"ok\":false,\"error_code\":429,\"parameters\":{\"retry_after\":1}}";
static const char *ENTITY = "{\"ok\":false,\"error_code\":400,\"description\":\"Bad Request: can't parse entities\"}";

const char *esp_err_to_name(esp_err_t err) { (void)err; return "mock error"; }
esp_err_t esp_crt_bundle_attach(void *config) { (void)config; return ESP_OK; }
void vTaskDelay(uint32_t ticks)
{
    assert(s_active == 0); /* TLS/client resources must be gone before backoff. */
    assert(ticks > 0 && ticks <= 2000);
    s_delays++;
    s_delay_ms += ticks;
}
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    struct mock_client *client = calloc(1, sizeof(*client));
    assert(client);
    client->config = *config;
    s_active++;
    return client;
}
esp_err_t esp_http_client_set_method(esp_http_client_handle_t client, int method)
{ client->config.method = method; return ESP_OK; }
esp_err_t esp_http_client_set_header(esp_http_client_handle_t client, const char *key, const char *value)
{ (void)client; (void)key; (void)value; return ESP_OK; }
esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t client, const char *body, int length)
{ assert(length == (int)strlen(body)); client->body = body; return ESP_OK; }
esp_err_t esp_http_client_perform(esp_http_client_handle_t client)
{
    assert(s_calls < s_reply_count);
    reply_t reply = s_replies[s_calls];
    s_bodies[s_calls++] = strdup(client->body ? client->body : "");
    client->status = reply.status;
    if (reply.body) {
        esp_http_client_event_t event = { .event_id = HTTP_EVENT_ON_DATA,
            .user_data = client->config.user_data, .data = (void *)reply.body,
            .data_len = (int)strlen(reply.body) };
        assert(client->config.event_handler(&event) == ESP_OK);
    }
    return reply.error;
}
int esp_http_client_get_status_code(esp_http_client_handle_t client) { return client->status; }
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client)
{ assert(s_active); s_active--; free(client); return ESP_OK; }
esp_err_t esp_http_client_open(esp_http_client_handle_t client, int length)
{ (void)client; (void)length; assert(!"Unexpected multipart call"); return ESP_FAIL; }
int esp_http_client_write(esp_http_client_handle_t client, const char *data, int length)
{ (void)client; (void)data; (void)length; return -1; }
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t client) { (void)client; return -1; }
esp_err_t esp_http_client_close(esp_http_client_handle_t client) { (void)client; return ESP_OK; }
const char *cap_im_tg_bot_token(void) { return "test-token"; }
bool cap_im_tg_chat_is_admin(const char *chat_id) { return strcmp(chat_id, "123") == 0; }
cap_im_tg_ui_config_t cap_im_tg_ui_config(void) { return (cap_im_tg_ui_config_t){0}; }
int cap_im_tg_lang_current(void) { return 0; }
const char *cap_im_tg_tr(int lang, cap_im_tg_i18n_id_t id) { (void)lang; return host_i18n_key(id); }
cJSON *cap_im_tg_kb_new(void) { return cJSON_CreateArray(); }
esp_err_t cap_im_tg_kb_add(cJSON *keyboard, const char *text, const char *data)
{ (void)keyboard; (void)text; (void)data; return ESP_OK; }
char *cap_im_tg_kb_finish(cJSON *keyboard)
{ char *result = cJSON_PrintUnformatted(keyboard); cJSON_Delete(keyboard); return result; }
size_t claw_utils_utf8_prefix_len(const char *text, size_t max_bytes)
{
    size_t length = strlen(text);
    if (length <= max_bytes) return length;
    length = max_bytes;
    while (length && ((unsigned char)text[length] & 0xc0) == 0x80) length--;
    return length;
}

static void reset(void)
{
    assert(s_active == 0);
    for (size_t i = 0; i < s_calls; i++) free(s_bodies[i]);
    memset(s_bodies, 0, sizeof(s_bodies));
    s_reply_count = s_calls = s_delays = s_delay_ms = 0;
}
static void reply(int status, esp_err_t error, const char *body)
{ assert(s_reply_count < 8); s_replies[s_reply_count++] = (reply_t){status, error, body}; }
static esp_err_t call(void)
{
    char *response = (char *)1;
    esp_err_t err = cap_im_tg_api_call("sendMessage", "{\"chat_id\":\"123\",\"text\":\"hello\"}", &response);
    assert(s_active == 0);
    if (err == ESP_OK) { assert(response && strcmp(response, OK) == 0); free(response); }
    else assert(response == NULL);
    return err;
}
static void assert_part(size_t index, char ch, bool html)
{
    cJSON *body = cJSON_Parse(s_bodies[index]);
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(body, "text"));
    assert(text && text[0] == ch);
    assert((cJSON_GetObjectItem(body, "parse_mode") != NULL) == html);
    cJSON_Delete(body);
}
int main(void)
{
    reset(); reply(200, ESP_OK, OK);
    assert(call() == ESP_OK && s_calls == 1 && s_delays == 0);

    const char *bad_success[] = {"{}", "not JSON", "{\"ok\":false}", "{\"ok\":1}",
        "{\"ok\":true}garbage", "{\"ok\":false,\"error_code\":429,\"parameters\":{\"retry_after\":1}}"};
    for (size_t i = 0; i < sizeof(bad_success) / sizeof(*bad_success); i++) {
        reset(); reply(200, ESP_OK, bad_success[i]);
        assert(call() == ESP_FAIL && s_calls == 1 && s_delays == 0);
    }
    reset(); reply(429, ESP_OK, LIMIT); reply(200, ESP_OK, OK);
    assert(call() == ESP_OK && s_calls == 2 && s_delays == 1 && s_delay_ms == 1000);
    assert(strcmp(s_bodies[0], s_bodies[1]) == 0);
    reset(); reply(429, ESP_OK, "{\"ok\":false,\"error_code\":429,\"parameters\":{\"retry_after\":2}}"); reply(200, ESP_OK, OK);
    assert(call() == ESP_OK && s_delay_ms == 2000);
    reset(); reply(429, ESP_OK, LIMIT); reply(429, ESP_OK, LIMIT);
    assert(call() == ESP_FAIL && s_calls == 2 && s_delays == 1);
    reset(); reply(429, ESP_OK, LIMIT); reply(0, ESP_ERR_TIMEOUT, NULL);
    assert(call() == ESP_ERR_TIMEOUT && s_calls == 2 && s_delays == 1);

    const char *bad_delay[] = {"0", "-1", "1.5", "3", "\"1\"", "null", "1e99"};
    for (size_t i = 0; i < sizeof(bad_delay) / sizeof(*bad_delay); i++) {
        char body[160];
        snprintf(body, sizeof(body), "{\"ok\":false,\"error_code\":429,\"parameters\":{\"retry_after\":%s}}", bad_delay[i]);
        reset(); reply(429, ESP_OK, body);
        assert(call() == ESP_FAIL && s_calls == 1 && s_delays == 0);
    }
    const char *bad_rejection[] = {"not JSON", "{\"ok\":false,\"error_code\":429}",
        "{\"ok\":false,\"parameters\":{\"retry_after\":1}}",
        "{\"ok\":true,\"error_code\":429,\"parameters\":{\"retry_after\":1}}"};
    for (size_t i = 0; i < sizeof(bad_rejection) / sizeof(*bad_rejection); i++) {
        reset(); reply(429, ESP_OK, bad_rejection[i]);
        assert(call() == ESP_FAIL && s_calls == 1 && s_delays == 0);
    }
    reset(); reply(500, ESP_OK, LIMIT);
    assert(call() == ESP_FAIL && s_calls == 1 && s_delays == 0);
    reset(); reply(0, ESP_ERR_TIMEOUT, NULL);
    assert(call() == ESP_ERR_TIMEOUT && s_calls == 1 && s_delays == 0);
    reset(); reply(400, ESP_ERR_INVALID_RESPONSE, ENTITY);
    assert(call() == ESP_FAIL && s_calls == 1 && s_delays == 0);
    reset(); reply(400, ESP_OK, ENTITY);
    assert(call() == ESP_ERR_INVALID_RESPONSE && s_calls == 1 && s_delays == 0);
    reset(); reply(400, ESP_OK, "can't parse entities");
    assert(call() == ESP_FAIL && s_calls == 1);

    char *overflow = malloc(512 * 1024 + 2);
    assert(overflow); memset(overflow, 'x', 512 * 1024 + 1); overflow[512 * 1024 + 1] = 0;
    reset(); reply(429, ESP_OK, overflow);
    assert(call() == ESP_ERR_INVALID_SIZE && s_calls == 1 && s_delays == 0); free(overflow);

    char *long_text = malloc(9001);
    assert(long_text); memset(long_text, 'A', 4000); memset(long_text + 4000, 'B', 4000);
    memset(long_text + 8000, 'C', 1000); long_text[9000] = 0;
    reset(); reply(500, ESP_OK, "{\"ok\":false}");
    assert(cap_im_tg_api_send_markup("123", long_text, NULL) == ESP_FAIL && s_calls == 1);
    reset(); reply(200, ESP_OK, OK); reply(0, ESP_ERR_TIMEOUT, NULL);
    assert(cap_im_tg_api_send_markup("123", long_text, NULL) == ESP_ERR_TIMEOUT && s_calls == 2);
    reset(); reply(200, ESP_OK, OK); reply(0, ESP_ERR_TIMEOUT, NULL);
    assert(cap_im_tg_send_formatted("123", long_text) == ESP_ERR_TIMEOUT && s_calls == 2);
    assert_part(0, 'A', true); assert_part(1, 'B', true);
    reset(); reply(200, ESP_OK, OK); reply(200, ESP_OK, "not JSON");
    assert(cap_im_tg_send_formatted("123", long_text) == ESP_FAIL && s_calls == 2);
    reset(); reply(200, ESP_OK, OK); reply(400, ESP_OK, ENTITY); reply(200, ESP_OK, OK); reply(200, ESP_OK, OK);
    assert(cap_im_tg_send_formatted("123", long_text) == ESP_OK && s_calls == 4);
    assert_part(0, 'A', true); assert_part(1, 'B', true); assert_part(2, 'B', false); assert_part(3, 'C', true);
    reset(); reply(200, ESP_OK, OK); reply(429, ESP_OK, LIMIT); reply(200, ESP_OK, OK); reply(200, ESP_OK, OK);
    assert(cap_im_tg_send_formatted("123", long_text) == ESP_OK && s_calls == 4 && s_delays == 1);
    assert(strcmp(s_bodies[1], s_bodies[2]) == 0);
    assert_part(0, 'A', true); assert_part(3, 'C', true);
    free(long_text);
    reset();
    puts("PASS: Telegram response validation, bounded explicit-429 retry, cleanup, fail-fast chunks, no ambiguous/full-answer replay, failed-chunk-only HTML fallback");
    return 0;
}
