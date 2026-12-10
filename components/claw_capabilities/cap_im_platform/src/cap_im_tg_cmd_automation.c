/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Draft confirmation for autonomously created automations, plus a compact
 * automation list shared by the scheduler commands.
 *
 * The Telegram preview never decides material fields from a text suffix: the
 * Automation Manager renders destination/schedule/limits/tools first and only
 * then an instruction excerpt. Confirmation carries the approval digest of the
 * exact normalized draft, and Cancel reports a discard failure instead of
 * pretending that the draft was removed.
 */
#include "cap_im_tg_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_automation.h"
#include "esp_log.h"

static const char *TAG = "cap_im_tg_auto";

#define CAP_IM_TG_AUTO_DRAFT_ID_MAX 40

static char *cap_im_tg_automation_text(cap_im_tg_lang_t lang, const char *body)
{
    const char *title = cap_im_tg_tr(lang, CAP_IM_TG_STR_AUTO_DRAFT_TITLE);
    const char *prompt = cap_im_tg_tr(lang, CAP_IM_TG_STR_AUTO_DRAFT_PROMPT);
    int needed = snprintf(NULL, 0, "%s\n\n%s\n\n%s", title, body ? body : "", prompt);

    if (needed < 0) {
        return NULL;
    }
    char *text = calloc(1, (size_t)needed + 1);

    if (!text) {
        return NULL;
    }
    snprintf(text, (size_t)needed + 1, "%s\n\n%s\n\n%s", title,
             body ? body : "", prompt);
    return text;
}

static bool cap_im_tg_automation_split_arg(const char *arg,
                                           char *draft_id,
                                           size_t draft_id_size,
                                           const char **extra)
{
    if (!arg || !arg[0] || !draft_id || draft_id_size == 0) {
        return false;
    }
    const char *separator = strrchr(arg, ':');
    size_t length = separator ? (size_t)(separator - arg) : strlen(arg);

    if (length == 0 || length >= draft_id_size) {
        return false;
    }
    memcpy(draft_id, arg, length);
    draft_id[length] = '\0';
    if (extra) {
        *extra = separator ? separator + 1 : "";
    }
    return true;
}

static bool cap_im_tg_automation_parse_offset(const char *text, size_t *out)
{
    size_t value = 0;

    if (!text || !text[0] || !out) {
        return false;
    }
    for (const char *cursor = text; *cursor; cursor++) {
        if (*cursor < '0' || *cursor > '9' ||
                value > (SIZE_MAX - 9) / 10) {
            return false;
        }
        value = value * 10 + (size_t)(*cursor - '0');
        if (value > CLAW_AUTOMATION_INSTRUCTION_MAX) {
            return false;
        }
    }
    *out = value;
    return true;
}

static char *cap_im_tg_automation_keyboard(const char *draft_id,
                                           const char *approval,
                                           bool more,
                                           size_t next_offset,
                                           bool first_page,
                                           cap_im_tg_lang_t lang)
{
    cJSON *keyboard = cap_im_tg_kb_new();
    char data[CAP_IM_TG_CALLBACK_DATA_MAX + 1];
    int written;

    if (!keyboard) {
        return NULL;
    }
    if (approval && approval[0]) {
        written = snprintf(data, sizeof(data), "auto:ok:%s:%s", draft_id, approval);
    } else {
        written = snprintf(data, sizeof(data), "auto:ok:%s", draft_id);
    }
    if (written < 0 || (size_t)written >= sizeof(data) ||
            cap_im_tg_kb_add(keyboard, cap_im_tg_tr(lang, CAP_IM_TG_STR_BTN_CONFIRM),
                             data) != ESP_OK) {
        cJSON_Delete(keyboard);
        return NULL;
    }
    written = snprintf(data, sizeof(data), "auto:no:%s", draft_id);
    if (written < 0 || (size_t)written >= sizeof(data) ||
            cap_im_tg_kb_add(keyboard, cap_im_tg_tr(lang, CAP_IM_TG_STR_BTN_CANCEL),
                             data) != ESP_OK) {
        cJSON_Delete(keyboard);
        return NULL;
    }
    if (more) {
        written = snprintf(data, sizeof(data), "auto:pg:%s:%u", draft_id,
                           (unsigned)next_offset);
        if (written < 0 || (size_t)written >= sizeof(data) ||
                cap_im_tg_kb_add(keyboard,
                                 cap_im_tg_tr(lang, first_page ?
                                              CAP_IM_TG_STR_AUTO_DRAFT_REVIEW :
                                              CAP_IM_TG_STR_BTN_NEXT),
                                 data) != ESP_OK) {
            cJSON_Delete(keyboard);
            return NULL;
        }
    }
    return cap_im_tg_kb_finish(keyboard);
}

