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
#include <time.h>

#include "claw_agent_mgr.h"
#include "claw_core.h"
#include "claw_memory.h"
#include "esp_timer.h"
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

    if (len == 0 || len >= CLAW_SESSION_TITLE_SIZE) {
        return false;
    }
    /* Titles are display data, not aliases: allow UTF-8 (Cyrillic/Latvian) and
     * punctuation, but reject ASCII control bytes and newlines. */
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)title[i];

        if (ch < 0x20 || ch == 0x7f) {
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

/* The original helper returned the JSON through an out parameter. Keep this
 * tiny wrapper's storage local to the caller instead of a global. */
static char *cap_im_tg_dialog_keyboard_json(cJSON *result,
                                            const char *current_alias,
                                            size_t page,
                                            size_t pages)
{
    cJSON *keyboard = cap_im_tg_kb_new();
    cJSON *items = cJSON_GetObjectItem(result, "items");
    cJSON *item;
    size_t start = page * CAP_IM_TG_SESSION_PAGE_SIZE;
    size_t index = 0;

    if (!keyboard) return NULL;
    cJSON_ArrayForEach(item, items) {
        if (index++ < start || index > start + CAP_IM_TG_SESSION_PAGE_SIZE) continue;
        const char *alias = cJSON_GetStringValue(cJSON_GetObjectItem(item, "alias"));
        const char *title = cJSON_GetStringValue(cJSON_GetObjectItem(item, "title"));
        char label[128];
        char data[64];
        if (!alias || !alias[0]) continue;
        snprintf(label, sizeof(label), "%s%s%s",
                 (current_alias && strcmp(alias, current_alias) == 0) ? "◆ " : "",
                 title && title[0] ? title : cap_im_tg_tr(cap_im_tg_lang_current(), "sessions_untitled"),
                 cJSON_IsTrue(cJSON_GetObjectItem(item, "pinned")) ? " 📌" : "");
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
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(cap_im_tg_lang_current(), "sessions_pin"),
                           "dlg:pin");
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(cap_im_tg_lang_current(), "sessions_unpin"),
                           "dlg:unpin");
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(cap_im_tg_lang_current(), "sessions_delete"),
                           "dlg:del");
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(cap_im_tg_lang_current(), "sessions_cleanup"),
                           "dlg:clean");
    (void)cap_im_tg_kb_add(keyboard,
                           cap_im_tg_tr(cap_im_tg_lang_current(), "btn_close"), "dlg:close");
    return cap_im_tg_kb_finish(keyboard);
}

