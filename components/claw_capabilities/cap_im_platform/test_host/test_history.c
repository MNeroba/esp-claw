/* Regression tests call the production action/confirmation functions. The
 * fixtures replace storage and Bot API I/O, never the action implementation. */
#include "cap_im_tg_internal.h"
#include "claw_agent_mgr.h"
#include "claw_memory.h"
#include "claw_session_mgr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    claw_session_info_t info;
    const char *role[32];
    char *text[32];
    size_t count;
    bool busy;
} session_t;

static session_t s_sessions[2];
static size_t s_current;
static int64_t s_now;
static bool s_quick_actions;
static unsigned s_reads, s_publishes, s_sends;
static char s_published_session[256], s_progress_session[256], s_delivery[16];
static char *s_published_text, *s_sent_text, *s_reply, *s_menu, *s_markup;
static esp_err_t s_send_result;
static const char *TAG = "history_host";

static void replace(char **target, const char *value)
{
    free(*target);
    *target = value ? strdup(value) : NULL;
}

static void reset(void)
{
    for (size_t i = 0; i < 2; i++) {
        for (size_t j = 0; j < s_sessions[i].count; j++) free(s_sessions[i].text[j]);
    }
    memset(s_sessions, 0, sizeof(s_sessions));
    for (size_t i = 0; i < 2; i++) {
        claw_session_info_t *info = &s_sessions[i].info;
        memset(info->id, i ? 'b' : 'a', 32);
        info->id[32] = 0;
        snprintf(info->session_id, sizeof(info->session_id), "0:telegram:42:%zu", i);
        strlcpy(info->channel, "telegram", sizeof(info->channel));
        strlcpy(info->chat_id, "42", sizeof(info->chat_id));
        snprintf(info->title, sizeof(info->title), "Session %zu", i);
    }
    s_current = 0;
    s_now += INT64_C(700000000); /* Expire receipts from earlier scenarios. */
    s_quick_actions = true;
    s_reads = s_publishes = s_sends = 0;
    s_send_result = ESP_OK;
    s_published_session[0] = s_progress_session[0] = s_delivery[0] = 0;
    replace(&s_published_text, NULL); replace(&s_sent_text, NULL);
    replace(&s_reply, NULL); replace(&s_menu, NULL); replace(&s_markup, NULL);
}

static void append(size_t session, const char *role, const char *text)
{
    session_t *s = &s_sessions[session];
    assert(s->count < 32);
    s->role[s->count] = role;
    s->text[s->count++] = strdup(text);
}

static session_t *find(const char *id, bool public_id)
{
    for (size_t i = 0; i < 2; i++) {
        if (strcmp(id, public_id ? s_sessions[i].info.id : s_sessions[i].info.session_id) == 0)
            return &s_sessions[i];
    }
    return NULL;
}

