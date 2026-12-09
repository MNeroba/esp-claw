/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Thin bridge between the polling update handler and the declarative command
 * registry: tokenize "/command@bot args", reject commands addressed to other
 * bots, and dispatch through the single registry table.
 */
#include "cap_im_tg_commands.h"
#include "cap_im_tg_internal.h"

#include <stdio.h>
#include <string.h>

#define CAP_IM_TG_COMMAND_BUF 48

static bool cap_im_tg_read_command_token(const char **cursor, char *token, size_t token_size)
{
    const char *start = cap_im_tg_trim(*cursor);
    size_t len = 0;

    while (start[len] && start[len] != ' ' && start[len] != '\t' &&
            start[len] != '\r' && start[len] != '\n') {
        len++;
    }
    if (len == 0 || len >= token_size) {
        return false;
    }
    memcpy(token, start, len);
    token[len] = '\0';
    *cursor = start + len;
    return true;
}

bool cap_im_tg_commands_handle(const char *chat_id,
                               const char *admin_user_id,
                               const char *message_id,
                               const char *text,
                               cap_im_tg_lang_t lang)
{
    const char *cursor;
    char command[CAP_IM_TG_COMMAND_BUF];
    char *mention;
    const char *args;

    if (!chat_id || !admin_user_id || !message_id || !text) {
        return false;
    }
    cursor = cap_im_tg_trim(text);
    if (cursor[0] != '/') {
        return false;
    }
    cursor++;
    if (!cap_im_tg_read_command_token(&cursor, command, sizeof(command))) {
        (void)cap_im_tg_api_send_text(chat_id, cap_im_tg_tr(lang, CAP_IM_TG_STR_ERR_UNKNOWN_COMMAND));
        return true;
    }

    /* "/command@botname": only the configured bot may answer. */
    mention = strchr(command, '@');
    if (mention) {
        const char *bot = cap_im_tg_bot_username();

        *mention = '\0';
        if (bot && bot[0] && strcasecmp(mention + 1, bot) != 0) {
            return true;
        }
    }
    args = cap_im_tg_trim(cursor);

    if (strcmp(command, "cancel") == 0) {
        cap_im_tg_pending_clear();
        cap_im_tg_reply(&(cap_im_tg_cmd_ctx_t) { .chat_id = chat_id, .lang = lang },
                        cap_im_tg_tr(lang, CAP_IM_TG_STR_PENDING_CANCELLED));
        return true;
    }
    return cap_im_tg_registry_dispatch(chat_id,
                                       admin_user_id,
                                       message_id,
                                       command,
                                       args,
                                       lang,
                                       false);
}
