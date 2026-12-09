/* SPDX-License-Identifier: Apache-2.0 */
#include "progress_session_host.h"
#include <assert.h>
#define PUBLIC_SESSION_OLD "0123456789abcdef0123456789abcdef"
#define PUBLIC_SESSION_NEW "fedcba9876543210fedcba9876543210"
#define SAVED_SESSION_ID "agent:0:telegram:123:saved"

static claw_core_diagnostics_t s_diag;
static int64_t s_now;
static unsigned s_worker_ticks, s_send_count, s_edit_count, s_delete_count, s_cancel_count, s_resolve_count, s_build_count;
static uint32_t s_cancelled_id;
static const char *s_selected_session = "agent:0:telegram:123:new";
static const char *s_session_state = "idle";
static unsigned s_answer_count, s_action_count;
static const char *s_reply;
static char s_cancelled_session[256], s_deleted_id[24];
static char *s_last_markup;
static bool s_deleted_alias;
static claw_session_info_t s_catalog_entry;
static unsigned s_catalog_count;
static void (*s_during_send)(void);
static void (*s_during_edit)(void);
static void stop_worker(void);

const char *esp_err_to_name(esp_err_t err) { (void)err; return "mock error"; }
void *heap_caps_calloc(size_t count, size_t size, uint32_t capabilities)
{ (void)capabilities; return calloc(count, size); }
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return (void *)1; }
int xSemaphoreTake(SemaphoreHandle_t lock, uint32_t ticks) { (void)lock; (void)ticks; return 1; }
int xSemaphoreGive(SemaphoreHandle_t lock) { (void)lock; return 1; }
void vSemaphoreDelete(SemaphoreHandle_t lock) { (void)lock; }
uint32_t xTaskGetTickCount(void) { return (uint32_t)s_now; }
BaseType_t claw_task_create(const claw_task_config_t *config, void (*fn)(void *), void *arg, TaskHandle_t *task)
{ (void)config; (void)fn; (void)arg; *task = (void *)1; return pdPASS; }
void claw_task_delete(TaskHandle_t task) { (void)task; }
int64_t esp_timer_get_time(void) { return s_now * 1000; }
void vTaskDelay(uint32_t ticks) { s_now += ticks; if (!s_worker_ticks--) stop_worker(); }
claw_core_handle_t claw_agent_mgr_get_root_core(void) { return (void *)1; }
esp_err_t claw_core_get_diagnostics(claw_core_handle_t core, claw_core_diagnostics_t *diag)
{ (void)core; *diag = s_diag; return ESP_OK; }
esp_err_t claw_core_cancel_request(claw_core_handle_t core, uint32_t id)
{ (void)core; s_cancel_count++; s_cancelled_id = id; return ESP_OK; }
esp_err_t claw_core_cancel_session(claw_core_handle_t core, const char *id)
{ (void)core; s_cancel_count++; strlcpy(s_cancelled_session, id, sizeof(s_cancelled_session)); return ESP_OK; }
const char *claw_agent_mgr_session_state(const char *session) { (void)session; return s_session_state; }
esp_err_t cap_im_tg_history_action_token(uint32_t request, const char *session, char *out, size_t size)
{ assert(request && session); s_action_count++; strlcpy(out, "test-token", size); return ESP_OK; }
esp_err_t cap_im_tg_send_answer(const char *chat, const char *text, bool actions)
{ (void)chat; (void)text; (void)actions; s_answer_count++; return ESP_OK; }
esp_err_t cap_im_tg_send_answer_bound(const char *chat, const char *text, const char *token)
{ (void)token; return cap_im_tg_send_answer(chat, text, false); }
cap_im_tg_ui_config_t cap_im_tg_ui_config(void) { return (cap_im_tg_ui_config_t){.live_progress = true}; }
int cap_im_tg_lang_current(void) { return 0; }
const char *cap_im_tg_tr(int lang, cap_im_tg_i18n_id_t id)
{
    (void)lang;
    if (id == CAP_IM_TG_STR_PROGRESS_MINUTE_SHORT) return "min";
    if (id == CAP_IM_TG_STR_PROGRESS_SECOND_SHORT) return "sec";
    return host_i18n_key(id);
}
esp_err_t cap_im_tg_fmt(char *buf, size_t size, cap_im_tg_lang_t lang, cap_im_tg_i18n_id_t id, ...)
{ (void)lang; strlcpy(buf, host_i18n_key(id), size); return ESP_OK; }
void cap_im_tg_stop_typing(void) {}
esp_err_t cap_im_tg_current_session(char *buf, size_t size)
{ strlcpy(buf, s_selected_session, size); return ESP_OK; }
esp_err_t cap_im_tg_reply(const cap_im_tg_cmd_ctx_t *ctx, const char *text)
{ (void)ctx; s_reply = text; return ESP_OK; }
cJSON *cap_im_tg_kb_new(void) { return cJSON_CreateArray(); }
esp_err_t cap_im_tg_kb_add(cJSON *keyboard, const char *text, const char *data)
{
    cJSON *row = cJSON_CreateArray(), *button = cJSON_CreateObject();
    cJSON_AddStringToObject(button, "text", text); cJSON_AddStringToObject(button, "callback_data", data);
    cJSON_AddItemToArray(row, button); cJSON_AddItemToArray(keyboard, row); return ESP_OK;
}
char *cap_im_tg_kb_finish(cJSON *keyboard)
{
    cJSON *root = cJSON_CreateObject(); cJSON_AddItemToObject(root, "inline_keyboard", keyboard);
    char *result = cJSON_PrintUnformatted(root); cJSON_Delete(root); return result;
}
esp_err_t cap_im_tg_api_delete_message(const char *chat, const char *id)
{ (void)chat; s_delete_count++; strlcpy(s_deleted_id, id, sizeof(s_deleted_id)); return ESP_OK; }
esp_err_t cap_im_tg_api_call(const char *method, const char *json, char **response)
{
    assert(strcmp(method, "sendMessage") == 0); s_send_count++;
    cJSON *body = cJSON_Parse(json);
    free(s_last_markup); s_last_markup = cJSON_PrintUnformatted(cJSON_GetObjectItem(body, "reply_markup"));
    cJSON_Delete(body);
    if (s_during_send) s_during_send();
    *response = strdup("{\"ok\":true,\"result\":{\"message_id\":701}}"); return ESP_OK;
}
esp_err_t cap_im_tg_api_edit_markup(const char *chat, const char *id, const char *text, const char *markup, bool *unchanged)
{
    (void)chat; (void)id; (void)text; (void)unchanged; s_edit_count++;
    if (markup) { free(s_last_markup); s_last_markup = strdup(markup); }
    if (s_during_edit) s_during_edit();
    return ESP_OK;
}
esp_err_t cap_im_tg_api_edit_text(const char *chat, const char *id, const char *text, bool *unchanged)
{ return cap_im_tg_api_edit_markup(chat, id, text, NULL, unchanged); }
esp_err_t claw_session_mgr_resolve_chat_session_id(uint32_t agent, const char *channel, const char *chat,
    const char *alias, char *out, size_t size, size_t *length)
{
    s_resolve_count++; assert(agent == 0);
    if (s_deleted_alias || strcmp(alias, "missing") == 0) return ESP_ERR_NOT_FOUND;
    *length = (size_t)snprintf(out, size, "agent:0:%s:%s:%s", channel, chat, alias);
    return *length < size ? ESP_OK : ESP_ERR_INVALID_SIZE;
}
esp_err_t claw_session_mgr_catalog_get(const char *id, claw_session_info_t *out)
{
    s_catalog_count++;
    if (s_deleted_alias || strcmp(id, s_catalog_entry.id) != 0) return ESP_ERR_NOT_FOUND;
    *out = s_catalog_entry;
    return ESP_OK;
}
esp_err_t claw_session_mgr_build_session_id(const claw_session_build_context_t *ctx, char *out, size_t size, size_t *length)
{ s_build_count++; *length = (size_t)snprintf(out, size, "policy:%d", ctx->session_policy); return ESP_OK; }