static void cap_im_tg_dialog_sessions_render(const cap_im_tg_cmd_ctx_t *ctx,
                                             size_t page,
                                             const char *note)
{
    claw_session_mgr_alias_map_t map;
    cJSON *result = NULL;
    cJSON *items = NULL;
    cJSON *item;
    char *text = NULL;
    char *keyboard = NULL;
    size_t count = 0;
    size_t pages = 1;
    size_t used = 0;

    esp_err_t err = cap_im_tg_dialog_map(&map);
    if (err != ESP_OK) {
        (void)cap_im_tg_ui_update(ctx,
                                  cap_im_tg_tr(ctx->lang, err == ESP_ERR_INVALID_STATE ?
                                               "err_no_session" : "err_generic"),
                                  NULL);
        return;
    }
    err = claw_session_mgr_catalog_list("telegram", 0, 50, &result);
    items = result ? cJSON_GetObjectItem(result, "items") : NULL;
    count = cJSON_IsArray(items) ? (size_t)cJSON_GetArraySize(items) : 0;
    if (err != ESP_OK || count == 0) {
        cJSON_Delete(result);
        (void)cap_im_tg_ui_update(ctx, cap_im_tg_tr(ctx->lang, "sessions_empty"), NULL);
        return;
    }
    pages = (count + CAP_IM_TG_SESSION_PAGE_SIZE - 1) / CAP_IM_TG_SESSION_PAGE_SIZE;
    if (page >= pages) page = pages - 1;
    text = calloc(1, CAP_IM_TG_DIALOG_BUF);
    if (!text) { cJSON_Delete(result); return; }
    char header[96];
    cap_im_tg_fmt(header, sizeof(header), ctx->lang, "sessions_title", (int)count);
    used = (size_t)snprintf(text, CAP_IM_TG_DIALOG_BUF, "%s", header);
    if (note && note[0] && used + strlen(note) + 4 < CAP_IM_TG_DIALOG_BUF) {
        used += (size_t)snprintf(text + used, CAP_IM_TG_DIALOG_BUF - used, "\n\n%s", note);
    }
    size_t start = page * CAP_IM_TG_SESSION_PAGE_SIZE;
    size_t index = 0;
    cJSON_ArrayForEach(item, items) {
        if (index < start) { index++; continue; }
        if (index >= start + CAP_IM_TG_SESSION_PAGE_SIZE) break;
        index++;
        const char *alias = cJSON_GetStringValue(cJSON_GetObjectItem(item, "alias"));
        const char *title = cJSON_GetStringValue(cJSON_GetObjectItem(item, "title"));
        double last_ms = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "last_message_at"));
        char stamp[32] = "";
        char line[256];
        bool current = alias && strcmp(alias, map.current_alias) == 0;
        bool pinned = cJSON_IsTrue(cJSON_GetObjectItem(item, "pinned"));
        if (last_ms > 0) cap_im_tg_format_clock((int64_t)(last_ms / 1000.0), stamp, sizeof(stamp));
        snprintf(line, sizeof(line), "\n%s%s · %s%s%s",
                 current ? "◆ " : "• ",
                 title && title[0] ? title : cap_im_tg_tr(ctx->lang, "sessions_untitled"),
                 stamp[0] ? stamp : "—",
                 pinned ? " · 📌" : "",
                 current ? " · ●" : "");
        if (used + strlen(line) + 64 < CAP_IM_TG_DIALOG_BUF) {
            used += (size_t)snprintf(text + used, CAP_IM_TG_DIALOG_BUF - used, "%s", line);
        }
    }
    if (pages > 1) {
        char page_line[64];
        cap_im_tg_fmt(page_line, sizeof(page_line), ctx->lang, "sessions_page",
                      (int)(page + 1), (int)pages);
        if (used + strlen(page_line) + 4 < CAP_IM_TG_DIALOG_BUF) {
            snprintf(text + used, CAP_IM_TG_DIALOG_BUF - used, "\n%s", page_line);
        }
    }
    keyboard = cap_im_tg_dialog_keyboard_json(result, map.current_alias, page, pages);
    (void)cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_MENU, text, keyboard);
    free(keyboard);
    free(text);
    cJSON_Delete(result);
}

static bool cap_im_tg_retention_eligible(cJSON *item, const char *current_session_id)
{
    const char *session_id = cJSON_GetStringValue(cJSON_GetObjectItem(item, "session_id"));
    const char *source = cJSON_GetStringValue(cJSON_GetObjectItem(item, "source"));

    if (!session_id || !session_id[0] || !source) return false;
    if (current_session_id && strcmp(session_id, current_session_id) == 0) return false;
    if (strncmp(session_id, "auto_", 5) == 0) return false;
    if (strcmp(source, "telegram") != 0 && strcmp(source, "web") != 0 &&
            strcmp(source, "local") != 0) {
        return false;
    }
    if (strcmp(claw_agent_mgr_session_state(session_id), "idle") != 0) return false;
    return true;
}

static esp_err_t cap_im_tg_current_catalog_info(claw_session_info_t *info)
{
    char session_id[CLAW_SESSION_MGR_ID_SIZE];
    esp_err_t err = cap_im_tg_current_session(session_id, sizeof(session_id));
    if (err != ESP_OK) return err;
    return claw_session_mgr_catalog_get_by_session_id(session_id, info);
}

