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
#include <string.h>

typedef struct {
    const char *key;
    const char *en;
    const char *ru;
} cap_im_tg_i18n_entry_t;

#define X(key, en, ru) { (key), (en), (ru) },

static const cap_im_tg_i18n_entry_t s_strings[] = {
#include "cap_im_tg_i18n_strings.inc"
};

#undef X

static const cap_im_tg_i18n_entry_t *caps_im_tg_i18n_find(const char *key)
{
    size_t i;

    if (!key) {
        return NULL;
    }
    for (i = 0; i < sizeof(s_strings) / sizeof(s_strings[0]); i++) {
        if (strcmp(s_strings[i].key, key) == 0) {
            return &s_strings[i];
        }
    }
    return NULL;
}

const char *cap_im_tg_tr(cap_im_tg_lang_t lang, const char *key)
{
    const cap_im_tg_i18n_entry_t *entry = caps_im_tg_i18n_find(key);

    if (!entry) {
        return key ? key : "";
    }
    return lang == CAP_IM_TG_LANG_RU ? entry->ru : entry->en;
}

esp_err_t cap_im_tg_fmt(char *buf,
                        size_t size,
                        cap_im_tg_lang_t lang,
                        const char *key,
                        ...)
{
    const char *format;
    va_list args;
    int written;

    if (!buf || size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    format = cap_im_tg_tr(lang, key);
    va_start(args, key);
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
        return cap_im_tg_tr(lang, "cat_core");
    case CAP_IM_TG_CMD_CAT_DIALOG:
        return cap_im_tg_tr(lang, "cat_dialog");
    case CAP_IM_TG_CMD_CAT_LLM:
        return cap_im_tg_tr(lang, "cat_llm");
    case CAP_IM_TG_CMD_CAT_MEMORY:
        return cap_im_tg_tr(lang, "cat_memory");
    case CAP_IM_TG_CMD_CAT_SKILLS:
        return cap_im_tg_tr(lang, "cat_skills");
    case CAP_IM_TG_CMD_CAT_SCHEDULER:
        return cap_im_tg_tr(lang, "cat_scheduler");
    case CAP_IM_TG_CMD_CAT_FILES:
        return cap_im_tg_tr(lang, "cat_files");
    case CAP_IM_TG_CMD_CAT_SYSTEM:
        return cap_im_tg_tr(lang, "cat_system");
    default:
        return "";
    }
}