const char *cap_im_tg_admin_id(void) { return "42"; }
cap_im_tg_ui_config_t cap_im_tg_ui_config(void)
{
    return (cap_im_tg_ui_config_t){ .quick_actions = s_quick_actions };
}
int64_t esp_timer_get_time(void) { return s_now; }
void *heap_caps_malloc(size_t size, uint32_t caps) { return malloc(size); }
uint32_t esp_random(void)
{
    static uint32_t value = 0x11223344;
    return ++value;
}
esp_err_t cap_im_tg_current_session(char *buf, size_t size)
{
    strlcpy(buf, s_sessions[s_current].info.session_id, size);
    return ESP_OK;
}
esp_err_t claw_session_mgr_catalog_get_by_session_id(const char *id, claw_session_info_t *out)
{
    session_t *s = find(id, false);
    if (!s) return ESP_ERR_NOT_FOUND;
    *out = s->info;
    return ESP_OK;
}
esp_err_t claw_session_mgr_catalog_get(const char *id, claw_session_info_t *out)
{
    session_t *s = find(id, true);
    if (!s) return ESP_ERR_NOT_FOUND;
    *out = s->info;
    return ESP_OK;
}
esp_err_t claw_session_mgr_set_delivery(const char *id, const char *state)
{
    assert(find(id, false));
    strlcpy(s_delivery, state, sizeof(s_delivery));
    return ESP_OK;
}
claw_core_handle_t claw_agent_mgr_get_root_core(void) { return (claw_core_handle_t)1; }
const char *claw_core_session_state(claw_core_handle_t core, const char *id)
{
    session_t *s = find(id, false);
    assert(s);
    return s->busy ? "running" : "idle";
}
esp_err_t claw_memory_read_session_messages(const char *id, size_t before, size_t limit, cJSON **out)
{
    session_t *s = find(id, false);
    if (!s) return ESP_ERR_NOT_FOUND;
    s_reads++;
    size_t end = before && before < s->count ? before : s->count;
    size_t start = end > limit ? end - limit : 0;
    size_t bytes = 0;
    cJSON *page = cJSON_CreateObject(), *messages = cJSON_CreateArray();
    for (size_t i = end; i > start; i--) {
        size_t length = strlen(s->text[i - 1]);
        if (bytes + length > 32768 && cJSON_GetArraySize(messages)) break;
        cJSON *message = cJSON_CreateObject();
        cJSON_AddNumberToObject(message, "seq", i);
        cJSON_AddStringToObject(message, "role", s->role[i - 1]);
        cJSON_AddStringToObject(message, "text", s->text[i - 1]);
        cJSON_InsertItemInArray(messages, 0, message);
        bytes += length;
    }
    cJSON_AddNumberToObject(page, "total", s->count);
    cJSON_AddItemToObject(page, "messages", messages);
    *out = page;
    return ESP_OK;
}
esp_err_t cap_im_tg_reply(const cap_im_tg_cmd_ctx_t *ctx, const char *text)
{
    replace(&s_reply, text);
    return ESP_OK;
}
esp_err_t cap_im_tg_ui_open(const cap_im_tg_cmd_ctx_t *ctx, cap_im_tg_ui_kind_t kind,
                            const char *text, const char *markup)
{
    assert(!ctx->from_callback); /* An answer must not become a confirmation. */
    replace(&s_menu, text); replace(&s_markup, markup);
    return ESP_OK;
}
esp_err_t cap_im_tg_ui_close(const cap_im_tg_cmd_ctx_t *ctx, const char *text)
{
    return cap_im_tg_reply(ctx, text);
}
uint32_t cap_im_tg_progress_begin_session(const char *chat, const char *session)
{
    strlcpy(s_progress_session, session, sizeof(s_progress_session));
    return 1;
}
void cap_im_tg_progress_finish_session(const char *chat, const char *session, bool cancelled, bool failed)
{
    assert(strcmp(session, s_progress_session) == 0);
}
void cap_im_tg_progress_finish_generation(uint32_t generation) { assert(generation == 1); }
esp_err_t cap_im_tg_publish_text_session(const char *chat, const char *sender, const char *message,
                                         const char *text, const char *session, const char *public_session_id)
{
    assert(strcmp(chat, "42") == 0);
    session_t *origin = find(session, false);
    assert(origin && public_session_id && strcmp(public_session_id, origin->info.id) == 0);
    s_publishes++;
    strlcpy(s_published_session, session, sizeof(s_published_session));
    replace(&s_published_text, text);
    return ESP_OK;
}
esp_err_t cap_im_tg_send_answer(const char *chat, const char *text, bool with_actions)
{
    assert(!with_actions);
    s_sends++;
    replace(&s_sent_text, text);
    return s_send_result;
}

/* Only unrelated command destinations are mocked. The real registry parser,
 * confirmation dispatcher and command-context constructor are compiled below. */
