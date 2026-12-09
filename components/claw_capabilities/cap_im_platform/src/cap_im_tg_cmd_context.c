/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Context commands: /summarize, /export, /pin and /compact.
 *
 * Summarization is the only one that needs the model: it asks the existing
 * agent loop for a summary. Export, pin and compaction are deterministic and
 * local. Compaction stores a summary marker and never rewrites the history.
 */
#include "cap_im_tg_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "claw_memory.h"
#include "claw_session_mgr.h"
#include "esp_log.h"

static const char *TAG = "cap_im_tg_ctx";

#define CAP_IM_TG_EXPORT_MAX       (240 * 1024)
#define CAP_IM_TG_EXPORT_MESSAGES  50
#define CAP_IM_TG_PIN_MAX          250
#define CAP_IM_TG_PIN_LINES        8
#define CAP_IM_TG_PIN_BUF          1600
#define CAP_IM_TG_COMPACT_KEEP_DEF 10

static const char *cap_im_tg_summary_prompt =
    "Summarize our conversation so far as a compact bullet list. "
    "Include decisions, durable facts and open questions. "
    "Do not call any tools and do not repeat the whole dialog.";

esp_err_t cap_im_tg_cmd_summarize(const cap_im_tg_cmd_ctx_t *ctx)
{
    cap_im_tg_progress_begin(ctx->chat_id);
    if (cap_im_tg_publish_text(ctx->chat_id, ctx->user_id, ctx->message_id,
                               cap_im_tg_summary_prompt) != ESP_OK) {
        cap_im_tg_progress_finish(ctx->chat_id, true, true);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SUMMARIZE_FAILED));
    }
    return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SUMMARIZE_STARTED));
}

static void cap_im_tg_export_sanitize(const char *alias, char *out, size_t size)
{
    size_t used = 0;

    for (const char *cursor = alias; cursor && *cursor && used + 1 < size; cursor++) {
        char ch = *cursor;

        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                (ch >= '0' && ch <= '9') || ch == '-' || ch == '_') {
            out[used++] = ch;
        }
    }
    out[used] = '\0';
    if (used == 0) {
        strlcpy(out, "session", size);
    }
}

static esp_err_t cap_im_tg_export_json(const cap_im_tg_cmd_ctx_t *ctx,
                                       const char *session_id,
                                       const char *alias)
{
    char *json = NULL;
    char filename[96];
    char safe_alias[48];
    char caption[128];
    esp_err_t err = claw_memory_load_session_history_json(session_id, &json);

    if (err != ESP_OK || !json || !json[0] || strcmp(json, "[]") == 0) {
        free(json);
        return cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_EXPORT_EMPTY));
    }
    if (strlen(json) > CAP_IM_TG_EXPORT_MAX) {
        free(json);
        return cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_EXPORT_TOO_LARGE));
    }
    cap_im_tg_export_sanitize(alias, safe_alias, sizeof(safe_alias));
    snprintf(filename, sizeof(filename), "dialog-%s.json", safe_alias);
    cap_im_tg_fmt(caption, sizeof(caption), ctx->lang, CAP_IM_TG_STR_EXPORT_CAPTION, "JSON");
    err = cap_im_tg_api_send_text_document(ctx->chat_id, filename, json, caption);
    free(json);
    if (err != ESP_OK) {
        return cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_EXPORT_FAILED));
    }
    return cap_im_tg_ui_close(ctx, NULL);
}

static size_t cap_im_tg_export_add_size(size_t current, size_t extra)
{
    return extra >= CAP_IM_TG_EXPORT_MAX - current ? CAP_IM_TG_EXPORT_MAX : current + extra;
}

