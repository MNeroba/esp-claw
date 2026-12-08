/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Dialog commands: /new, /stop, /retry, /sessions, /switch, /rename, /history.
 */
#include "cap_im_tg_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_agent_mgr.h"
#include "claw_core.h"
#include "claw_memory.h"
#include "claw_session_mgr.h"
#include "esp_log.h"

static const char *TAG = "cap_im_tg_dialog";

#define CAP_IM_TG_DIALOG_BUF  2048

static esp_err_t cap_im_tg_dialog_map(claw_session_mgr_alias_map_t *map)
{
    if (!map) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(map, 0, sizeof(*map));
    if (!claw_session_mgr_is_configured()) {
        return ESP_ERR_INVALID_STATE;
    }
    return claw_session_mgr_list_chat_sessions(0, "telegram", cap_im_tg_admin_id(), map);
}

static void cap_im_tg_dialog_title(const char *alias, char *buf, size_t size)
{
    buf[0] = '\0';
    if (alias && alias[0]) {
        (void)claw_session_mgr_get_chat_session_title(0,
                                                      "telegram",
                                                      cap_im_tg_admin_id(),
                                                      alias,
                                                      buf,
                                                      size);
    }
}

static bool cap_im_tg_dialog_title_is_valid(const char *title)
{
    size_t len = title ? strlen(title) : 0;

    if (len == 0 || len > CLAW_SESSION_MGR_ALIAS_MAX) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        char ch = title[i];

        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                (ch >= '0' && ch <= '9') || ch == ' ' || ch == '-' || ch == '_')) {
            return false;
        }
    }
    return true;
}

esp_err_t cap_im_tg_cmd_new(const cap_im_tg_cmd_ctx_t *ctx)
{
    char alias[CLAW_SESSION_MGR_ALIAS_MAX + 1] = {0};
    const char *name = cap_im_tg_trim(ctx->args);
    bool has_name = name[0] != '\0';
    char text[256];
    esp_err_t err;

    if (has_name && !claw_session_mgr_alias_is_valid(name)) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "new_invalid_alias"));
    }
    err = claw_session_mgr_new_chat_session(0,
                                            "telegram",
                                            cap_im_tg_admin_id(),
                                            has_name ? name : NULL,
                                            has_name,
                                            alias,
                                            sizeof(alias));
    if (err != ESP_OK) {
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, "new_failed", esp_err_to_name(err));
        return cap_im_tg_reply(ctx, text);
    }
    cap_im_tg_fmt(text, sizeof(text), ctx->lang, "new_created",
                  alias[0] ? alias : "-");
    size_t used = strlen(text);

    snprintf(text + used, sizeof(text) - used, "\n%s",
             cap_im_tg_tr(ctx->lang, "new_note"));
    return cap_im_tg_reply(ctx, text);
}

esp_err_t cap_im_tg_cmd_stop(const cap_im_tg_cmd_ctx_t *ctx)
{
    char session_id[CLAW_SESSION_MGR_ID_SIZE] = {0};
    claw_core_handle_t core = claw_agent_mgr_get_root_core();
    esp_err_t err;

    if (!core) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "err_no_core"));
    }
    err = cap_im_tg_current_session(session_id, sizeof(session_id));
    if (err == ESP_OK) {
        err = claw_core_cancel_session(core, session_id);
    }
    if (err == ESP_OK) {
        cap_im_tg_progress_finish(ctx->chat_id, true, false);
        cap_im_tg_stop_typing();
        if (ctx->from_callback) {
            /* The progress message is removed; no extra chat message. */
            return ESP_OK;
        }
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "stop_sent"));
    }
    if (ctx->from_callback) {
        return ESP_OK;
    }
    if (err == ESP_ERR_NOT_FOUND) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "stop_none"));
    }
    return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "stop_failed"));
}

