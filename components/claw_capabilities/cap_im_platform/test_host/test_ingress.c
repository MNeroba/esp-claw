/* Host fixtures for the production helpers extracted by run_ingress_tests.py. */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "i18n_test_keys.h"

typedef int esp_err_t;
typedef int claw_session_policy_t;
#define ESP_OK 0
#define ESP_FAIL 1
#define ESP_ERR_NO_MEM 2
#define ESP_ERR_INVALID_ARG 3
#define ESP_ERR_INVALID_STATE 4
#define ESP_ERR_INVALID_SIZE 5
#define ESP_ERR_TIMEOUT 6
#define ESP_ERR_NOT_FOUND 7
#define CLAW_SESSION_MGR_ID_SIZE 256
#define CLAW_SESSION_POLICY_CHAT 0
#define CLAW_CAP_CALLER_SYSTEM 1
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define pdTRUE 1
#define ESP_LOGW(...) ((void)0)
typedef int cap_im_tg_lang_t;
typedef void *claw_core_handle_t;
typedef struct {
    int caller;
    const char *channel, *chat_id, *session_id;
    claw_core_handle_t core;
} claw_cap_call_context_t;
#include "ingress_types.h"

static void *allocations[2048];
static size_t live_allocations;
static int fail_after = -1;

static void *tracked_malloc(size_t size)
{
    if (fail_after == 0) { fail_after = -1; return NULL; }
    if (fail_after > 0) fail_after--;
    void *result = malloc(size);
    assert(result);
    for (size_t i = 0; i < 2048; i++) {
        if (!allocations[i]) { allocations[i] = result; live_allocations++; return result; }
    }
    abort();
}

static void tracked_free(void *ptr)
{
    if (!ptr) return;
    for (size_t i = 0; i < 2048; i++) {
        if (allocations[i] == ptr) {
            allocations[i] = NULL; live_allocations--; free(ptr); return;
        }
    }
    fputs("Unowned or duplicate free\n", stderr);
    abort();
}

static void *tracked_calloc(size_t count, size_t size)
{
    void *result = tracked_malloc(count * size);
    if (result) memset(result, 0, count * size);
    return result;
}

static char *tracked_strdup(const char *text)
{
    size_t size = strlen(text) + 1;
    char *result = tracked_malloc(size);
    if (result) memcpy(result, text, size);
    return result;
}

static size_t host_strlcpy(char *dst, const char *src, size_t size)
{
    size_t len = strlen(src);
    if (size) {
        size_t copied = len < size - 1 ? len : size - 1;
        memcpy(dst, src, copied); dst[copied] = '\0';
    }
    return len;
}
#define strlcpy host_strlcpy

static const char *current_session = "chat:telegram:123:old";
static const char old_public[] = "11111111111111111111111111111111";
static const char new_public[] = "22222222222222222222222222222222";
static const char recreated_public[] = "33333333333333333333333333333333";
static esp_err_t capture_error, publish_error;
static int capture_calls, publish_calls, inspect_calls;
static bool old_deleted, old_recreated, queue_full, catalog_missing, psram_unavailable;
static int catalog_refresh_calls;
static esp_err_t catalog_error, catalog_refresh_error;
static cap_im_tg_attachment_job_t *queued_job;
static char published_session[256], inspected_session[256], last_notice[80];
static char published_text[8192], published_path[256];
static char published_public[CLAW_SESSION_PUBLIC_ID_SIZE];
static struct { bool enable_inbound_attachments; void *attachment_queue; } s_tg = {true, (void *)1};

static esp_err_t cap_im_tg_current_session(char *out, size_t size)
{
    capture_calls++;
    strlcpy(out, current_session, size);
    return capture_error;
}

static const char *cap_im_tg_admin_id(void) { return "123"; }

static void *heap_caps_malloc(size_t size, int caps)
{
    assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    return psram_unavailable ? NULL : tracked_malloc(size);
}

static void catalog_fill(claw_session_info_t *info, const char *session, const char *public_id)
{
    memset(info, 0, sizeof(*info));
    strlcpy(info->id, public_id, sizeof(info->id));
    strlcpy(info->session_id, session, sizeof(info->session_id));
    strlcpy(info->chat_id, "123", sizeof(info->chat_id));
    strlcpy(info->channel, "telegram", sizeof(info->channel));
}