static esp_err_t cap_im_tg_export_markdown(const cap_im_tg_cmd_ctx_t *ctx,
                                           const char *session_id,
                                           const char *alias)
{
    cJSON *page = NULL;
    esp_err_t err = claw_memory_read_session_messages(session_id,
                                                      0,
                                                      CAP_IM_TG_EXPORT_MESSAGES,
                                                      &page);

    if (err != ESP_OK || !page) {
        cJSON_Delete(page);
        return cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_EXPORT_EMPTY));
    }
    cJSON *messages = cJSON_GetObjectItem(page, "messages");
    int total = cJSON_IsArray(messages) ? cJSON_GetArraySize(messages) : 0;

    if (total == 0) {
        cJSON_Delete(page);
        return cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_EXPORT_EMPTY));
    }
    char header[512];
    char stamp[32];

    cap_im_tg_format_clock((int64_t)time(NULL), stamp, sizeof(stamp));
    char line_session[160];
    char line_date[96];
    char line_count[64];

    cap_im_tg_fmt(line_session, sizeof(line_session), ctx->lang, CAP_IM_TG_STR_EXPORT_DOC_SESSION, alias);
    cap_im_tg_fmt(line_date, sizeof(line_date), ctx->lang, CAP_IM_TG_STR_EXPORT_DOC_DATE, stamp);
    cap_im_tg_fmt(line_count, sizeof(line_count), ctx->lang, CAP_IM_TG_STR_EXPORT_DOC_MESSAGES, total);
    snprintf(header, sizeof(header), "%s\n\n%s\n%s\n%s\n",
             cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_EXPORT_DOC_TITLE),
             line_session, line_date, line_count);
    size_t used = strlen(header);
    cJSON *item = NULL;
    size_t capacity = used + 1;

    /* Count bytes in the already-loaded page. Keep the existing hard limit and
     * truncation behavior, but do not reserve 240 KiB for a small document. */
    cJSON_ArrayForEach(item, messages) {
        const char *role = cJSON_GetStringValue(cJSON_GetObjectItem(item, "role"));
        const char *content = cJSON_GetStringValue(cJSON_GetObjectItem(item, "text"));
        const char *title = cap_im_tg_tr(ctx->lang,
                                         (role && strcmp(role, "user") == 0) ?
                                         CAP_IM_TG_STR_EXPORT_ROLE_USER : CAP_IM_TG_STR_EXPORT_ROLE_AGENT);

        if (!content) {
            continue;
        }
        capacity = cap_im_tg_export_add_size(capacity, sizeof("\n## \n\n\n") - 1);
        capacity = cap_im_tg_export_add_size(capacity, strlen(title));
        capacity = cap_im_tg_export_add_size(capacity, strlen(content));
        if (capacity == CAP_IM_TG_EXPORT_MAX) {
            break;
        }
    }
    char *text = malloc(capacity);

    if (!text) {
        cJSON_Delete(page);
        return ESP_ERR_NO_MEM;
    }
    memcpy(text, header, used + 1);

    cJSON_ArrayForEach(item, messages) {
        const char *role = cJSON_GetStringValue(cJSON_GetObjectItem(item, "role"));
        const char *content = cJSON_GetStringValue(cJSON_GetObjectItem(item, "text"));
        const char *title = cap_im_tg_tr(ctx->lang,
                                         (role && strcmp(role, "user") == 0) ?
                                         CAP_IM_TG_STR_EXPORT_ROLE_USER : CAP_IM_TG_STR_EXPORT_ROLE_AGENT);
        int written;

        if (!content) {
            continue;
        }
        written = snprintf(text + used, capacity - used,
                           "\n## %s\n\n%s\n", title, content);
        if (written <= 0 || (size_t)written >= capacity - used) {
            break;
        }
        used += (size_t)written;
    }
    cJSON_Delete(page);
    char safe_alias[48];
    char filename[96];
    char caption[128];

    cap_im_tg_export_sanitize(alias, safe_alias, sizeof(safe_alias));
    snprintf(filename, sizeof(filename), "dialog-%s.md", safe_alias);
    cap_im_tg_fmt(caption, sizeof(caption), ctx->lang, CAP_IM_TG_STR_EXPORT_CAPTION, "Markdown");
    err = cap_im_tg_api_send_text_document(ctx->chat_id, filename, text, caption);
    free(text);
    if (err != ESP_OK) {
        return cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_EXPORT_FAILED));
    }
    return cap_im_tg_ui_close(ctx, NULL);
}

static esp_err_t cap_im_tg_export_run(const cap_im_tg_cmd_ctx_t *ctx, bool json_format)
{
    char session_id[CLAW_SESSION_MGR_ID_SIZE];
    claw_session_mgr_alias_map_t map = {0};
    char alias[CLAW_SESSION_MGR_ALIAS_MAX + 1] = "session";
    esp_err_t err = cap_im_tg_current_session(session_id, sizeof(session_id));

    if (err != ESP_OK) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_NO_SESSION));
    }
    if (claw_session_mgr_list_chat_sessions(0, "telegram", cap_im_tg_admin_id(), &map) == ESP_OK) {
        strlcpy(alias, map.current_alias, sizeof(alias));
    }
    if (json_format) {
        return cap_im_tg_export_json(ctx, session_id, alias);
    }
    return cap_im_tg_export_markdown(ctx, session_id, alias);
}