esp_err_t cap_im_tg_cmd_retry(const cap_im_tg_cmd_ctx_t *ctx)
{
    char text[CAP_IM_TG_LAST_TEXT_MAX];
    char tools[CAP_IM_TG_LAST_TOOLS_MAX];
    char message[1024];

    if (!cap_im_tg_take_last_request(text, sizeof(text), tools, sizeof(tools))) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "retry_none"));
    }
    if (tools[0] && !ctx->confirmed) {
        char token[16];
        char *keyboard = NULL;
        cJSON *kb = cap_im_tg_kb_new();
        char data[32];

        if (!kb) {
            return ESP_ERR_NO_MEM;
        }
        if (cap_im_tg_confirm_create("retry", "", token, sizeof(token)) != ESP_OK) {
            cJSON_Delete(kb);
            return ESP_FAIL;
        }
        snprintf(data, sizeof(data), "cfm:%s", token);
        (void)cap_im_tg_kb_add(kb, cap_im_tg_tr(ctx->lang, "btn_confirm"), data);
        (void)cap_im_tg_kb_add(kb, cap_im_tg_tr(ctx->lang, "btn_cancel"), "dlg:cancel");
        keyboard = cap_im_tg_kb_finish(kb);
        char warning[384];

        cap_im_tg_fmt(warning, sizeof(warning), ctx->lang, "retry_warning", tools);
        snprintf(message, sizeof(message), "%s\n%s\n\n%s",
                 cap_im_tg_tr(ctx->lang, "retry_confirm"),
                 warning,
                 text);
        esp_err_t err = cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_CONFIRM, message, keyboard);

        free(keyboard);
        return err;
    }

    if (!ctx->chat_id || !text[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    cap_im_tg_progress_begin(ctx->chat_id);
    if (cap_im_tg_publish_text(ctx->chat_id, ctx->user_id, ctx->message_id, text) != ESP_OK) {
        cap_im_tg_progress_finish(ctx->chat_id, true, true);
        if (ctx->from_callback) {
            return cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, "err_generic"));
        }
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "err_generic"));
    }
    if (ctx->from_callback) {
        return cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, "retry_sent"));
    }
    return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "retry_sent"));
}

static void cap_im_tg_dialog_sessions_keyboard(const claw_session_mgr_alias_map_t *map,
                                               size_t page,
                                               size_t pages,
                                               char **out)
{
    cJSON *keyboard = cap_im_tg_kb_new();
    size_t start = page * CAP_IM_TG_SESSION_PAGE_SIZE;
    size_t end = start + CAP_IM_TG_SESSION_PAGE_SIZE;

    *out = NULL;
    if (!keyboard) {
        return;
    }
    if (end > map->session_count) {
        end = map->session_count;
    }
    for (size_t i = start; i < end; i++) {
        const char *alias = map->sessions[i];
        char title[CLAW_SESSION_TITLE_SIZE];
        char label[128];
        char data[48];

        cap_im_tg_dialog_title(alias, title, sizeof(title));
        if (strcmp(alias, map->current_alias) == 0) {
            snprintf(label, sizeof(label), "◆ %s", title[0] ? title : alias);
        } else {
            snprintf(label, sizeof(label), "%s", title[0] ? title : alias);
        }
        snprintf(data, sizeof(data), "dlg:sw:%s", alias);
        (void)cap_im_tg_kb_add(keyboard, label, data);
    }
    if (pages > 1) {
        char data[24];

        if (page > 0) {
            snprintf(data, sizeof(data), "dlg:pg:%u", (unsigned)(page - 1));
            (void)cap_im_tg_kb_add(keyboard,
                                   cap_im_tg_tr(cap_im_tg_lang_current(), "btn_prev"), data);
        }
        if (page + 1 < pages) {
            snprintf(data, sizeof(data), "dlg:pg:%u", (unsigned)(page + 1));
            (void)cap_im_tg_kb_add(keyboard,
                                   cap_im_tg_tr(cap_im_tg_lang_current(), "btn_next"), data);
        }
    }
    (void)cap_im_tg_kb_add(keyboard,
                           cap_im_tg_tr(cap_im_tg_lang_current(), "btn_close"), "dlg:close");
    *out = cap_im_tg_kb_finish(keyboard);
}

