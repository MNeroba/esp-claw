/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Memory commands: /memory, /remember, /forget.
 *
 * Everything goes through the existing memory subsystem; ambiguous /forget
 * input never deletes anything without an explicit, expiring confirmation.
 */
#include "cap_im_tg_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_memory.h"
#include "esp_log.h"

static const char *TAG = "cap_im_tg_memory";

#define CAP_IM_TG_MEMORY_BUF      2048
#define CAP_IM_TG_MEMORY_ITEMS    12
#define CAP_IM_TG_MEMORY_LINE     160

static bool cap_im_tg_memory_contains(const char *haystack, const char *needle)
{
    size_t needle_len;

    if (!haystack || !needle || !needle[0]) {
        return false;
    }
    needle_len = strlen(needle);
    for (const char *cursor = haystack; *cursor; cursor++) {
        size_t i = 0;

        while (i < needle_len && cursor[i] &&
                tolower((unsigned char)cursor[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == needle_len) {
            return true;
        }
    }
    return false;
}

static esp_err_t cap_im_tg_memory_list_json(char **out_json)
{
    *out_json = NULL;
    return claw_memory_list(out_json);
}

esp_err_t cap_im_tg_cmd_memory(const cap_im_tg_cmd_ctx_t *ctx)
{
    char *json = NULL;
    esp_err_t err = cap_im_tg_memory_list_json(&json);
    cJSON *root;
    char *text;
    size_t used = 0;
    char line[CAP_IM_TG_MEMORY_LINE];
    int shown = 0;

    if (err != ESP_OK) {
        cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_MEMORY_FAILED, esp_err_to_name(err));
        return cap_im_tg_reply(ctx, line);
    }
    root = cJSON_Parse(json);
    free(json);
    if (!cJSON_IsArray(root)) {
        cJSON_Delete(root);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_MEMORY_UNAVAILABLE));
    }
    int total = cJSON_GetArraySize(root);

    if (total == 0) {
        cJSON_Delete(root);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_MEMORY_EMPTY));
    }
    text = calloc(1, CAP_IM_TG_MEMORY_BUF);
    if (!text) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    cap_im_tg_fmt(text, CAP_IM_TG_MEMORY_BUF, ctx->lang, CAP_IM_TG_STR_MEMORY_TITLE, total);
    used = strlen(text);

    cJSON *item = NULL;

    cJSON_ArrayForEach(item, root) {
        const char *content = cJSON_GetStringValue(cJSON_GetObjectItem(item, "content"));

        if (!content || !content[0] || shown >= CAP_IM_TG_MEMORY_ITEMS) {
            continue;
        }
        char snippet[CAP_IM_TG_MEMORY_LINE];

        snprintf(snippet, sizeof(snippet), "%s", content);
        cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_MEMORY_ITEM, snippet);
        if (used + strlen(line) + 8 >= CAP_IM_TG_MEMORY_BUF) {
            break;
        }
        snprintf(text + used, CAP_IM_TG_MEMORY_BUF - used, "\n%s", line);
        used = strlen(text);
        shown++;
    }
    cJSON_Delete(root);
    if (used + 120 < CAP_IM_TG_MEMORY_BUF) {
        snprintf(text + used, CAP_IM_TG_MEMORY_BUF - used, "\n\n%s",
                 cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_MEMORY_HINT));
    }
    err = cap_im_tg_reply(ctx, text);
    free(text);
    return err;
}

esp_err_t cap_im_tg_cmd_remember(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *value = cap_im_tg_trim(ctx->args);
    claw_memory_item_t item = {0};
    char text[512];
    esp_err_t err;

    if (!value[0]) {
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_REMEMBER_PROMPT,
                      (int)(sizeof(item.content) - 1));
        cap_im_tg_pending_set(CAP_IM_TG_PENDING_REMEMBER);
        return cap_im_tg_reply(ctx, text);
    }
    if (strlen(value) >= sizeof(item.content)) {
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_ERR_TOO_LONG,
                      (int)(sizeof(item.content) - 1));
        return cap_im_tg_reply(ctx, text);
    }
    strlcpy(item.content, value, sizeof(item.content));
    strlcpy(item.source, "telegram", sizeof(item.source));
    strlcpy(item.tags, "telegram", sizeof(item.tags));
    err = claw_memory_store(&item);
    if (err != ESP_OK) {
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_REMEMBER_FAILED, esp_err_to_name(err));
        return cap_im_tg_reply(ctx, text);
    }
    cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_REMEMBER_OK, value);
    return cap_im_tg_reply(ctx, text);
}

esp_err_t cap_im_tg_cmd_forget(const cap_im_tg_cmd_ctx_t *ctx)
{
    char *json = NULL;
    const char *needle = cap_im_tg_trim(ctx->args);
    char text[768];

    if (ctx->confirmed) {
        esp_err_t err = claw_memory_forget(needle);

        if (err != ESP_OK) {
            cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_FORGET_FAILED, esp_err_to_name(err));
            return cap_im_tg_ui_close(ctx, text);
        }
        return cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_FORGET_DONE));
    }

    if (!needle[0]) {
        cap_im_tg_pending_set(CAP_IM_TG_PENDING_FORGET);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_FORGET_PROMPT));
    }
    if (cap_im_tg_memory_list_json(&json) != ESP_OK) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_MEMORY_UNAVAILABLE));
    }
    cJSON *root = cJSON_Parse(json);
    cJSON *matches = cJSON_CreateArray();

    free(json);
    if (!cJSON_IsArray(root) || !matches) {
        cJSON_Delete(root);
        cJSON_Delete(matches);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_MEMORY_UNAVAILABLE));
    }
    cJSON *item = NULL;

    cJSON_ArrayForEach(item, root) {
        const char *content = cJSON_GetStringValue(cJSON_GetObjectItem(item, "content"));

        if (cap_im_tg_memory_contains(content, needle)) {
            cJSON_AddItemToArray(matches, cJSON_Duplicate(item, true));
        }
    }
    int count = cJSON_GetArraySize(matches);

    if (count == 0) {
        cJSON_Delete(root);
        cJSON_Delete(matches);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_FORGET_NONE));
    }
    cJSON *first = cJSON_GetArrayItem(matches, 0);
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(first, "id"));
    const char *content = cJSON_GetStringValue(cJSON_GetObjectItem(first, "content"));
    char token[16];
    char data[32];
    cJSON *keyboard = cap_im_tg_kb_new();

    if (!id || !keyboard ||
            cap_im_tg_confirm_create("forget", id, token, sizeof(token)) != ESP_OK) {
        cJSON_Delete(keyboard);
        cJSON_Delete(root);
        cJSON_Delete(matches);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_GENERIC));
    }
    snprintf(data, sizeof(data), "cfm:%s", token);
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_BTN_CONFIRM), data);
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_BTN_CANCEL), "dlg:cancel");
    char *markup = cap_im_tg_kb_finish(keyboard);

    cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_FORGET_FOUND,
                  content ? content : "");
    esp_err_t err = cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_CONFIRM, text, markup);

    free(markup);
    cJSON_Delete(root);
    cJSON_Delete(matches);
    return err;
}

void cap_im_tg_cmd_memory_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                   const char *verb,
                                   const char *arg)
{
    (void)arg;
    if (!ctx || !verb) {
        return;
    }
    if (strcmp(verb, "list") == 0) {
        (void)cap_im_tg_cmd_memory(ctx);
        return;
    }
    ESP_LOGW(TAG, "unknown memory callback '%s'", verb);
}