esp_err_t cap_im_tg_cmd_export(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *arg = cap_im_tg_trim(ctx->args);

    if (strcasecmp(arg, "json") == 0) {
        return cap_im_tg_export_run(ctx, true);
    }
    if (strcasecmp(arg, "md") == 0 || strcasecmp(arg, "markdown") == 0) {
        return cap_im_tg_export_run(ctx, false);
    }
    if (arg[0]) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_EXPORT_USAGE));
    }
    cJSON *keyboard = cap_im_tg_kb_new();
    char *markup;

    if (!keyboard) {
        return ESP_ERR_NO_MEM;
    }
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_EXPORT_MD), "exp:md");
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_EXPORT_JSON), "exp:json");
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_BTN_CLOSE), "dlg:close");
    markup = cap_im_tg_kb_finish(keyboard);
    esp_err_t err = cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_MENU,
                                      cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_EXPORT_CHOOSE), markup);

    free(markup);
    return err;
}

static esp_err_t cap_im_tg_pin_store(const cap_im_tg_cmd_ctx_t *ctx, const char *text)
{
    claw_memory_item_t item = {0};
    char reply[256];

    if (!text || !text[0]) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_PIN_HINT));
    }
    if (strlen(text) > CAP_IM_TG_PIN_MAX) {
        cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, CAP_IM_TG_STR_PIN_TOO_LONG, CAP_IM_TG_PIN_MAX);
        return cap_im_tg_reply(ctx, reply);
    }
    strlcpy(item.content, text, sizeof(item.content));
    strlcpy(item.tags, "pinned", sizeof(item.tags));
    strlcpy(item.source, "telegram", sizeof(item.source));
    esp_err_t err = claw_memory_store(&item);

    if (err != ESP_OK) {
        cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, CAP_IM_TG_STR_PIN_FAILED, esp_err_to_name(err));
        return cap_im_tg_reply(ctx, reply);
    }
    return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_PIN_OK));
}

static void cap_im_tg_pin_render(const cap_im_tg_cmd_ctx_t *ctx)
{
    char *json = NULL;
    cJSON *root;
    char *text = calloc(1, CAP_IM_TG_PIN_BUF);
    cJSON *keyboard = cap_im_tg_kb_new();
    size_t used = 0;
    int count = 0;

    if (!text || !keyboard) {
        free(text);
        cJSON_Delete(keyboard);
        return;
    }
    if (claw_memory_list(&json) != ESP_OK) {
        free(text);
        cJSON_Delete(keyboard);
        (void)cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_MEMORY_UNAVAILABLE));
        return;
    }
    root = cJSON_Parse(json);
    free(json);
    if (!cJSON_IsArray(root)) {
        cJSON_Delete(root);
        free(text);
        cJSON_Delete(keyboard);
        (void)cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_MEMORY_UNAVAILABLE));
        return;
    }
    cJSON *item = NULL;
    char *lines = calloc(1, CAP_IM_TG_PIN_BUF);

    if (!lines) {
        cJSON_Delete(root);
        free(text);
        cJSON_Delete(keyboard);
        return;
    }
    cJSON_ArrayForEach(item, root) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(item, "id"));
        const char *content = cJSON_GetStringValue(cJSON_GetObjectItem(item, "content"));
        const char *tags = cJSON_GetStringValue(cJSON_GetObjectItem(item, "tags"));
        char line[220];

        if (!id || !tags || !strstr(tags, "pinned") || count >= CAP_IM_TG_PIN_LINES) {
            continue;
        }
        snprintf(line, sizeof(line), "\n• %.150s", content ? content : "");
        if (used + strlen(line) + 8 < CAP_IM_TG_PIN_BUF) {
            snprintf(lines + used, CAP_IM_TG_PIN_BUF - used, "%s", line);
            used = strlen(lines);
        }
        char data[64];

        snprintf(data, sizeof(data), "pin:del:%s", id);
        (void)cap_im_tg_kb_add(keyboard, "✕", data);
        count++;
    }
    cJSON_Delete(root);
    if (count == 0) {
        free(lines);
        free(text);
        cJSON_Delete(keyboard);
        (void)cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_PIN_EMPTY));
        return;
    }
    cap_im_tg_fmt(text, CAP_IM_TG_PIN_BUF, ctx->lang, CAP_IM_TG_STR_PIN_LIST_TITLE, count);
    used = strlen(text);
    snprintf(text + used, CAP_IM_TG_PIN_BUF - used, "%s", lines);
    used = strlen(text);
    if (used + 80 < CAP_IM_TG_PIN_BUF) {
        snprintf(text + used, CAP_IM_TG_PIN_BUF - used, "\n\n%s",
                 cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_PIN_HINT));
    }
    free(lines);
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_BTN_CLOSE), "dlg:close");
    char *markup = cap_im_tg_kb_finish(keyboard);

    (void)cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_MENU, text, markup);
    free(markup);
    free(text);
}