static void cap_im_tg_dialog_sessions_render(const cap_im_tg_cmd_ctx_t *ctx,
                                             size_t page,
                                             const char *note)
{
    claw_session_mgr_alias_map_t map;
    esp_err_t err = cap_im_tg_dialog_map(&map);
    char *text;
    size_t used = 0;
    char *keyboard = NULL;
    size_t pages;

    if (err != ESP_OK) {
        (void)cap_im_tg_ui_update(ctx,
                                  cap_im_tg_tr(ctx->lang, err == ESP_ERR_INVALID_STATE ?
                                               "err_no_session" : "err_generic"),
                                  NULL);
        return;
    }
    if (map.session_count == 0) {
        (void)cap_im_tg_ui_update(ctx, cap_im_tg_tr(ctx->lang, "sessions_empty"), NULL);
        return;
    }
    pages = (map.session_count + CAP_IM_TG_SESSION_PAGE_SIZE - 1) / CAP_IM_TG_SESSION_PAGE_SIZE;
    if (page >= pages) {
        page = pages - 1;
    }
    text = calloc(1, CAP_IM_TG_DIALOG_BUF);
    if (!text) {
        return;
    }
    char header[96];

    cap_im_tg_fmt(header, sizeof(header), ctx->lang, "sessions_title",
                  (int)map.session_count);
    snprintf(text, CAP_IM_TG_DIALOG_BUF, "%s", header);
    used = strlen(text);
    if (note && note[0]) {
        snprintf(text + used, CAP_IM_TG_DIALOG_BUF - used, "\n\n%s", note);
        used = strlen(text);
    }

    size_t start = page * CAP_IM_TG_SESSION_PAGE_SIZE;
    size_t end = start + CAP_IM_TG_SESSION_PAGE_SIZE;

    if (end > map.session_count) {
        end = map.session_count;
    }
    for (size_t i = start; i < end; i++) {
        const char *alias = map.sessions[i];
        char title[CLAW_SESSION_TITLE_SIZE];
        bool current = strcmp(alias, map.current_alias) == 0;
        char line[192];

        cap_im_tg_dialog_title(alias, title, sizeof(title));
        if (current) {
            snprintf(line, sizeof(line), "\n◆ %s (%s)", title[0] ? title : alias, alias);
        } else {
            snprintf(line, sizeof(line), "\n• %s (%s)", title[0] ? title : alias, alias);
        }
        if (used + strlen(line) + 64 < CAP_IM_TG_DIALOG_BUF) {
            snprintf(text + used, CAP_IM_TG_DIALOG_BUF - used, "%s", line);
            used = strlen(text);
        }
    }
    if (pages > 1) {
        char page_line[64];

        cap_im_tg_fmt(page_line, sizeof(page_line), ctx->lang, "sessions_page",
                      (int)(page + 1), (int)pages);
        if (used + strlen(page_line) + 4 < CAP_IM_TG_DIALOG_BUF) {
            snprintf(text + used, CAP_IM_TG_DIALOG_BUF - used, "\n%s", page_line);
            used = strlen(text);
        }
    }
    cap_im_tg_dialog_sessions_keyboard(&map, page, pages, &keyboard);
    (void)cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_MENU, text, keyboard);
    free(keyboard);
    free(text);
}

static void cap_im_tg_dialog_send_sessions(const cap_im_tg_cmd_ctx_t *ctx, size_t page)
{
    cap_im_tg_dialog_sessions_render(ctx, page, NULL);
}

esp_err_t cap_im_tg_cmd_sessions(const cap_im_tg_cmd_ctx_t *ctx)
{
    cap_im_tg_dialog_send_sessions(ctx, 0);
    return ESP_OK;
}

