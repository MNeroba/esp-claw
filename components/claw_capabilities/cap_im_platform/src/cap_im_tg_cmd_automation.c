/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Draft confirmation for autonomously created automations, plus a compact
 * automation list shared by the scheduler commands.
 */
#include "cap_im_tg_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_automation.h"
#include "esp_log.h"

static const char *TAG = "cap_im_tg_auto";

esp_err_t cap_im_tg_send_automation_draft(const char *chat_id,
                                          const char *draft_id,
                                          const char *summary)
{
    char text[768];
    cJSON *keyboard = NULL;
    char data[64];
    char *markup = NULL;

    if (!chat_id || !draft_id || !draft_id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    cap_im_tg_lang_t lang = cap_im_tg_lang_resolve(NULL);

    snprintf(text, sizeof(text), "%s\n\n%s\n\n%s",
             cap_im_tg_tr(lang, CAP_IM_TG_STR_AUTO_DRAFT_TITLE),
             summary && summary[0] ? summary : "",
             cap_im_tg_tr(lang, CAP_IM_TG_STR_AUTO_DRAFT_PROMPT));
    keyboard = cap_im_tg_kb_new();
    if (!keyboard) {
        return ESP_ERR_NO_MEM;
    }
    snprintf(data, sizeof(data), "auto:ok:%s", draft_id);
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(lang, CAP_IM_TG_STR_BTN_CONFIRM), data);
    snprintf(data, sizeof(data), "auto:no:%s", draft_id);
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(lang, CAP_IM_TG_STR_BTN_CANCEL), data);
    markup = cap_im_tg_kb_finish(keyboard);

    cap_im_tg_cmd_ctx_t ctx = {
        .chat_id = chat_id,
        .user_id = cap_im_tg_admin_id(),
        .message_id = "",
        .command = "automation_draft",
        .args = "",
        .lang = lang,
        .from_callback = false,
    };
    esp_err_t err = cap_im_tg_ui_open(&ctx, CAP_IM_TG_UI_CONFIRM, text, markup);

    free(markup);
    return err;
}

void cap_im_tg_cmd_automation_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                       const char *verb,
                                       const char *arg)
{
    char reply[256];

    if (!ctx || !verb || !arg) {
        return;
    }
    if (strcmp(verb, "ok") == 0) {
        char id[CLAW_AUTOMATION_ID_LEN] = {0};
        esp_err_t err = claw_automation_confirm_draft(arg, ctx->chat_id, id, sizeof(id));

        if (err != ESP_OK) {
            cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, CAP_IM_TG_STR_AUTO_CREATE_FAILED,
                          esp_err_to_name(err));
            (void)cap_im_tg_ui_close(ctx, reply);
            return;
        }
        cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, CAP_IM_TG_STR_AUTO_CREATED, id);
        size_t used = strlen(reply);

        if (used + 80 < sizeof(reply)) {
            snprintf(reply + used, sizeof(reply) - used, "\n%s",
                     cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_AUTO_CREATED_HINT));
        }
        (void)cap_im_tg_ui_close(ctx, reply);
        return;
    }
    if (strcmp(verb, "no") == 0) {
        (void)claw_automation_discard_draft(arg, ctx->chat_id);
        (void)cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_AUTO_CANCELLED));
        return;
    }
    ESP_LOGW(TAG, "unknown automation callback '%s'", verb);
}

esp_err_t cap_im_tg_cmd_automations(const cap_im_tg_cmd_ctx_t *ctx)
{
    char *json = NULL;
    char *text = calloc(1, 1600);
    cJSON *root = NULL;
    cJSON *item = NULL;
    size_t used = 0;
    int count = 0;

    if (!text) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = claw_automation_list_json(0, 30, NULL, &json);

    if (err != ESP_OK) {
        free(text);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_TASKS_FAILED));
    }
    root = cJSON_Parse(json);
    free(json);
    if (!cJSON_IsArray(root)) {
        cJSON_Delete(root);
        free(text);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_TASKS_FAILED));
    }
    cJSON_ArrayForEach(item, root) {
        if (count >= 12) {
            break;
        }
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(item, "id"));
        const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(item, "name"));
        const char *type = cJSON_GetStringValue(cJSON_GetObjectItem(item, "type"));
        bool enabled = cJSON_IsTrue(cJSON_GetObjectItem(item, "enabled"));
        bool paused = cJSON_IsTrue(cJSON_GetObjectItem(item, "paused"));
        char line[192];

        snprintf(line, sizeof(line), "\n• %s [%s%s] %s",
                 name ? name : id,
                 type ? type : "?",
                 paused ? "/paused" : (enabled ? "" : "/off"),
                 id ? id : "");
        if (used + strlen(line) + 8 < 1600) {
            snprintf(text + used, 1600 - used, "%s", line);
            used = strlen(text);
        }
        count++;
    }
    cJSON_Delete(root);
    if (count == 0) {
        free(text);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_AUTO_EMPTY));
    }
    char header[96];

    cap_im_tg_fmt(header, sizeof(header), ctx->lang, CAP_IM_TG_STR_AUTO_LIST_TITLE, count);
    char *final = calloc(1, 1600 + 96);

    if (!final) {
        free(text);
        return ESP_ERR_NO_MEM;
    }
    snprintf(final, 1600 + 96, "%s%s\n\n%s", header, text,
             cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_AUTO_CREATED_HINT));
    err = cap_im_tg_reply(ctx, final);
    free(final);
    free(text);
    return err;
}