esp_err_t cap_im_tg_api_answer_callback(const char *id, const char *text, bool alert) { return ESP_OK; }
esp_err_t cap_im_tg_api_send_text(const char *chat, const char *text)
{
    replace(&s_reply, text);
    return ESP_OK;
}
bool cap_im_tg_ui_callback_expired(const cap_im_tg_cmd_ctx_t *ctx) { return false; }
bool cap_im_tg_command_available(const cap_im_tg_command_t *cmd) { return cmd != NULL; }
const cap_im_tg_command_t *cap_im_tg_command_find(const char *id)
{
    static const cap_im_tg_command_t retry = { .id = "retry", .handler = cap_im_tg_cmd_retry };
    return strcmp(id, "retry") == 0 ? &retry : NULL;
}
esp_err_t cap_im_tg_cmd_stop(const cap_im_tg_cmd_ctx_t *ctx) { assert(false); return ESP_FAIL; }
static void cap_im_tg_cb_settings(const cap_im_tg_cmd_ctx_t *ctx, const char *verb, const char *arg) { assert(false); }
#define UNUSED_CALLBACK(name) \
    void name(const cap_im_tg_cmd_ctx_t *ctx, const char *verb, const char *arg) { assert(false); }
UNUSED_CALLBACK(cap_im_tg_cmd_dialog_callback)
UNUSED_CALLBACK(cap_im_tg_cmd_llm_callback)
UNUSED_CALLBACK(cap_im_tg_cmd_skill_callback)
UNUSED_CALLBACK(cap_im_tg_cmd_sched_callback)
UNUSED_CALLBACK(cap_im_tg_cmd_files_callback)
UNUSED_CALLBACK(cap_im_tg_cmd_system_callback)
UNUSED_CALLBACK(cap_im_tg_cmd_memory_callback)
UNUSED_CALLBACK(cap_im_tg_cmd_automation_callback)
UNUSED_CALLBACK(cap_im_tg_cmd_notifications_callback)
UNUSED_CALLBACK(cap_im_tg_cmd_pin_callback)
UNUSED_CALLBACK(cap_im_tg_cmd_context_callback)
#undef UNUSED_CALLBACK
#include "registry_callbacks.inc"

static cap_im_tg_cmd_ctx_t context(void)
{
    return (cap_im_tg_cmd_ctx_t){ .chat_id = "42", .user_id = "42", .message_id = "99",
                                 .args = "", .lang = CAP_IM_TG_LANG_EN };
}

static void completed(size_t session, uint32_t request, const char *answer, char *token)
{
    claw_core_completion_summary_t summary = { .request_id = request,
        .session_id = s_sessions[session].info.session_id, .final_text = answer,
        .context_persisted = true };
    cap_im_tg_history_completed(&summary);
    assert(cap_im_tg_history_action_token(request, summary.session_id, token, 16) == ESP_OK);
}

static void confirm(cap_im_tg_cmd_ctx_t *ctx, char *args, size_t size)
{
    assert(s_markup);
    cJSON *keyboard = cJSON_Parse(s_markup);
    const cJSON *row = cJSON_GetArrayItem(cJSON_GetObjectItem(keyboard, "inline_keyboard"), 0);
    const char *data = cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(row, 0), "callback_data"));
    assert(data && strncmp(data, "cfm:", 4) == 0);
    char action[24];
    assert(cap_im_tg_confirm_take(data + 4, action, sizeof(action), args, size) == CAP_IM_TG_CB_OK);
    assert(strcmp(action, "retry") == 0);
    assert(cap_im_tg_confirm_take(data + 4, action, sizeof(action), args, size) != CAP_IM_TG_CB_OK);
    cJSON_Delete(keyboard);
    ctx->confirmed = true;
    ctx->from_callback = true;
    ctx->args = args;
}