static esp_err_t claw_session_mgr_catalog_get_by_session_id(const char *session, claw_session_info_t *info)
{
    if (catalog_error) return catalog_error;
    if (catalog_missing) return ESP_ERR_NOT_FOUND;
    if (strcmp(session, "chat:telegram:123:old") == 0) {
        if (old_deleted && !old_recreated) return ESP_ERR_NOT_FOUND;
        catalog_fill(info, session, old_recreated ? recreated_public : old_public);
    } else if (strcmp(session, "chat:telegram:123:new") == 0) {
        catalog_fill(info, session, new_public);
    } else return ESP_ERR_NOT_FOUND;
    return ESP_OK;
}

static esp_err_t claw_session_mgr_catalog_list(const char *channel, size_t offset, size_t limit, cJSON **page)
{
    assert(strcmp(channel, "telegram") == 0 && offset == 0 && limit == 1);
    catalog_refresh_calls++;
    *page = NULL;
    if (catalog_refresh_error) return catalog_refresh_error;
    *page = cJSON_CreateObject();
    if (!*page) return ESP_ERR_NO_MEM;
    catalog_missing = false;
    return ESP_OK;
}

static esp_err_t claw_session_mgr_catalog_get(const char *public_id, claw_session_info_t *info)
{
    if (catalog_error) return catalog_error;
    if (strcmp(public_id, new_public) == 0) {
        catalog_fill(info, "chat:telegram:123:new", new_public);
    } else if (strcmp(public_id, old_public) == 0 && !old_deleted && !old_recreated) {
        catalog_fill(info, "chat:telegram:123:old", old_public);
    } else if (strcmp(public_id, recreated_public) == 0 && old_recreated) {
        catalog_fill(info, "chat:telegram:123:old", recreated_public);
    } else return ESP_ERR_NOT_FOUND;
    return ESP_OK;
}

static int64_t cap_im_tg_now_ms(void) { return 123456; }
static int64_t claw_utils_time_now_ms(void) { return 1700000000000LL; }
static cap_im_tg_lang_t cap_im_tg_lang_current(void) { return 0; }
static const char *cap_im_tg_tr(cap_im_tg_lang_t lang, cap_im_tg_i18n_id_t id)
{ (void)lang; return host_i18n_key(id); }

static esp_err_t cap_im_tg_api_send_text(const char *chat, const char *text)
{
    assert(strcmp(chat, "123") == 0);
    strlcpy(last_notice, text, sizeof(last_notice));
    return ESP_OK;
}

static int xQueueSend(void *queue, cap_im_tg_attachment_job_t **job, int timeout)
{
    assert(queue && timeout == 0);
    if (queue_full) return 0;
    assert(!queued_job);
    queued_job = *job;
    return pdTRUE;
}

static esp_err_t claw_event_router_publish(const claw_event_t *event)
{
    publish_calls++;
    assert(event->session_policy == CLAW_SESSION_POLICY_CHAT);
    assert(strcmp(event->source_cap, "tg_gateway") == 0);
    assert(strcmp(event->source_channel, "telegram") == 0);
    assert(strcmp(event->chat_id, "123") == 0);
    if (strcmp(event->event_type, "message") == 0) {
        assert(event->timestamp_ms == claw_utils_time_now_ms());
        assert(strcmp(event->message_id, event->correlation_id) == 0);
    }
    cJSON *payload = cJSON_Parse(event->payload_json);
    if (!payload) return ESP_ERR_NO_MEM;
    const char *session = cJSON_GetStringValue(cJSON_GetObjectItem(payload, "session_id"));
    const char *public_id = cJSON_GetStringValue(cJSON_GetObjectItem(payload, "session"));
    assert(session && session[0]);
    assert(public_id && strlen(public_id) == CLAW_SESSION_PUBLIC_ID_SIZE - 1);
    strlcpy(published_session, session, sizeof(published_session));
    strlcpy(published_public, public_id, sizeof(published_public));
    strlcpy(published_text, event->text, sizeof(published_text));
    const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(payload, "saved_path"));
    strlcpy(published_path, path ? path : "", sizeof(published_path));
    cJSON_Delete(payload);
    return publish_error;
}

static esp_err_t claw_cap_call(const char *cap, const char *input,
    const claw_cap_call_context_t *ctx, char *out, size_t size)
{
    assert(strcmp(cap, "inspect_image") == 0 && strcmp(input, "{}") == 0);
    assert(ctx->core == (void *)1 && ctx->caller == CLAW_CAP_CALLER_SYSTEM);
    assert(strcmp(ctx->channel, "telegram") == 0 && strcmp(ctx->chat_id, "123") == 0);
    inspect_calls++;
    strlcpy(inspected_session, ctx->session_id, sizeof(inspected_session));
    strlcpy(out, "analysis", size);
    return ESP_OK;
}

