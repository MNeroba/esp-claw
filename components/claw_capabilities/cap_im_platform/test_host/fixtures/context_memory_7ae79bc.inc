/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* Frozen original functions from 7ae79bcaff0826cfe4f2677993ddb9bb524cd48e.
 * Host-only parity fixture; never refresh it from the production under test. */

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
    char *text = calloc(1, CAP_IM_TG_EXPORT_MAX);

    if (!text) {
        cJSON_Delete(page);
        return ESP_ERR_NO_MEM;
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

    memcpy(text, header, used);
    cJSON *item = NULL;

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
        written = snprintf(text + used, CAP_IM_TG_EXPORT_MAX - used,
                           "\n## %s\n\n%s\n", title, content);
        if (written <= 0 || (size_t)written >= CAP_IM_TG_EXPORT_MAX - used) {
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
    err = cap_im_tg_reply(ctx, full);
    free(full);
    free(document);
    free(text);
    return err;
}