static void test_full_text_pinned_retry(void)
{
    reset();
    char *original = malloc(40001);
    for (size_t i = 0; i < 40000; i += 2) { original[i] = (char)0xd0; original[i + 1] = (char)0xaf; }
    original[40000] = 0;
    append(0, "user", original); append(0, "assistant", "Answer A");
    append(1, "user", "Unrelated B"); append(1, "assistant", "Answer B");
    char token[16], args[128];
    completed(0, 100, "Answer A", token);
    s_current = 1;
    cap_im_tg_cmd_ctx_t ctx = context();
    ctx.from_callback = true;
    assert(cap_im_tg_history_retry(&ctx, token) == ESP_OK);
    assert(s_publishes == 0 && s_menu && strstr(s_menu, "Session 0"));
    confirm(&ctx, args, sizeof(args));
    append(0, "user", "A newer request must not replace the pinned text");
    assert(cap_im_tg_history_retry(&ctx, NULL) == ESP_OK);
    assert(s_publishes == 1 && strcmp(s_published_text, original) == 0);
    assert(strcmp(s_published_session, s_sessions[0].info.session_id) == 0);
    assert(strcmp(s_progress_session, s_published_session) == 0);
    ctx.confirmed = false;
    assert(cap_im_tg_history_retry(&ctx, token) == ESP_OK);
    assert(s_publishes == 1); /* Content token was consumed once. */
    free(original);
}

static void test_snapshot_validation_and_default_cost(void)
{
    reset();
    append(0, "user", "question"); append(0, "assistant", "old persisted answer");
    claw_core_completion_summary_t summary = { .request_id = 101,
        .session_id = s_sessions[0].info.session_id, .final_text = "old persisted answer",
        .context_persisted = false };
    char token[16];
    s_quick_actions = false;
    cap_im_tg_history_completed(&summary);
    assert(s_reads == 0);
    s_quick_actions = true;
    cap_im_tg_history_completed(&summary);
    assert(s_reads == 0); /* Identical older text cannot hide failed context persistence. */
    assert(cap_im_tg_history_action_token(101, summary.session_id, token, sizeof(token)) == ESP_ERR_NOT_FOUND);
    summary.context_persisted = true;
    summary.final_text = "unsaved new answer";
    cap_im_tg_history_completed(&summary);
    assert(cap_im_tg_history_action_token(101, summary.session_id, token, sizeof(token)) == ESP_ERR_NOT_FOUND);
    strlcpy(s_sessions[0].info.channel, "web", sizeof(s_sessions[0].info.channel));
    summary.final_text = "old persisted answer";
    s_reads = 0;
    cap_im_tg_history_completed(&summary);
    assert(s_reads == 0); /* Web/background completions never create TG actions. */
}

static void test_continue_origin_and_staleness(void)
{
    reset();
    append(0, "user", "Question A"); append(0, "assistant", "Answer A");
    char token[16];
    completed(0, 200, "Answer A", token);
    s_current = 1;
    cap_im_tg_cmd_ctx_t ctx = context();
    assert(cap_im_tg_history_continue(&ctx, token) == ESP_OK);
    assert(s_publishes == 1 && strcmp(s_published_session, s_sessions[0].info.session_id) == 0);
    completed(0, 201, "Answer A", token);
    append(0, "user", "Newer question");
    assert(cap_im_tg_history_continue(&ctx, token) == ESP_OK && s_publishes == 1);
    assert(strcmp(s_reply, cap_im_tg_tr(ctx.lang, CAP_IM_TG_STR_HISTORY_ACTION_STALE)) == 0);
}

static void test_retry_revalidates_saved_record(void)
{
    reset();
    append(0, "user", "Saved file path and caption"); append(0, "assistant", "answer");
    cap_im_tg_cmd_ctx_t ctx = context();
    char args[128];
    assert(cap_im_tg_history_retry(&ctx, NULL) == ESP_OK); /* No in-memory receipt needed. */
    confirm(&ctx, args, sizeof(args));
    replace(&s_sessions[0].text[0], "Record replaced after confirmation");
    assert(cap_im_tg_history_retry(&ctx, NULL) == ESP_OK && s_publishes == 0);
    assert(strcmp(s_reply, cap_im_tg_tr(ctx.lang, CAP_IM_TG_STR_HISTORY_ACTION_EXPIRED)) == 0);
    ctx.args = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa:999:00000000";
    assert(cap_im_tg_history_retry(&ctx, NULL) == ESP_OK && s_publishes == 0);
    ctx.args = "malformed";
    assert(cap_im_tg_history_retry(&ctx, NULL) == ESP_OK && s_publishes == 0);
}