static esp_err_t cap_im_tg_session_delete_by_public_id(const char *public_id)
{
    claw_session_info_t info;
    if (!public_id || claw_session_mgr_catalog_get(public_id, &info) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    if (claw_session_mgr_catalog_get_by_session_id(info.session_id, &info) != ESP_OK ||
            info.pinned ||
            strncmp(info.session_id, "auto_", 5) == 0 ||
            (strcmp(info.channel, "telegram") != 0 && strcmp(info.channel, "web") != 0 &&
             strcmp(info.channel, "local") != 0) ||
            strcmp(claw_agent_mgr_session_state(info.session_id), "idle") != 0) {
        return ESP_ERR_INVALID_STATE;
    }
    return claw_agent_mgr_delete_session(public_id);
}

static int cap_im_tg_cleanup_execute(cJSON *candidates, const char *current_session_id)
{
    int deleted = 0;
    cJSON *item;

    cJSON_ArrayForEach(item, candidates) {
        if (!cap_im_tg_retention_eligible(item, current_session_id)) continue;
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(item, "id"));
        if (id && cap_im_tg_session_delete_by_public_id(id) == ESP_OK) deleted++;
    }
    return deleted;
}

static cJSON *cap_im_tg_cleanup_candidates(uint32_t days, const char *current_session_id)
{
    cJSON *raw = NULL;
    cJSON *filtered = cJSON_CreateArray();

    if (!filtered || claw_session_mgr_catalog_list_retention(days, &raw) != ESP_OK) {
        cJSON_Delete(raw);
        cJSON_Delete(filtered);
        return NULL;
    }
    cJSON *item;
    cJSON_ArrayForEach(item, raw) {
        if (cap_im_tg_retention_eligible(item, current_session_id)) {
            cJSON *copy = cJSON_Duplicate(item, true);
            if (copy) cJSON_AddItemToArray(filtered, copy);
        }
    }
    cJSON_Delete(raw);
    return filtered;
}

void cap_im_tg_retention_tick(void)
{
    static int64_t last_check_ms;
    int64_t now_ms = esp_timer_get_time() / 1000;
    cap_im_tg_ui_config_t ui = cap_im_tg_ui_config();

    if (ui.session_retention_days == 0 || time(NULL) <= 1700000000) return;
    if (last_check_ms && now_ms - last_check_ms < 24LL * 60 * 60 * 1000) return;
    last_check_ms = now_ms;
    char current[CLAW_SESSION_MGR_ID_SIZE] = {0};
    (void)cap_im_tg_current_session(current, sizeof(current));
    cJSON *candidates = cap_im_tg_cleanup_candidates(ui.session_retention_days, current);
    if (candidates) {
        int deleted = cap_im_tg_cleanup_execute(candidates, current);
        if (deleted) ESP_LOGI(TAG, "Automatic session retention deleted %d session(s)", deleted);
        cJSON_Delete(candidates);
    }
}

static esp_err_t cap_im_tg_sessions_confirm(const cap_im_tg_cmd_ctx_t *ctx,
                                            const char *action,
                                            const char *text)
{
    cJSON *kb = cap_im_tg_kb_new();
    char token[16];
    char data[32];

    if (!kb || cap_im_tg_confirm_create("sessions", action, token, sizeof(token)) != ESP_OK) {
        cJSON_Delete(kb);
        return ESP_ERR_NO_MEM;
    }
    snprintf(data, sizeof(data), "cfm:%s", token);
    (void)cap_im_tg_kb_add(kb, cap_im_tg_tr(ctx->lang, "btn_confirm"), data);
    (void)cap_im_tg_kb_add(kb, cap_im_tg_tr(ctx->lang, "btn_cancel"), "dlg:list");
    char *keyboard = cap_im_tg_kb_finish(kb);
    esp_err_t err = cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_CONFIRM, text, keyboard);
    free(keyboard);
    return err;
}

static esp_err_t cap_im_tg_sessions_pin(const cap_im_tg_cmd_ctx_t *ctx, bool pinned)
{
    claw_session_info_t info;
    esp_err_t err = cap_im_tg_current_catalog_info(&info);

    if (err != ESP_OK) return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "err_no_session"));
    err = claw_session_mgr_catalog_set_pinned(info.id, pinned);
    if (err != ESP_OK) return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "err_generic"));
    cap_im_tg_dialog_sessions_render(ctx, 0,
                                     cap_im_tg_tr(ctx->lang, pinned ? "sessions_pinned_done"
                                                                   : "sessions_unpinned_done"));
    return ESP_OK;
}

