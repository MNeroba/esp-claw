/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Core Telegram commands: /start, /help, /status, /language, /settings.
 */
#include "cap_im_tg_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_agent_mgr.h"
#include "claw_core.h"
#include "claw_session_mgr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"

static const char *TAG = "cap_im_tg_core";

#define CAP_IM_TG_HELP_BUF_SIZE  6144
#define CAP_IM_TG_TEXT_BUF_SIZE  1024

static void cap_im_tg_format_uptime(char *buf, size_t size)
{
    cap_im_tg_format_duration(esp_timer_get_time() / 1000000LL, buf, size);
}

static void cap_im_tg_current_alias(char *buf, size_t size)
{
    claw_session_mgr_alias_map_t map = {0};

    if (!buf || size == 0) {
        return;
    }
    buf[0] = '\0';
    if (claw_session_mgr_list_chat_sessions(0, "telegram", cap_im_tg_admin_id(), &map) == ESP_OK) {
        strlcpy(buf, map.current_alias, size);
    }
}

static const char *cap_im_tg_model_name(char *buf, size_t size)
{
    claw_core_handle_t core = claw_agent_mgr_get_root_core();
    claw_core_diagnostics_t diag = {0};

    if (!buf || size == 0) {
        return "";
    }
    buf[0] = '\0';
    if (core && claw_core_get_diagnostics(core, &diag) == ESP_OK && diag.model[0]) {
        strlcpy(buf, diag.model, size);
    }
    return buf;
}

static void cap_im_tg_append(char *buf, size_t size, size_t *used, const char *text)
{
    int written;

    if (!buf || !used || *used >= size - 1 || !text) {
        return;
    }
    written = snprintf(buf + *used, size - *used, "%s", text);
    if (written > 0) {
        *used += (size_t)written < size - *used ? (size_t)written : size - *used - 1;
    }
}

esp_err_t cap_im_tg_cmd_start(const cap_im_tg_cmd_ctx_t *ctx)
{
    char alias[CLAW_SESSION_MGR_ALIAS_MAX + 1];
    char model[CLAW_CORE_MODEL_NAME_SIZE];
    char uptime[32];
    char *text = calloc(1, CAP_IM_TG_TEXT_BUF_SIZE);
    esp_err_t err;

    if (!ctx || !text) {
        free(text);
        return ESP_ERR_NO_MEM;
    }
    cap_im_tg_current_alias(alias, sizeof(alias));
    cap_im_tg_format_uptime(uptime, sizeof(uptime));
    cap_im_tg_fmt(text,
                  CAP_IM_TG_TEXT_BUF_SIZE,
                  ctx->lang,
                  CAP_IM_TG_STR_START_BODY,
                  alias[0] ? alias : "-",
                  cap_im_tg_model_name(model, sizeof(model))[0] ? model
                  : cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_MODEL_UNKNOWN),
                  uptime);
    size_t used = strlen(text);

    cap_im_tg_append(text, CAP_IM_TG_TEXT_BUF_SIZE, &used,
                     cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_START_CAPABILITIES));
    cap_im_tg_append(text, CAP_IM_TG_TEXT_BUF_SIZE, &used,
                     cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_START_HELP_HINT));
    err = cap_im_tg_reply(ctx, text);
    free(text);
    return err;
}