static void cap_im_tg_automation_close_error(const cap_im_tg_cmd_ctx_t *ctx,
                                             esp_err_t err,
                                             bool load_error)
{
    char reply[256];

    if (err == ESP_ERR_TIMEOUT || err == ESP_ERR_NOT_FOUND) {
        (void)cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang,
                                                   CAP_IM_TG_STR_AUTO_CONFIRM_EXPIRED));
    } else if (err == ESP_ERR_INVALID_STATE || err == ESP_ERR_INVALID_RESPONSE ||
               err == ESP_ERR_INVALID_SIZE || err == ESP_ERR_INVALID_ARG) {
        (void)cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang,
                                                   CAP_IM_TG_STR_AUTO_CONFIRM_MISMATCH));
    } else if (load_error) {
        cap_im_tg_fmt(reply, sizeof(reply), ctx->lang,
                      CAP_IM_TG_STR_AUTO_DRAFT_LOAD_FAILED, esp_err_to_name(err));
        (void)cap_im_tg_ui_close(ctx, reply);
    } else {
        cap_im_tg_fmt(reply, sizeof(reply), ctx->lang,
                      CAP_IM_TG_STR_AUTO_CREATE_FAILED, esp_err_to_name(err));
        (void)cap_im_tg_ui_close(ctx, reply);
    }
}

static void cap_im_tg_automation_page(const cap_im_tg_cmd_ctx_t *ctx,
                                      const char *draft_id,
                                      size_t instruction_offset)
{
    char *body = calloc(1, CLAW_AUTOMATION_DRAFT_PAGE_MAX);

    if (!body) {
        cap_im_tg_automation_close_error(ctx, ESP_ERR_NO_MEM, true);
        return;
    }
    claw_automation_draft_preview_t page;
    esp_err_t err = claw_automation_draft_page(draft_id, ctx->chat_id,
                                               instruction_offset, body,
                                               CLAW_AUTOMATION_DRAFT_PAGE_MAX,
                                               &page);

    if (err != ESP_OK) {
        free(body);
        cap_im_tg_automation_close_error(ctx, err, true);
        return;
    }
    char *text = cap_im_tg_automation_text(ctx->lang, body);

    free(body);
    if (!text) {
        cap_im_tg_automation_close_error(ctx, ESP_ERR_NO_MEM, true);
        return;
    }
    char *markup = cap_im_tg_automation_keyboard(draft_id, page.approval,
                                                 page.next_offset != 0,
                                                 page.next_offset, false,
                                                 ctx->lang);

    if (!markup) {
        free(text);
        cap_im_tg_automation_close_error(ctx, ESP_ERR_NO_MEM, true);
        return;
    }
    err = cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_CONFIRM, text, markup);
    free(text);
    free(markup);
    if (err != ESP_OK) {
        cap_im_tg_automation_close_error(ctx, err, true);
    }
}