#define malloc tracked_malloc
#define calloc tracked_calloc
#define strdup tracked_strdup
#define free tracked_free
#include "ingress_helpers.inc"
#undef malloc
#undef calloc
#undef strdup
#undef free

static cJSON *reply_message(const char *field, const char *quoted, int reply_chat)
{
    cJSON *message = cJSON_CreateObject();
    cJSON *chat = cJSON_AddObjectToObject(message, "chat");
    cJSON_AddNumberToObject(chat, "id", 123);
    cJSON *reply = cJSON_AddObjectToObject(message, "reply_to_message");
    chat = cJSON_AddObjectToObject(reply, "chat");
    cJSON_AddNumberToObject(chat, "id", reply_chat);
    cJSON_AddNumberToObject(reply, "message_id", 47);
    cJSON_AddStringToObject(reply, field, quoted);
    cJSON_AddObjectToObject(reply, "forward_origin");
    return message;
}

static void check_reply(void)
{
    char *out = NULL;
    cJSON *message = reply_message("text", "original %s text", 123);
    assert(cap_im_tg_build_reply_context(message, "new request", &out) == ESP_OK && out);
    assert(strstr(out, "quoted message 47") && strstr(out, "original %s text"));
    assert(strstr(out, "current session") && strstr(out, "original session is unknown"));
    assert(strncmp(out, "new request\n\n[Telegram Reply:", strlen("new request\n\n[Telegram Reply:")) == 0);
    tracked_free(out); out = NULL;
    size_t baseline = live_allocations;
    fail_after = 0;
    assert(cap_im_tg_build_reply_context(message, "new request", &out) == ESP_ERR_NO_MEM && !out);
    assert(live_allocations == baseline);
    cJSON *id = cJSON_GetObjectItem(cJSON_GetObjectItem(message, "reply_to_message"), "message_id");
    const double invalid_ids[] = {-1, 0, 0.5, INFINITY, NAN};
    for (size_t i = 0; i < sizeof(invalid_ids) / sizeof(invalid_ids[0]); i++) {
        id->valuedouble = invalid_ids[i];
        assert(cap_im_tg_build_reply_context(message, "new request", &out) == ESP_ERR_INVALID_ARG && !out);
    }
    cJSON_Delete(message);

    char quote[1100], full_request[6000];
    memset(quote, 'a', 1023);
    strcpy(quote + 1023, "Я trailing");
    memset(full_request, 'q', sizeof(full_request) - 1);
    full_request[sizeof(full_request) - 1] = '\0';
    message = reply_message("caption", quote, 123);
    assert(cap_im_tg_build_reply_context(message, full_request, &out) == ESP_OK && out);
    char *start = strstr(out, "<telegram_quote>\n") + strlen("<telegram_quote>\n");
    char *end = strstr(start, "\n[Quote truncated]");
    assert(end && (size_t)(end - start) == 1023 && !strstr(start, "Я"));
    assert(memcmp(out, full_request, strlen(full_request)) == 0);
    assert(strncmp(out + strlen(full_request), "\n\n[Telegram Reply:", strlen("\n\n[Telegram Reply:")) == 0);
    tracked_free(out); cJSON_Delete(message);

    message = reply_message("text", "foreign text", 999);
    assert(cap_im_tg_build_reply_context(message, "current", &out) == ESP_OK && !out);
    cJSON_Delete(message);
    message = cJSON_CreateObject();
    assert(cap_im_tg_build_reply_context(message, "current", &out) == ESP_OK && !out);
    cJSON_Delete(message);
    assert(live_allocations == 0);
}

static void check_reply_persistence(void)
{
    const char *units[] = {"a", "Я", "界", "😀"};
    const size_t max_chars = CLAW_MEMORY_DEFAULT_MAX_MESSAGE_CHARS;
    assert(max_chars == 4096);
    size_t size = claw_memory_text_buffer_size(max_chars);
    char *request = malloc(size + 4);
    char *saved = malloc(size);
    char *baseline = malloc(size);
    assert(request && saved && baseline);
    cJSON *message = reply_message("text", "quoted context", 123);
    for (size_t u = 0; u < sizeof(units) / sizeof(units[0]); u++) {
        size_t width = strlen(units[u]);
        for (size_t i = 0; i < max_chars + 1; i++) memcpy(request + i * width, units[u], width);
        request[max_chars * width] = '\0';
        char *out = NULL;
        assert(cap_im_tg_build_reply_context(message, request, &out) == ESP_OK && out);
        claw_memory_normalize_session_text(out, saved, size, max_chars);
        assert(strcmp(saved, request) == 0);
        assert(strlen(saved) == max_chars * width);
        tracked_free(out);

        /* An oversized request retains exactly the existing history limit;
         * Reply context neither consumes the user's budget nor extends it. */
        memcpy(request + max_chars * width, units[u], width);
        request[(max_chars + 1) * width] = '\0';
        claw_memory_normalize_session_text(request, baseline, size, max_chars);
        assert(cap_im_tg_build_reply_context(message, request, &out) == ESP_OK && out);
        claw_memory_normalize_session_text(out, saved, size, max_chars);
        assert(strcmp(saved, baseline) == 0);
        assert(strlen(saved) == max_chars * width);
        tracked_free(out);
    }
    cJSON_Delete(message);
    free(request); free(saved); free(baseline);
    assert(live_allocations == 0);
}