/* Entire progress implementation plus selected production Stop/router helpers. */
#include "progress_production.c"

static void stop_worker(void) { s_progress.stop = true; }
static void once(void)
{
    s_worker_ticks = 1; s_progress.stop = false; s_progress.task = (void *)1;
    cap_im_tg_progress_worker(NULL);
    s_progress.task = (void *)1;
}
static void reset(void)
{
    memset(&s_progress, 0, sizeof(s_progress)); s_progress.task = (void *)1; s_progress.lock = (void *)1;
    memset(&s_diag, 0, sizeof(s_diag));
    s_now = 10000; s_send_count = s_edit_count = s_delete_count = s_cancel_count = s_resolve_count = s_build_count = 0;
    s_cancelled_id = 0; s_cancelled_session[0] = 0; s_reply = NULL;
    s_answer_count = s_action_count = 0; s_session_state = "idle";
    s_deleted_alias = false; s_during_send = s_during_edit = NULL;
    s_catalog_count = 0;
    memset(&s_catalog_entry, 0, sizeof(s_catalog_entry));
    strcpy(s_catalog_entry.id, PUBLIC_SESSION_OLD);
    strcpy(s_catalog_entry.session_id, SAVED_SESSION_ID);
    strcpy(s_catalog_entry.channel, "telegram");
    strcpy(s_catalog_entry.chat_id, "123");
    free(s_last_markup); s_last_markup = NULL;
}
static void bind(const char *session, uint32_t id)
{
    cap_im_tg_progress_begin_session("123", session);
    strlcpy(s_diag.active_session_id, session, sizeof(s_diag.active_session_id));
    s_diag.active_request_id = id; s_diag.phase = CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP;
    s_now += 1000;
}
static void new_generation(void) { cap_im_tg_progress_begin_session("123", "session-B"); }
static void stop_callback(const char *chat, const char *message, const char *args)
{
    cap_im_tg_cmd_ctx_t ctx = {.chat_id = chat, .message_id = message, .args = args, .from_callback = true};
    assert(cap_im_tg_cmd_stop(&ctx) == ESP_OK);
}
static void check_binding(claw_event_t *event, const char *json, claw_session_policy_t policy, int expected, const char *wanted)
{
    event->payload_json = (char *)json;
    cJSON *metadata = json ? cJSON_Parse(json) : NULL;
    const char *bound = (const char *)1;
    assert(claw_event_router_bound_session(event, metadata, policy, &bound) == expected);
    if (wanted) assert(bound && strcmp(bound, wanted) == 0); else assert(bound == NULL);
    cJSON_Delete(metadata);
}
int main(void)
{
    reset(); bind("session-A", 42); once();
    assert(s_send_count == 1 && strstr(s_last_markup, "prg:stop:42"));
    assert(s_progress.run.request_id == 42 && strcmp(s_progress.run.message_id, "701") == 0);
    assert(cap_im_tg_progress_stop_matches("123", "701", 42));
    stop_callback("123", "old-message", "42"); assert(s_cancel_count == 0 && s_progress.run.active);
    stop_callback("other-chat", "701", "42"); assert(s_cancel_count == 0);
    stop_callback("123", "701", "43"); assert(s_cancel_count == 0);
    stop_callback("123", "701", "0"); assert(s_cancel_count == 0);
    stop_callback("123", "701", "42");
    assert(s_cancel_count == 1 && s_cancelled_id == 42 && !s_progress.run.active);
    stop_callback("123", "701", "42"); assert(s_cancel_count == 1);

    reset(); bind("session-new-after-boot", 42); /* Same numeric ID, no old UI identity. */
    stop_callback("123", "701", "42"); assert(s_cancel_count == 0);
    once(); strlcpy(s_progress.run.message_id, "new-after-boot", sizeof(s_progress.run.message_id));
    stop_callback("123", "701", "42"); assert(s_cancel_count == 0);

    reset(); bind("session-A", 42);
    strcpy(s_diag.active_session_id, "session-B"); once();
    assert(s_progress.run.request_id == 0 && !strstr(s_last_markup, "prg:stop"));
    reset(); bind("session-A", 42); cap_im_tg_progress_set_label("Analyzing image"); once();
    assert(s_progress.run.request_id == 0 && !strstr(s_last_markup, "prg:stop"));

    reset(); bind("session-A", 42); once();
    cap_im_tg_progress_finish_session("123", "session-B", false, false);
    assert(s_progress.run.active && s_delete_count == 0);
    cap_im_tg_progress_finish_session("123", "session-A", false, false);
    assert(!s_progress.run.active && s_delete_count == 1);

    reset(); bind("session-A", 42); s_during_send = new_generation; once();
    assert(s_progress.run.active && strcmp(s_progress.run.session_id, "session-B") == 0);
    assert(!s_progress.run.message_id[0] && s_progress.run.request_id == 0);
    assert(s_delete_count == 1 && strcmp(s_deleted_id, "701") == 0);
    reset(); bind("session-A", 42); once();
    s_now += 3000; s_during_edit = new_generation; once();
    assert(s_edit_count == 1 && s_progress.run.active && strcmp(s_progress.run.session_id, "session-B") == 0);
    assert(!s_progress.run.message_id[0] && !s_progress.run.last_text[0]);

    reset(); bind("session-A", 42); once();
    s_diag.active_request_id = 43; s_now += 3000; once();
    assert(s_progress.run.request_id == 43 && strstr(s_last_markup, "prg:stop:43"));
    stop_callback("123", "701", "42"); assert(s_cancel_count == 0);
    stop_callback("123", "701", "43"); assert(s_cancel_count == 1 && s_cancelled_id == 43);

    /* A late final answer must not dismiss newer queued/running work. */
    reset(); bind("session-A", 43); once();
    claw_cap_call_context_t context = {.chat_id = "123", .session_id = "session-A", .source_cap = "claw_event_router"};
    const char *final = "{\"chat_id\":\"123\",\"message\":\"stored answer\",\"event_type\":\"out_message\",\"request_id\":42}";
    char output[128];
    s_session_state = "queued";
    assert(cap_im_tg_send_message_execute(final, &context, output, sizeof(output)) == ESP_OK && s_progress.run.active);
    s_session_state = "running";
    assert(cap_im_tg_send_message_execute(final, &context, output, sizeof(output)) == ESP_OK && s_progress.run.active);
    s_session_state = "idle"; context.session_id = "session-B";
    assert(cap_im_tg_send_message_execute(final, &context, output, sizeof(output)) == ESP_OK && s_progress.run.active);
    context.session_id = "session-A";
    assert(cap_im_tg_send_message_execute(final, &context, output, sizeof(output)) == ESP_OK && !s_progress.run.active);
    assert(s_answer_count == 4 && s_action_count == 4 && s_cancel_count == 0);

    reset();
    uint32_t photo = cap_im_tg_progress_begin_session("123", "same-session");
    cap_im_tg_progress_set_label_generation(photo, "Photo operation");
    uint32_t newer = cap_im_tg_progress_begin_session("123", "same-session");
    assert(photo && newer && photo != newer);
    cap_im_tg_progress_set_label_generation(newer, "New operation");
    cap_im_tg_progress_set_label_generation(photo, "Old photo completion");
    cap_im_tg_progress_finish_generation(photo);
    assert(s_progress.run.active && strcmp(s_progress.run.stage_label, "New operation") == 0);
    cap_im_tg_progress_finish_generation(0);
    assert(s_progress.run.active);
    cap_im_tg_progress_finish_generation(newer);
    assert(!s_progress.run.active);
    s_progress.generation = UINT32_MAX;
    assert(cap_im_tg_progress_begin_session("123", "same-session") == 1);

    reset();
    claw_event_t event = {.source_cap = "tg_gateway", .source_channel = "telegram", .chat_id = "123", .session_policy = CLAW_SESSION_POLICY_CHAT};
    const char *valid = "{\"session\":\"" PUBLIC_SESSION_OLD "\",\"session_id\":\"" SAVED_SESSION_ID "\"}";
    check_binding(&event, valid, CLAW_SESSION_POLICY_CHAT, ESP_OK, "agent:0:telegram:123:saved");
    check_binding(&event, "{\"session\":\"" PUBLIC_SESSION_OLD "\",\"session_id\":\"agent:0:telegram:999:saved\"}", CLAW_SESSION_POLICY_CHAT, ESP_ERR_INVALID_ARG, NULL);
    check_binding(&event, "{\"session\":\"" PUBLIC_SESSION_OLD "\",\"session_id\":\"agent:1:telegram:123:saved\"}", CLAW_SESSION_POLICY_CHAT, ESP_ERR_INVALID_ARG, NULL);
    check_binding(&event, "{\"session\":\"" PUBLIC_SESSION_OLD "\",\"session_id\":\"agent:0:web:123:saved\"}", CLAW_SESSION_POLICY_CHAT, ESP_ERR_INVALID_ARG, NULL);
    check_binding(&event, "{\"session\":\"" PUBLIC_SESSION_OLD "\",\"session_id\":\"agent:0:telegram:123:../bad\"}", CLAW_SESSION_POLICY_CHAT, ESP_ERR_INVALID_ARG, NULL);
    check_binding(&event, "{\"session_id\":\"" SAVED_SESSION_ID "\"}", CLAW_SESSION_POLICY_CHAT, ESP_ERR_INVALID_ARG, NULL);
    check_binding(&event, "{\"session\":\"short\",\"session_id\":\"" SAVED_SESSION_ID "\"}", CLAW_SESSION_POLICY_CHAT, ESP_ERR_INVALID_ARG, NULL);
    check_binding(&event, "{}", CLAW_SESSION_POLICY_CHAT, ESP_ERR_INVALID_ARG, NULL);
    check_binding(&event, "broken JSON", CLAW_SESSION_POLICY_CHAT, ESP_ERR_INVALID_ARG, NULL);
    s_deleted_alias = true;
    check_binding(&event, valid, CLAW_SESSION_POLICY_CHAT, ESP_ERR_NOT_FOUND, NULL);
    s_deleted_alias = false;
    /* Recreating the alias must not revive an old queued message: its internal
     * session string is identical, but its persistent public identity changed. */
    strcpy(s_catalog_entry.id, PUBLIC_SESSION_NEW);
    check_binding(&event, valid, CLAW_SESSION_POLICY_CHAT, ESP_ERR_NOT_FOUND, NULL);
    const char *recreated = "{\"session\":\"" PUBLIC_SESSION_NEW "\",\"session_id\":\"" SAVED_SESSION_ID "\"}";
    check_binding(&event, recreated, CLAW_SESSION_POLICY_CHAT, ESP_OK, SAVED_SESSION_ID);
    strcpy(s_catalog_entry.id, PUBLIC_SESSION_OLD);
    s_catalog_entry.agent_id = 1;
    check_binding(&event, valid, CLAW_SESSION_POLICY_CHAT, ESP_ERR_INVALID_ARG, NULL);
    s_catalog_entry.agent_id = 0;
    strcpy(s_catalog_entry.channel, "web");
    check_binding(&event, valid, CLAW_SESSION_POLICY_CHAT, ESP_ERR_INVALID_ARG, NULL);
    strcpy(s_catalog_entry.channel, "telegram"); strcpy(s_catalog_entry.chat_id, "999");
    check_binding(&event, valid, CLAW_SESSION_POLICY_CHAT, ESP_ERR_INVALID_ARG, NULL);
    strcpy(s_catalog_entry.chat_id, "123");
    unsigned resolved = s_resolve_count, catalogued = s_catalog_count;
    strcpy(event.source_cap, "other"); check_binding(&event, valid, CLAW_SESSION_POLICY_CHAT, ESP_OK, NULL);
    strcpy(event.source_cap, "tg_gateway"); strcpy(event.source_channel, "web");
    check_binding(&event, valid, CLAW_SESSION_POLICY_CHAT, ESP_OK, NULL);
    strcpy(event.source_channel, "telegram");
    for (int policy = CLAW_SESSION_POLICY_TRIGGER; policy <= CLAW_SESSION_POLICY_NOSAVE; policy++)
        check_binding(&event, "{}", (claw_session_policy_t)policy, ESP_OK, NULL);
    assert(s_resolve_count == resolved && s_catalog_count == catalogued);
    char copied[256]; size_t length = 0;
    event.payload_json = (char *)valid;
    assert(claw_event_router_prepare_session_id(&event, copied, sizeof(copied), &length) == ESP_OK);
    assert(strcmp(copied, "agent:0:telegram:123:saved") == 0 && length == strlen(copied) && s_build_count == 0);
    assert(claw_event_router_prepare_session_id(&event, copied, 2, &length) == ESP_ERR_INVALID_SIZE);
    s_deleted_alias = true;
    assert(claw_event_router_prepare_session_id(&event, copied, sizeof(copied), &length) == ESP_ERR_NOT_FOUND && s_build_count == 0);
    event.session_policy = CLAW_SESSION_POLICY_GLOBAL;
    assert(claw_event_router_prepare_session_id(&event, copied, sizeof(copied), &length) == ESP_OK && s_build_count == 1);
    assert(strcmp(copied, "policy:2") == 0);
    reset();
    puts("PASS: bound Stop, stale/reboot callbacks, session isolation, progress send/edit races, router captured-session validation and non-chat policy preservation");
    return 0;
}