esp_err_t cap_im_tg_send_automation_draft(const char *chat_id,
                                          const char *draft_id,
                                          const char *summary)
{
    char *markup = NULL;
    char *body = NULL;
    char *text = NULL;
    esp_err_t err;

    (void)summary; /* Render from the stored draft so the digest is bound too. */
    if (!chat_id || !draft_id || !draft_id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    cap_im_tg_lang_t lang = cap_im_tg_lang_resolve(NULL);

    body = calloc(1, CLAW_AUTOMATION_DRAFT_PREVIEW_MAX);
    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    claw_automation_draft_preview_t preview;
    err = claw_automation_draft_page(draft_id, chat_id, 0, body,
                                     CLAW_AUTOMATION_DRAFT_PREVIEW_MAX, &preview);
    if (err != ESP_OK) {
        char reply[256];

        cap_im_tg_fmt(reply, sizeof(reply), lang,
                      CAP_IM_TG_STR_AUTO_DRAFT_LOAD_FAILED, esp_err_to_name(err));
        (void)cap_im_tg_send_text(chat_id, reply);
        free(body);
        return err;
    }
    text = cap_im_tg_automation_text(lang, body);
    free(body);
    if (!text) {
        return ESP_ERR_NO_MEM;
    }
    markup = cap_im_tg_automation_keyboard(draft_id, preview.approval,
                                          preview.next_offset != 0,
                                          preview.next_offset, true, lang);
    if (!markup) {
        free(text);
        return ESP_ERR_NO_MEM;
    }
    cap_im_tg_cmd_ctx_t ctx = {
        .chat_id = chat_id,
        .user_id = cap_im_tg_admin_id(),
        .message_id = "",
        .command = "automation_draft",
        .args = "",
        .lang = lang,
        .from_callback = false,
    };
    err = cap_im_tg_ui_open(&ctx, CAP_IM_TG_UI_CONFIRM, text, markup);

    free(text);
    free(markup);
    return err;
}

void cap_im_tg_cmd_automation_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                       const char *verb,
                                       const char *arg)
{
    char draft_id[CAP_IM_TG_AUTO_DRAFT_ID_MAX];
    char reply[256];

    if (!ctx || !verb || !arg) {
        return;
    }
    if (strcmp(verb, "ok") == 0) {
        const char *approval = "";
        char id[CLAW_AUTOMATION_ID_LEN] = {0};
        esp_err_t err;

        if (!cap_im_tg_automation_split_arg(arg, draft_id, sizeof(draft_id),
                                            &approval) ||
                strlen(approval) != CLAW_AUTOMATION_DRAFT_APPROVAL_LEN - 1) {
            (void)cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang,
                                                       CAP_IM_TG_STR_AUTO_CONFIRM_MISMATCH));
            return;
        }
        err = claw_automation_confirm_draft_bound(draft_id, ctx->chat_id,
                                                  approval, id, sizeof(id));
        if (err == ESP_ERR_TIMEOUT || err == ESP_ERR_NOT_FOUND) {
            (void)cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang,
                                                       CAP_IM_TG_STR_AUTO_CONFIRM_EXPIRED));
            return;
        }
        if (err == ESP_ERR_INVALID_STATE || err == ESP_ERR_INVALID_RESPONSE ||
                err == ESP_ERR_INVALID_SIZE || err == ESP_ERR_INVALID_ARG) {
            (void)cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang,
                                                       CAP_IM_TG_STR_AUTO_CONFIRM_MISMATCH));
            return;
        }
        if (err != ESP_OK) {
            cap_im_tg_automation_close_error(ctx, err, false);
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
        esp_err_t err = claw_automation_discard_draft(arg, ctx->chat_id);

        if (err == ESP_OK) {
            (void)cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang,
                                                       CAP_IM_TG_STR_AUTO_CANCELLED));
        } else if (err == ESP_ERR_TIMEOUT || err == ESP_ERR_NOT_FOUND) {
            (void)cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang,
                                                       CAP_IM_TG_STR_AUTO_CONFIRM_EXPIRED));
        } else if (err == ESP_ERR_INVALID_STATE) {
            (void)cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang,
                                                       CAP_IM_TG_STR_AUTO_CONFIRM_MISMATCH));
        } else {
            cap_im_tg_fmt(reply, sizeof(reply), ctx->lang,
                          CAP_IM_TG_STR_AUTO_CANCEL_FAILED, esp_err_to_name(err));
            (void)cap_im_tg_ui_close(ctx, reply);
        }
        return;
    }
    if (strcmp(verb, "pg") == 0) {
        const char *offset_text = "";
        size_t offset = 0;

        if (!cap_im_tg_automation_split_arg(arg, draft_id, sizeof(draft_id),
                                            &offset_text) ||
                !cap_im_tg_automation_parse_offset(offset_text, &offset)) {
            cap_im_tg_automation_close_error(ctx, ESP_ERR_INVALID_STATE, false);
            return;
        }
        cap_im_tg_automation_page(ctx, draft_id, offset);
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