esp_err_t cap_im_tg_cmd_help(const cap_im_tg_cmd_ctx_t *ctx)
{
    char *text = calloc(1, CAP_IM_TG_HELP_BUF_SIZE);
    char usage[512];
    size_t used = 0;
    const char *filter = cap_im_tg_trim(ctx->args);
    bool any = false;
    esp_err_t err;

    if (!text) {
        return ESP_ERR_NO_MEM;
    }

    for (int category = 0; category < (int)CAP_IM_TG_CMD_CAT_COUNT; category++) {
        bool header_added = false;
        const char *category_name = cap_im_tg_category_name((cap_im_tg_cmd_category_t)category,
                                                            ctx->lang);

        if (filter[0] && strcasecmp(filter, "all") != 0 &&
                strcasecmp(filter, category_name) != 0) {
            /* Also accept the English category name in either language. */
            const char *english = cap_im_tg_category_name((cap_im_tg_cmd_category_t)category,
                                                          CAP_IM_TG_LANG_EN);

            if (strcasecmp(filter, english) != 0) {
                continue;
            }
        }
        for (size_t i = 0; i < cap_im_tg_command_count(); i++) {
            const cap_im_tg_command_t *cmd = cap_im_tg_command_at(i);
            char line[192];
            const char *hint;
            bool available;

            if (!cmd || cmd->category != (cap_im_tg_cmd_category_t)category) {
                continue;
            }
            available = cap_im_tg_command_available(cmd);
            hint = cap_im_tg_command_args_hint(cmd, ctx->lang);
            if (!header_added) {
                char header[96];

                snprintf(header, sizeof(header), "\n%s:\n", category_name);
                cap_im_tg_append(text, CAP_IM_TG_HELP_BUF_SIZE, &used, header);
                header_added = true;
            }
            snprintf(line, sizeof(line), "/%s%s%s — %s%s\n",
                     cmd->id,
                     hint && hint[0] ? " " : "",
                     hint ? hint : "",
                     cap_im_tg_command_description(cmd, ctx->lang),
                     available ? "" : cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_HELP_UNAVAILABLE));
            cap_im_tg_append(text, CAP_IM_TG_HELP_BUF_SIZE, &used, line);
            any = true;
        }
    }

    if (!any) {
        cap_im_tg_fmt(usage, sizeof(usage), ctx->lang, CAP_IM_TG_STR_HELP_USAGE,
                      "core, dialog, llm, memory, skills, scheduler, files, system");
        free(text);
        return cap_im_tg_reply(ctx, usage);
    }

    char *document = calloc(1, CAP_IM_TG_HELP_BUF_SIZE + 256);

    if (!document) {
        free(text);
        return ESP_ERR_NO_MEM;
    }
    snprintf(document, CAP_IM_TG_HELP_BUF_SIZE + 256,
             "%s\n\n%s\n%s\n\n%s",
             cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_HELP_EXAMPLES_TITLE),
             cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_HELP_EXAMPLE_NEW),
             cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_HELP_EXAMPLE_REMIND),
             cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_HELP_FOOTER));
    /* Replace the placeholder block with the generated command list. */
    size_t needed = strlen(text) + strlen(document) + 64;
    char *full = calloc(1, needed);

    if (!full) {
        free(text);
        free(document);
        return ESP_ERR_NO_MEM;
    }
    snprintf(full, needed, "%s\n%s\n%s",
             cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_HELP_TITLE),
             text,
             document);
    free(document);
    free(text);
    err = cap_im_tg_reply(ctx, full);
    free(full);
    return err;
}