static bool queue_photo(void)
{
    return cap_im_tg_queue_attachment("123", "123", "99", "photo", "telegram-id",
        "photo.jpg", "image/jpeg", "caption", "image", NULL, NULL, true);
}

static void check_session_capture(void)
{
    assert(queue_photo() && queued_job);
    assert(capture_calls == 1 && strcmp(queued_job->session_id, current_session) == 0);
    assert(strcmp(queued_job->public_session_id, old_public) == 0 && catalog_refresh_calls == 0);
    current_session = "chat:telegram:123:new";
    assert(cap_im_tg_publish_text_session("123", "123", "99", "analysis",
        queued_job->session_id, queued_job->public_session_id) == ESP_OK);
    assert(strcmp(published_session, "chat:telegram:123:old") == 0 && capture_calls == 1);
    assert(strcmp(published_public, old_public) == 0);
    char output[32];
    assert(cap_im_tg_inspect_image_session((void *)1, "123", queued_job->session_id,
        queued_job->public_session_id, "{}", output, sizeof(output)) == ESP_OK);
    assert(strcmp(inspected_session, "chat:telegram:123:old") == 0 && capture_calls == 1);
    assert(cap_im_tg_publish_attachment_event("123", "123", "99", queued_job->session_id,
        queued_job->public_session_id, "image",
        "{\"saved_path\":\"/data/photo.jpg\",\"session_id\":\"wrong\",\"session\":\"wrong\"}") == ESP_OK);
    assert(strcmp(published_session, queued_job->session_id) == 0);
    assert(strcmp(published_public, old_public) == 0);
    assert(strcmp(published_path, "/data/photo.jpg") == 0);
    old_deleted = true;
    assert(cap_im_tg_inspect_image_session((void *)1, "123", queued_job->session_id,
        queued_job->public_session_id, "{}", output, sizeof(output)) == ESP_ERR_INVALID_STATE);
    assert(inspect_calls == 1);
    /* Recreating the alias reproduces its internal ID, but never its captured
     * public ID. The old queued job must still be rejected. */
    old_recreated = true;
    claw_session_info_t replacement;
    assert(claw_session_mgr_catalog_get_by_session_id(queued_job->session_id, &replacement) == ESP_OK);
    assert(strcmp(replacement.session_id, queued_job->session_id) == 0);
    assert(strcmp(replacement.id, queued_job->public_session_id) != 0);
    assert(cap_im_tg_inspect_image_session((void *)1, "123", queued_job->session_id,
        queued_job->public_session_id, "{}", output, sizeof(output)) == ESP_ERR_INVALID_STATE);
    assert(inspect_calls == 1);
    assert(cap_im_tg_inspect_image_session((void *)1, "123", replacement.session_id,
        replacement.id, "{}", output, sizeof(output)) == ESP_OK);
    assert(inspect_calls == 2);
    old_recreated = false;
    old_deleted = false;
    assert(cap_im_tg_inspect_image_session((void *)1, "123", "chat:telegram:999:old",
        old_public, "{}", output, sizeof(output)) == ESP_ERR_INVALID_STATE);
    assert(cap_im_tg_inspect_image_session((void *)1, "999", "chat:telegram:123:old",
        old_public, "{}", output, sizeof(output)) == ESP_ERR_INVALID_STATE);
    assert(cap_im_tg_inspect_image_session((void *)1, "123", "chat:telegram:123:old",
        new_public, "{}", output, sizeof(output)) == ESP_ERR_INVALID_STATE);
    cap_im_tg_free_attachment_job(queued_job); queued_job = NULL;
    assert(live_allocations == 0);

    assert(cap_im_tg_publish_text("123", "123", "100", "new text") == ESP_OK);
    assert(strcmp(published_session, current_session) == 0 && capture_calls == 2);
    assert(strcmp(published_public, new_public) == 0 && catalog_refresh_calls == 0);
    int published = publish_calls;
    capture_error = ESP_ERR_INVALID_STATE;
    assert(cap_im_tg_publish_text("123", "123", "101", "must not fall back") == ESP_ERR_INVALID_STATE);
    assert(publish_calls == published);
    assert(!queue_photo() && !queued_job && strcmp(last_notice, host_i18n_key(CAP_IM_TG_STR_ERR_NO_SESSION)) == 0);
    capture_error = ESP_OK;
    queue_full = true;
    assert(!queue_photo() && !queued_job && strcmp(last_notice, host_i18n_key(CAP_IM_TG_STR_ATTACHMENT_QUEUE_FULL)) == 0);
    queue_full = false;
    s_tg.enable_inbound_attachments = false;
    assert(!queue_photo() && strcmp(last_notice, host_i18n_key(CAP_IM_TG_STR_ATTACHMENTS_UNAVAILABLE)) == 0);
    s_tg.enable_inbound_attachments = true;
    assert(live_allocations == 0);
}

