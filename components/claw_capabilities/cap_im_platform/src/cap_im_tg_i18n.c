/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Single localization table for the Telegram interface. Every user-visible
 * string lives here: command descriptions are kept in the command registry
 * because setMyCommands needs them per language, everything else resolves
 * through cap_im_tg_tr()/cap_im_tg_fmt().
 *
 * Strings are read-only flash data. %s/%d/%u placeholders are filled by the
 * caller through cap_im_tg_fmt().
 */
#include "cap_im_tg_internal.h"

#include <stdarg.h>
#include <stdio.h>

typedef struct {
    const char *en;
    const char *ru;
} cap_im_tg_i18n_entry_t;

#define X(id, en, ru) [CAP_IM_TG_STR_##id] = { (en), (ru) },

static const cap_im_tg_i18n_entry_t s_strings[] = {
#include "cap_im_tg_i18n_strings.inc"
};

#undef X

const char *cap_im_tg_tr(cap_im_tg_lang_t lang, cap_im_tg_i18n_id_t id)
{
    if ((unsigned)id >= CAP_IM_TG_STR_COUNT) {
        return "";
    }
    const cap_im_tg_i18n_entry_t *entry = &s_strings[id];
    return lang == CAP_IM_TG_LANG_RU ? entry->ru : entry->en;
}

esp_err_t cap_im_tg_fmt(char *buf,
                        size_t size,
                        cap_im_tg_lang_t lang,
                        cap_im_tg_i18n_id_t id,
                        ...)
{
    const char *format;
    va_list args;
    int written;

    if (!buf || size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if ((unsigned)id >= CAP_IM_TG_STR_COUNT) {
        buf[0] = '\0';
        return ESP_ERR_INVALID_ARG;
    }
    format = cap_im_tg_tr(lang, id);
    va_start(args, id);
    written = vsnprintf(buf, size, format, args);
    va_end(args);
    if (written < 0) {
        buf[0] = '\0';
        return ESP_FAIL;
    }
    return (size_t)written < size ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

const char *cap_im_tg_command_description(const cap_im_tg_command_t *cmd,
                                          cap_im_tg_lang_t lang)
{
    if (!cmd) {
        return "";
    }
    return lang == CAP_IM_TG_LANG_RU ? cmd->desc_ru : cmd->desc_en;
}

const char *cap_im_tg_command_args_hint(const cap_im_tg_command_t *cmd,
                                        cap_im_tg_lang_t lang)
{
    if (!cmd) {
        return "";
    }
    const char *hint = lang == CAP_IM_TG_LANG_RU ? cmd->args_hint_ru : cmd->args_hint_en;
    return hint ? hint : "";
}

const char *cap_im_tg_category_name(cap_im_tg_cmd_category_t category,
                                    cap_im_tg_lang_t lang)
{
    switch (category) {
    case CAP_IM_TG_CMD_CAT_CORE:
        return cap_im_tg_tr(lang, CAP_IM_TG_STR_CAT_CORE);
    case CAP_IM_TG_CMD_CAT_DIALOG:
        return cap_im_tg_tr(lang, CAP_IM_TG_STR_CAT_DIALOG);
    case CAP_IM_TG_CMD_CAT_LLM:
        return cap_im_tg_tr(lang, CAP_IM_TG_STR_CAT_LLM);
    case CAP_IM_TG_CMD_CAT_MEMORY:
        return cap_im_tg_tr(lang, CAP_IM_TG_STR_CAT_MEMORY);
    case CAP_IM_TG_CMD_CAT_SKILLS:
        return cap_im_tg_tr(lang, CAP_IM_TG_STR_CAT_SKILLS);
    case CAP_IM_TG_CMD_CAT_SCHEDULER:
        return cap_im_tg_tr(lang, CAP_IM_TG_STR_CAT_SCHEDULER);
    case CAP_IM_TG_CMD_CAT_FILES:
        return cap_im_tg_tr(lang, CAP_IM_TG_STR_CAT_FILES);
    case CAP_IM_TG_CMD_CAT_SYSTEM:
        return cap_im_tg_tr(lang, CAP_IM_TG_STR_CAT_SYSTEM);
    default:
        return "";
    }
}