esp_err_t cap_im_tg_cmd_status(const cap_im_tg_cmd_ctx_t *ctx)
{
    char alias[CLAW_SESSION_MGR_ALIAS_MAX + 1] = {0};
    char model[CLAW_CORE_MODEL_NAME_SIZE] = {0};
    char uptime[32];
    char ram_free[24];
    char ram_total[24];
    char psram_free[24];
    char psram_total[24];
    char *text = calloc(1, CAP_IM_TG_TEXT_BUF_SIZE);
    claw_core_handle_t core = claw_agent_mgr_get_root_core();
    claw_core_diagnostics_t diag = {0};
    claw_core_agent_loop_phase_t phase = CLAW_CORE_AGENT_LOOP_PHASE_IDLE;
    size_t used = 0;
    esp_err_t err;

    if (!ctx || !text) {
        free(text);
        return ESP_ERR_NO_MEM;
    }
    if (core) {
        (void)claw_core_get_diagnostics(core, &diag);
        phase = claw_core_get_agent_loop_phase(core);
    }
    cap_im_tg_current_alias(alias, sizeof(alias));
    cap_im_tg_model_name(model, sizeof(model));
    cap_im_tg_format_uptime(uptime, sizeof(uptime));
    cap_im_tg_format_bytes(heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                           ram_free, sizeof(ram_free));
    cap_im_tg_format_bytes(heap_caps_get_total_size(MALLOC_CAP_INTERNAL),
                           ram_total, sizeof(ram_total));
    cap_im_tg_format_bytes(heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                           psram_free, sizeof(psram_free));
    cap_im_tg_format_bytes(heap_caps_get_total_size(MALLOC_CAP_SPIRAM),
                           psram_total, sizeof(psram_total));

    cap_im_tg_append(text, CAP_IM_TG_TEXT_BUF_SIZE, &used,
                     cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_STATUS_TITLE));
    cap_im_tg_append(text, CAP_IM_TG_TEXT_BUF_SIZE, &used, "\n");

    char line[320];

    if (phase == CLAW_CORE_AGENT_LOOP_PHASE_IDLE) {
        snprintf(line, sizeof(line), "\n%s",
                 cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_STATUS_AGENT_IDLE));
    } else {
        const char *stage = "working";

        switch (phase) {
        case CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_LLM_HTTP:
        case CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP:
            stage = "LLM";
            break;
        case CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL:
            stage = diag.current_tool[0] ? diag.current_tool : "tool";
            break;
        case CLAW_CORE_AGENT_LOOP_PHASE_FINALIZING:
            stage = "finalizing";
            break;
        default:
            stage = "context";
            break;
        }
        cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_STATUS_AGENT_BUSY, stage);
        char prefixed[360];

        snprintf(prefixed, sizeof(prefixed), "\n%s", line);
        strlcpy(line, prefixed, sizeof(line));
    }
    cap_im_tg_append(text, CAP_IM_TG_TEXT_BUF_SIZE, &used, line);

    snprintf(line, sizeof(line), "\n");
    cap_im_tg_append(text, CAP_IM_TG_TEXT_BUF_SIZE, &used, line);
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_STATUS_SESSION, alias[0] ? alias : "-");
    cap_im_tg_append(text, CAP_IM_TG_TEXT_BUF_SIZE, &used, "\n");
    cap_im_tg_append(text, CAP_IM_TG_TEXT_BUF_SIZE, &used, line);
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_STATUS_MODEL,
                  model[0] ? model : cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_MODEL_UNKNOWN));
    cap_im_tg_append(text, CAP_IM_TG_TEXT_BUF_SIZE, &used, "\n");
    cap_im_tg_append(text, CAP_IM_TG_TEXT_BUF_SIZE, &used, line);
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_STATUS_UPTIME, uptime);
    cap_im_tg_append(text, CAP_IM_TG_TEXT_BUF_SIZE, &used, "\n");
    cap_im_tg_append(text, CAP_IM_TG_TEXT_BUF_SIZE, &used, line);
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_STATUS_RAM, ram_free, ram_total);
    cap_im_tg_append(text, CAP_IM_TG_TEXT_BUF_SIZE, &used, "\n");
    cap_im_tg_append(text, CAP_IM_TG_TEXT_BUF_SIZE, &used, line);
    if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0) {
        cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_STATUS_PSRAM, psram_free, psram_total);
        cap_im_tg_append(text, CAP_IM_TG_TEXT_BUF_SIZE, &used, "\n");
        cap_im_tg_append(text, CAP_IM_TG_TEXT_BUF_SIZE, &used, line);
    }
    if (core) {
        snprintf(line, sizeof(line), "\n%s: %llu",
                 cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_STATUS_TOOLS),
                 (unsigned long long)diag.tool_calls);
        cap_im_tg_append(text, CAP_IM_TG_TEXT_BUF_SIZE, &used, line);
    }
    err = cap_im_tg_reply(ctx, text);
    free(text);
    return err;
}

static void cap_im_tg_language_keyboard(char **out)
{
    cJSON *keyboard = cap_im_tg_kb_new();
    cap_im_tg_lang_t lang = cap_im_tg_lang_current();

    *out = NULL;
    if (!keyboard) {
        return;
    }
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(lang, CAP_IM_TG_STR_LANGUAGE_AUTO), "cfg:lang:auto");
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(lang, CAP_IM_TG_STR_LANGUAGE_RU), "cfg:lang:ru");
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(lang, CAP_IM_TG_STR_LANGUAGE_EN), "cfg:lang:en");
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(lang, CAP_IM_TG_STR_BTN_CLOSE), "dlg:close");
    *out = cap_im_tg_kb_finish(keyboard);
}

static const char *cap_im_tg_language_label(cap_im_tg_language_t language,
                                            cap_im_tg_lang_t lang)
{
    switch (language) {
    case CAP_IM_TG_LANGUAGE_RU:
        return cap_im_tg_tr(lang, CAP_IM_TG_STR_LANGUAGE_RU);
    case CAP_IM_TG_LANGUAGE_EN:
        return cap_im_tg_tr(lang, CAP_IM_TG_STR_LANGUAGE_EN);
    default:
        return cap_im_tg_tr(lang, CAP_IM_TG_STR_LANGUAGE_AUTO);
    }
}