static esp_err_t cap_im_tg_sessions_delete(const cap_im_tg_cmd_ctx_t *ctx)
{
    claw_session_info_t info;
    esp_err_t err = cap_im_tg_current_catalog_info(&info);

    if (err != ESP_OK) return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "err_no_session"));
    if (!ctx->confirmed) {
        return cap_im_tg_sessions_confirm(ctx, "delete",
                                          cap_im_tg_tr(ctx->lang, "sessions_delete_confirm"));
    }
    err = cap_im_tg_session_delete_by_public_id(info.id);
    if (err == ESP_ERR_INVALID_STATE) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "sessions_busy"));
    }
    if (err != ESP_OK) return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "err_generic"));
    return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "sessions_deleted"));
}

static esp_err_t cap_im_tg_sessions_cleanup(const cap_im_tg_cmd_ctx_t *ctx)
{
    cap_im_tg_ui_config_t ui = cap_im_tg_ui_config();
    if (ui.session_retention_days == 0) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "sessions_cleanup_disabled"));
    }
    char current[CLAW_SESSION_MGR_ID_SIZE] = {0};
    (void)cap_im_tg_current_session(current, sizeof(current));
    cJSON *candidates = cap_im_tg_cleanup_candidates(ui.session_retention_days, current);
    if (!candidates || cJSON_GetArraySize(candidates) == 0) {
        cJSON_Delete(candidates);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "sessions_cleanup_empty"));
    }
    if (ctx->confirmed) {
        int deleted = cap_im_tg_cleanup_execute(candidates, current);
        cJSON_Delete(candidates);
        char text[128];
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, "sessions_cleanup_done", deleted);
        return cap_im_tg_reply(ctx, text);
    }
    char *text = calloc(1, 1024);
    if (!text) { cJSON_Delete(candidates); return ESP_ERR_NO_MEM; }
    char title[96];
    cap_im_tg_fmt(title, sizeof(title), ctx->lang, "sessions_cleanup_title",
                  cJSON_GetArraySize(candidates));
    size_t used = (size_t)snprintf(text, 1024, "%s", title);
    cJSON *item;
    cJSON_ArrayForEach(item, candidates) {
        if (used + 100 >= 1024) break;
        const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(item, "title"));
        used += (size_t)snprintf(text + used, 1024 - used, "\n• %s",
                                 name && name[0] ? name
                                                 : cap_im_tg_tr(ctx->lang, "sessions_untitled"));
    }
    cJSON_Delete(candidates);
    esp_err_t err = cap_im_tg_sessions_confirm(ctx, "cleanup", text);
    free(text);
    return err;
}

static void cap_im_tg_dialog_send_sessions(const cap_im_tg_cmd_ctx_t *ctx, size_t page)
{
    cap_im_tg_dialog_sessions_render(ctx, page, NULL);
}

esp_err_t cap_im_tg_cmd_sessions(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *arg = cap_im_tg_trim(ctx->args);

    if (strcmp(arg, "pin") == 0) return cap_im_tg_sessions_pin(ctx, true);
    if (strcmp(arg, "unpin") == 0) return cap_im_tg_sessions_pin(ctx, false);
    if (strcmp(arg, "delete") == 0) return cap_im_tg_sessions_delete(ctx);
    if (strcmp(arg, "cleanup") == 0) return cap_im_tg_sessions_cleanup(ctx);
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
                      CLAW_SESSION_TITLE_SIZE - 1);
        cap_im_tg_pending_set(CAP_IM_TG_PENDING_RENAME);
        return cap_im_tg_reply(ctx, prompt);
    }
    if (!cap_im_tg_dialog_title_is_valid(title)) {
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, "rename_invalid",
                      CLAW_SESSION_TITLE_SIZE - 1);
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
    if (strcmp(verb, "pin") == 0 || strcmp(verb, "unpin") == 0 ||
            strcmp(verb, "del") == 0 || strcmp(verb, "clean") == 0) {
        cap_im_tg_cmd_ctx_t next = *ctx;
        next.args = strcmp(verb, "del") == 0 ? "delete"
                    : strcmp(verb, "clean") == 0 ? "cleanup"
                    : verb;
        (void)cap_im_tg_cmd_sessions(&next);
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