static esp_err_t cap_im_tg_dialog_switch(const cap_im_tg_cmd_ctx_t *ctx, const char *alias)
{
    char out_alias[CLAW_SESSION_MGR_ALIAS_MAX + 1] = {0};
    char note[192];
    esp_err_t err;

    if (!alias || !alias[0]) {
        cap_im_tg_dialog_send_sessions(ctx, 0);
        return ESP_OK;
    }
    if (!claw_session_mgr_alias_is_valid(alias)) {
        cap_im_tg_fmt(note, sizeof(note), ctx->lang, "switch_missing", alias);
        cap_im_tg_dialog_sessions_render(ctx, 0, note);
        return ESP_OK;
    }
    err = claw_session_mgr_switch_chat_session(0,
                                               "telegram",
                                               cap_im_tg_admin_id(),
                                               alias,
                                               out_alias,
                                               sizeof(out_alias));
    if (err == ESP_OK) {
        cap_im_tg_fmt(note, sizeof(note), ctx->lang, "switch_ok", out_alias);
    } else if (err == ESP_ERR_NOT_FOUND) {
        cap_im_tg_fmt(note, sizeof(note), ctx->lang, "switch_missing", alias);
    } else {
        cap_im_tg_fmt(note, sizeof(note), ctx->lang, "err_generic");
    }
    /* The menu reflects the active session immediately. */
    cap_im_tg_dialog_sessions_render(ctx, 0, note);
    return ESP_OK;
}

esp_err_t cap_im_tg_cmd_switch(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *alias = cap_im_tg_trim(ctx->args);

    if (!alias[0]) {
        cap_im_tg_dialog_send_sessions(ctx, 0);
        return ESP_OK;
    }
    return cap_im_tg_dialog_switch(ctx, alias);
}

esp_err_t cap_im_tg_cmd_rename(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *title = cap_im_tg_trim(ctx->args);
    claw_session_mgr_alias_map_t map;
    char text[192];
    esp_err_t err;

    if (!title[0]) {
        char prompt[160];

        cap_im_tg_fmt(prompt, sizeof(prompt), ctx->lang, "rename_prompt",
                      CLAW_SESSION_MGR_ALIAS_MAX);
        cap_im_tg_pending_set(CAP_IM_TG_PENDING_RENAME);
        return cap_im_tg_reply(ctx, prompt);
    }
    if (!cap_im_tg_dialog_title_is_valid(title)) {
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, "rename_invalid",
                      CLAW_SESSION_MGR_ALIAS_MAX);
        return cap_im_tg_reply(ctx, text);
    }
    err = cap_im_tg_dialog_map(&map);
    if (err != ESP_OK) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "err_no_session"));
    }
    err = claw_session_mgr_set_chat_session_title(0,
                                                  "telegram",
                                                  cap_im_tg_admin_id(),
                                                  map.current_alias,
                                                  title);
    if (err != ESP_OK) {
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, "rename_failed", esp_err_to_name(err));
        return cap_im_tg_reply(ctx, text);
    }
    cap_im_tg_fmt(text, sizeof(text), ctx->lang, "rename_done", title);
    return cap_im_tg_reply(ctx, text);
}