static esp_err_t cap_im_tg_language_menu(const cap_im_tg_cmd_ctx_t *ctx,
                                         cap_im_tg_lang_t lang)
{
    cap_im_tg_ui_config_t config = cap_im_tg_ui_config();
    char text[512];
    char *keyboard = NULL;
    size_t used;

    cap_im_tg_fmt(text, sizeof(text), lang, CAP_IM_TG_STR_LANGUAGE_TITLE,
                  cap_im_tg_language_label(config.language, lang));
    used = strlen(text);
    snprintf(text + used, sizeof(text) - used, "\n%s",
             cap_im_tg_tr(lang, CAP_IM_TG_STR_LANGUAGE_NOTE));
    cap_im_tg_language_keyboard(&keyboard);
    esp_err_t err = cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_MENU, text, keyboard);

    free(keyboard);
    return err;
}

esp_err_t cap_im_tg_cmd_language(const cap_im_tg_cmd_ctx_t *ctx)
{
    cap_im_tg_ui_config_t config = cap_im_tg_ui_config();
    const char *arg = cap_im_tg_trim(ctx->args);

    if (!arg[0]) {
        return cap_im_tg_language_menu(ctx, ctx->lang);
    }
    if (strcmp(arg, "auto") == 0) {
        config.language = CAP_IM_TG_LANGUAGE_AUTO;
    } else if (strcmp(arg, "ru") == 0) {
        config.language = CAP_IM_TG_LANGUAGE_RU;
    } else if (strcmp(arg, "en") == 0) {
        config.language = CAP_IM_TG_LANGUAGE_EN;
    } else {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_LANGUAGE_USAGE));
    }
    esp_err_t err = cap_im_tg_ui_config_save(&config);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "language persist failed: %s", esp_err_to_name(err));
    }
    /* The menu is re-rendered in the newly selected language immediately. */
    return cap_im_tg_language_menu(ctx, cap_im_tg_lang_resolve(NULL));
}

static void cap_im_tg_settings_keyboard(bool live_progress,
                                        bool notifications,
                                        bool quick_actions,
                                        char **out)
{
    cJSON *keyboard = cap_im_tg_kb_new();

    *out = NULL;
    if (!keyboard) {
        return;
    }
    cJSON *row = cJSON_CreateArray();

    if (row) {
        cJSON_AddItemToArray(keyboard, row);
        cJSON *button = cJSON_CreateObject();

        if (button) {
            char label[64];

            snprintf(label, sizeof(label), "%s: %s",
                     cap_im_tg_tr(cap_im_tg_lang_current(), CAP_IM_TG_STR_BTN_LANGUAGE),
                     cap_im_tg_tr(cap_im_tg_lang_current(), CAP_IM_TG_STR_LANGUAGE_AUTO));
            cJSON_AddStringToObject(button, "text", label);
            cJSON_AddStringToObject(button, "callback_data", "cfg:lang:auto");
            cJSON_AddItemToArray(row, button);
        }
    }
    (void)cap_im_tg_kb_add(keyboard,
                           live_progress ? "◼ Live progress" : "◻ Live progress",
                           live_progress ? "cfg:lp:0" : "cfg:lp:1");
    (void)cap_im_tg_kb_add(keyboard,
                           notifications ? "◼ Notifications" : "◻ Notifications",
                           notifications ? "cfg:nt:0" : "cfg:nt:1");
    {
        char quick_label[80];
        snprintf(quick_label, sizeof(quick_label), "%s: %s",
                 cap_im_tg_tr(cap_im_tg_lang_current(), CAP_IM_TG_STR_SETTINGS_QUICK_ACTIONS),
                 cap_im_tg_tr(cap_im_tg_lang_current(),
                              quick_actions ? CAP_IM_TG_STR_SETTINGS_ON : CAP_IM_TG_STR_SETTINGS_OFF));
        (void)cap_im_tg_kb_add(keyboard, quick_label,
                               quick_actions ? "cfg:qa:0" : "cfg:qa:1");
    }
    (void)cap_im_tg_kb_add(keyboard,
                           cap_im_tg_tr(cap_im_tg_lang_current(), CAP_IM_TG_STR_BTN_REFRESH),
                           "cfg:menu:refresh");
    (void)cap_im_tg_kb_add(keyboard,
                           cap_im_tg_tr(cap_im_tg_lang_current(), CAP_IM_TG_STR_BTN_SESSIONS),
                           "dlg:list");
    (void)cap_im_tg_kb_add(keyboard,
                           cap_im_tg_tr(cap_im_tg_lang_current(), CAP_IM_TG_STR_BTN_CLOSE),
                           "dlg:close");
    *out = cap_im_tg_kb_finish(keyboard);
}