static void check_first_session(void)
{
    catalog_missing = true;
    assert(cap_im_tg_publish_text("123", "123", "101", "first alias") == ESP_OK);
    assert(catalog_refresh_calls == 1 && !catalog_missing);
    assert(strcmp(published_public, new_public) == 0);
    assert(cap_im_tg_publish_text("123", "123", "102", "already catalogued") == ESP_OK);
    assert(catalog_refresh_calls == 1);

    psram_unavailable = true;
    assert(cap_im_tg_publish_text("123", "123", "103", "heap fallback") == ESP_OK);
    psram_unavailable = false;
    int published = publish_calls;
    catalog_missing = true;
    catalog_refresh_error = ESP_FAIL;
    assert(cap_im_tg_publish_text("123", "123", "104", "refresh failed") == ESP_FAIL);
    assert(publish_calls == published && catalog_refresh_calls == 2);
    catalog_refresh_error = ESP_OK;
    catalog_missing = false;
    catalog_error = ESP_ERR_NO_MEM;
    assert(cap_im_tg_publish_text("123", "123", "105", "catalog failed") == ESP_ERR_NO_MEM);
    assert(publish_calls == published && catalog_refresh_calls == 2);
    catalog_error = ESP_OK;
    assert(live_allocations == 0);
}

static void check_failures(void)
{
    for (int failure = 0; failure < 32; failure++) {
        fail_after = failure;
        (void)queue_photo();
        fail_after = -1;
        cap_im_tg_free_attachment_job(queued_job); queued_job = NULL;
        assert(live_allocations == 0);
        fail_after = failure;
        esp_err_t err = cap_im_tg_publish_text_session("123", "123", "99", "text", current_session, new_public);
        assert(err == ESP_OK || err == ESP_ERR_NO_MEM);
        fail_after = -1;
        assert(live_allocations == 0);
    }
    publish_error = ESP_ERR_TIMEOUT;
    assert(cap_im_tg_publish_text_session("123", "123", "99", "text", current_session, new_public) == ESP_ERR_TIMEOUT);
    assert(cap_im_tg_publish_text_session("123", "123", "99", "text", NULL, new_public) == ESP_ERR_INVALID_ARG);
    assert(cap_im_tg_publish_text_session("123", "123", "99", "text", "", new_public) == ESP_ERR_INVALID_ARG);
    assert(cap_im_tg_publish_text_session("123", "123", "99", "text", current_session, NULL) == ESP_ERR_INVALID_ARG);
    assert(cap_im_tg_publish_text_session("123", "123", "99", "text", current_session, "") == ESP_ERR_INVALID_ARG);
    assert(cap_im_tg_publish_text_session("123", "123", "99", "text", current_session,
        "gggggggggggggggggggggggggggggggg") == ESP_ERR_INVALID_ARG);
    assert(live_allocations == 0);
}

int main(void)
{
    cJSON_Hooks hooks = {tracked_malloc, tracked_free};
    cJSON_InitHooks(&hooks);
    check_reply();
    check_reply_persistence();
    check_session_capture();
    check_first_session();
    check_failures();
    puts("PASS Telegram ingress: bounded UTF-8 reply + full user text, actual history normalization preserves 4096 user characters and existing limits, forwarded/caption/same-chat behavior, captured queue/session incarnation metadata + image context, deleted/recreated/foreign session rejection, first-use catalog refresh and heap fallback, queue/publish errors and allocation failure cleanup.");
    return 0;
}