static void test_expiration_capacity_and_busy(void)
{
    reset();
    append(0, "user", "question"); append(0, "assistant", "answer");
    char tokens[9][16];
    for (uint32_t i = 0; i < 9; i++) { s_now += 1000; completed(0, 300 + i, "answer", tokens[i]); }
    cap_im_tg_cmd_ctx_t ctx = context();
    assert(cap_im_tg_history_continue(&ctx, tokens[0]) == ESP_OK && s_publishes == 0);
    s_sessions[0].busy = true;
    assert(cap_im_tg_history_continue(&ctx, tokens[8]) == ESP_OK && s_publishes == 0);
    assert(strcmp(s_reply, cap_im_tg_tr(ctx.lang, CAP_IM_TG_STR_HISTORY_ACTION_BUSY)) == 0);
    s_sessions[0].busy = false;
    s_now += INT64_C(700000000);
    assert(cap_im_tg_history_continue(&ctx, tokens[7]) == ESP_OK && s_publishes == 0);
}

static void test_resend_without_agent_or_tools(void)
{
    reset();
    char answer[8001];
    memset(answer, 'x', sizeof(answer) - 1); answer[sizeof(answer) - 1] = 0;
    append(0, "user", "question"); append(0, "assistant", answer);
    append(0, "user", "later request failed");
    cap_im_tg_cmd_ctx_t ctx = context();
    assert(cap_im_tg_cmd_resend(&ctx) == ESP_OK);
    assert(s_sends == 1 && s_publishes == 0 && strcmp(s_sent_text, answer) == 0);
    assert(strcmp(s_delivery, "submitted") == 0);
    s_send_result = ESP_FAIL;
    assert(cap_im_tg_cmd_resend(&ctx) == ESP_FAIL);
    assert(s_sends == 2 && s_publishes == 0 && strcmp(s_delivery, "failed") == 0);
    append(0, "assistant", "Session note: the previous request failed before producing a final answer.\nReason: timeout");
    s_send_result = ESP_OK;
    assert(cap_im_tg_cmd_resend(&ctx) == ESP_OK && s_publishes == 0);
    assert(strcmp(s_sent_text, s_sessions[0].text[3]) == 0);
    s_sessions[0].busy = true;
    assert(cap_im_tg_cmd_resend(&ctx) == ESP_OK && s_sends == 3);
}

static void test_real_confirmation_callback_dispatch(void)
{
    reset();
    append(0, "user", "Request A must survive switching to B");
    append(0, "assistant", "answer");
    cap_im_tg_cmd_ctx_t ctx = context();
    assert(cap_im_tg_cmd_retry(&ctx) == ESP_OK && s_publishes == 0);
    cJSON *keyboard = cJSON_Parse(s_markup);
    const cJSON *row = cJSON_GetArrayItem(cJSON_GetObjectItem(keyboard, "inline_keyboard"), 0);
    const char *data = cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(row, 0), "callback_data"));
    char callback[40];
    assert(data && strncmp(data, "cfm:", 4) == 0);
    strlcpy(callback, data, sizeof(callback));
    cJSON_Delete(keyboard);
    s_current = 1;
    cap_im_tg_registry_handle_callback("42", "42", "123", "callback1", callback, CAP_IM_TG_LANG_EN);
    assert(s_publishes == 1 && strcmp(s_published_session, s_sessions[0].info.session_id) == 0);
    assert(strcmp(s_published_text, s_sessions[0].text[0]) == 0);
    cap_im_tg_registry_handle_callback("42", "42", "123", "callback2", callback, CAP_IM_TG_LANG_EN);
    assert(s_publishes == 1); /* Actual callback parsing cannot reuse confirmation. */
}

int main(void)
{
    test_full_text_pinned_retry();
    test_snapshot_validation_and_default_cost();
    test_continue_origin_and_staleness();
    test_retry_revalidates_saved_record();
    test_expiration_capacity_and_busy();
    test_resend_without_agent_or_tools();
    test_real_confirmation_callback_dispatch();
    reset();
    puts("Telegram persisted-history actions: all scenarios passed");
    return 0;
}