esp_err_t cap_im_tg_cmd_settings(const cap_im_tg_cmd_ctx_t *ctx)
{
    cap_im_tg_ui_config_t config = cap_im_tg_ui_config();
    char text[1024];
    char age[32];
    char last[96];
    size_t used = 0;
    char *keyboard = NULL;
    cJSON *status = cap_im_tg_build_menu_status_json();
    const char *state = "pending";
    int commands = 0;
    double last_success = 0;

    if (status) {
        cJSON *state_json = cJSON_GetObjectItem(status, "state");
        cJSON *commands_json = cJSON_GetObjectItem(status, "commands");
        cJSON *last_json = cJSON_GetObjectItem(status, "last_success_ms");

        if (cJSON_IsString(state_json)) {
            state = state_json->valuestring;
        }
        if (cJSON_IsNumber(commands_json)) {
            commands = (int)commands_json->valuedouble;
        }
        if (cJSON_IsNumber(last_json)) {
            last_success = last_json->valuedouble;
        }
    }

    snprintf(text, sizeof(text), "%s", cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SETTINGS_TITLE));
    used = strlen(text);
    char line[192];

    snprintf(line, sizeof(line), "\n%s: %s",
             cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SETTINGS_LANGUAGE),
             cap_im_tg_language_label(config.language, ctx->lang));
    cap_im_tg_append(text, sizeof(text), &used, line);
    snprintf(line, sizeof(line), "\n%s: %s",
             cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SETTINGS_PROGRESS),
             cap_im_tg_tr(ctx->lang, config.live_progress ? CAP_IM_TG_STR_SETTINGS_ON : CAP_IM_TG_STR_SETTINGS_OFF));
    cap_im_tg_append(text, sizeof(text), &used, line);
    snprintf(line, sizeof(line), "\n%s: %s",
             cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SETTINGS_NOTIFICATIONS),
             cap_im_tg_tr(ctx->lang, config.notifications ? CAP_IM_TG_STR_SETTINGS_ON : CAP_IM_TG_STR_SETTINGS_OFF));
    cap_im_tg_append(text, sizeof(text), &used, line);
    snprintf(line, sizeof(line), "\n%s: %s",
             cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SETTINGS_QUICK_ACTIONS),
             cap_im_tg_tr(ctx->lang, config.quick_actions ? CAP_IM_TG_STR_SETTINGS_ON : CAP_IM_TG_STR_SETTINGS_OFF));
    cap_im_tg_append(text, sizeof(text), &used, line);

    const char *state_label = cap_im_tg_tr(ctx->lang,
                                           strcmp(state, "ok") == 0 ? CAP_IM_TG_STR_MENU_STATE_OK
                                           : strcmp(state, "failed") == 0 ? CAP_IM_TG_STR_MENU_STATE_FAILED
                                           : strcmp(state, "disabled") == 0 ? CAP_IM_TG_STR_MENU_STATE_DISABLED
                                           : CAP_IM_TG_STR_MENU_STATE_PENDING);
    snprintf(line, sizeof(line), "\n%s: %s (%d)",
             cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SETTINGS_MENU),
             state_label,
             commands);
    cap_im_tg_append(text, sizeof(text), &used, line);
    if (last_success > 0) {
        double age_ms = (double)(esp_timer_get_time() / 1000LL) - last_success;

        if (age_ms < 0) {
            age_ms = 0;
        }
        cap_im_tg_format_duration((int64_t)(age_ms / 1000.0), age, sizeof(age));
        cap_im_tg_fmt(last, sizeof(last), ctx->lang, CAP_IM_TG_STR_MENU_AGO, age);
        snprintf(line, sizeof(line), "\n%s", last);
        cap_im_tg_append(text, sizeof(text), &used, line);
    }
    cJSON_Delete(status);

    cap_im_tg_settings_keyboard(config.live_progress, config.notifications,
                                config.quick_actions, &keyboard);
    esp_err_t err = cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_MENU, text, keyboard);

    free(keyboard);
    return err;
}