esp_err_t cap_im_tg_cmd_history(const cap_im_tg_cmd_ctx_t *ctx)
{
    uint32_t count = CAP_IM_TG_HISTORY_LIMIT_DEF;
    const char *arg = cap_im_tg_trim(ctx->args);
    char session_id[CLAW_SESSION_MGR_ID_SIZE] = {0};
    char usage[96];
    cJSON *page = NULL;
    cJSON *messages;
    char *text;
    size_t used = 0;
    esp_err_t err;

    if (arg[0] && !cap_im_tg_parse_u32(arg, 1, CAP_IM_TG_HISTORY_LIMIT_MAX, &count)) {
        cap_im_tg_fmt(usage, sizeof(usage), ctx->lang, "history_usage",
                      CAP_IM_TG_HISTORY_LIMIT_MAX);
        return cap_im_tg_reply(ctx, usage);
    }
    err = cap_im_tg_current_session(session_id, sizeof(session_id));
    if (err != ESP_OK) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "err_no_session"));
    }
    err = claw_memory_read_session_messages(session_id, 0, count, &page);
    if (err == ESP_ERR_NOT_FOUND) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "history_empty"));
    }
    if (err != ESP_OK || !page) {
        cJSON_Delete(page);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "history_failed"));
    }
    messages = cJSON_GetObjectItem(page, "messages");
    int total = cJSON_IsArray(messages) ? cJSON_GetArraySize(messages) : 0;

    if (total == 0) {
        cJSON_Delete(page);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "history_empty"));
    }
    text = calloc(1, CAP_IM_TG_DIALOG_BUF * 2);
    if (!text) {
        cJSON_Delete(page);
        return ESP_ERR_NO_MEM;
    }
    char header[96];

    cap_im_tg_fmt(header, sizeof(header), ctx->lang, "history_title", total);
    snprintf(text, CAP_IM_TG_DIALOG_BUF * 2, "%s", header);
    used = strlen(text);

    cJSON *item = NULL;

    cJSON_ArrayForEach(item, messages) {
        cJSON *role_json = cJSON_GetObjectItem(item, "role");
        cJSON *text_json = cJSON_GetObjectItem(item, "text");
        const char *role = cJSON_GetStringValue(role_json);
        const char *value = cJSON_GetStringValue(text_json);
        char line[256];

        if (!role || !value) {
            continue;
        }
        cap_im_tg_fmt(line, sizeof(line), ctx->lang,
                      strcmp(role, "user") == 0 ? "history_item_user" : "history_item_agent",
                      value);
        if (used + strlen(line) + 4 >= CAP_IM_TG_DIALOG_BUF * 2) {
            break;
        }
        snprintf(text + used, CAP_IM_TG_DIALOG_BUF * 2 - used, "\n\n%s", line);
        used = strlen(text);
    }
    cJSON_Delete(page);
    err = cap_im_tg_reply(ctx, text);
    free(text);
    return err;
}

void cap_im_tg_cmd_dialog_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                   const char *verb,
                                   const char *arg)
{
    if (!ctx || !verb) {
        return;
    }
    if (strcmp(verb, "list") == 0) {
        cap_im_tg_dialog_send_sessions(ctx, 0);
        return;
    }
    if (strcmp(verb, "pg") == 0) {
        uint32_t page = 0;

        if (cap_im_tg_parse_u32(arg, 0, 64, &page)) {
            cap_im_tg_dialog_send_sessions(ctx, page);
        }
        return;
    }
    if (strcmp(verb, "sw") == 0) {
        (void)cap_im_tg_dialog_switch(ctx, arg);
        return;
    }
    if (strcmp(verb, "retry") == 0) {
        cap_im_tg_cmd_ctx_t next = *ctx;

        (void)cap_im_tg_ui_strip(ctx);
        /* The quick-action keyboard lives on a content message: never turn
         * that answer into a menu. */
        next.from_callback = false;
        next.message_id = "";
        (void)cap_im_tg_cmd_retry(&next);
        return;
    }
    if (strcmp(verb, "cont") == 0) {
        char session_text[] = "Continue";

        (void)cap_im_tg_ui_strip(ctx);
        cap_im_tg_progress_begin(ctx->chat_id);
        if (cap_im_tg_publish_text(ctx->chat_id, ctx->user_id, ctx->message_id,
                                   session_text) != ESP_OK) {
            cap_im_tg_progress_finish(ctx->chat_id, true, true);
        }
        return;
    }
    if (strcmp(verb, "skill") == 0) {
        (void)cap_im_tg_ui_strip(ctx);
        (void)cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "skill_save_usage"));
        return;
    }
    if (strcmp(verb, "cancel") == 0) {
        cap_im_tg_pending_clear();
        (void)cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, "pending_cancelled"));
        return;
    }
    if (strcmp(verb, "close") == 0) {
        (void)cap_im_tg_ui_close(ctx, NULL);
        return;
    }
    ESP_LOGW(TAG, "unknown dialog callback '%s'", verb);
}