esp_err_t cap_im_tg_cmd_pin(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *arg = cap_im_tg_trim(ctx->args);

    if (!arg[0]) {
        cap_im_tg_pin_render(ctx);
        return ESP_OK;
    }
    if (strcasecmp(arg, "last") == 0) {
        char session_id[CLAW_SESSION_MGR_ID_SIZE];
        cJSON *page = NULL;
        esp_err_t err = cap_im_tg_current_session(session_id, sizeof(session_id));

        if (err != ESP_OK) {
            return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_NO_SESSION));
        }
        if (claw_memory_read_session_messages(session_id, 0, 1, &page) != ESP_OK || !page) {
            cJSON_Delete(page);
            return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_PIN_NOTHING_LAST));
        }
        cJSON *messages = cJSON_GetObjectItem(page, "messages");
        cJSON *last = cJSON_IsArray(messages) ? cJSON_GetArrayItem(messages, 0) : NULL;
        const char *content = last ? cJSON_GetStringValue(cJSON_GetObjectItem(last, "text")) : NULL;
        err = cap_im_tg_pin_store(ctx, content);
        cJSON_Delete(page);
        return err;
    }
    return cap_im_tg_pin_store(ctx, arg);
}

esp_err_t cap_im_tg_cmd_compact(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *arg = cap_im_tg_trim(ctx->args);
    char session_id[CLAW_SESSION_MGR_ID_SIZE];
    uint32_t keep = CAP_IM_TG_COMPACT_KEEP_DEF;
    char summary[256];
    char reply[384];
    size_t skipped = 0;
    esp_err_t err;

    if (strcasecmp(arg, "clear") == 0) {
        err = claw_memory_clear_compaction(
            cap_im_tg_current_session(session_id, sizeof(session_id)) == ESP_OK ?
            session_id : NULL);
        if (err != ESP_OK) {
            cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, CAP_IM_TG_STR_COMPACT_FAILED,
                          esp_err_to_name(err));
            return cap_im_tg_reply(ctx, reply);
        }
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_COMPACT_CLEARED));
    }
    if (arg[0] && !cap_im_tg_parse_u32(arg, 2, 48, &keep)) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_COMPACT_USAGE));
    }
    if (cap_im_tg_current_session(session_id, sizeof(session_id)) != ESP_OK) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_NO_SESSION));
    }
    err = claw_memory_compact_session(session_id, keep, &skipped, summary, sizeof(summary));
    if (err == ESP_ERR_INVALID_STATE) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_COMPACT_NONE));
    }
    if (err != ESP_OK) {
        cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, CAP_IM_TG_STR_COMPACT_FAILED,
                      esp_err_to_name(err));
        return cap_im_tg_reply(ctx, reply);
    }
    cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, CAP_IM_TG_STR_COMPACT_OK, (int)skipped);
    size_t used = strlen(reply);
    char note[160];

    cap_im_tg_fmt(note, sizeof(note), ctx->lang, CAP_IM_TG_STR_COMPACT_NOTE, (int)keep);
    snprintf(reply + used, sizeof(reply) - used, "\n%s", note);
    return cap_im_tg_reply(ctx, reply);
}

void cap_im_tg_cmd_pin_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                const char *verb,
                                const char *arg)
{
    if (!ctx || !verb) {
        return;
    }
    if (strcmp(verb, "del") == 0) {
        esp_err_t err = claw_memory_forget(arg);

        if (err != ESP_OK) {
            (void)cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_PIN_FAILED));
            return;
        }
        cap_im_tg_pin_render(ctx);
        return;
    }
    ESP_LOGW(TAG, "unknown pin callback '%s'", verb);
}

void cap_im_tg_cmd_context_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                    const char *verb,
                                    const char *arg)
{
    (void)arg;
    if (!ctx || !verb) {
        return;
    }
    if (strcmp(verb, "md") == 0) {
        (void)cap_im_tg_export_run(ctx, false);
        return;
    }
    if (strcmp(verb, "json") == 0) {
        (void)cap_im_tg_export_run(ctx, true);
        return;
    }
    ESP_LOGW(TAG, "unknown context callback '%s'", verb);
}
