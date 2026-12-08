/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Runtime presentation settings and interface-language resolution.
 *
 * The application config owns persistence: this module keeps the live copy
 * and reports explicit administrator changes through a persist hook. Sending
 * a message therefore never writes to flash; only a settings change does.
 */
#include "cap_im_tg_internal.h"

#include <stddef.h>
#include <string.h>

static cap_im_tg_ui_config_t s_ui = {
    .language = CAP_IM_TG_LANGUAGE_AUTO,
    .live_progress = true,
    .notifications = true,
    .quick_actions = false,
    .image_quality = CAP_IM_TG_IMAGE_BALANCED,
    .image_max_bytes = 512 * 1024,
    .image_auto_optimize = true,
    .session_retention_days = 0,
    .auto_register_commands = true,
};

static char s_client_language[16];
static cap_im_tg_ui_persist_fn s_persist;
static void *s_persist_ctx;
static cap_im_tg_stt_provider_t s_stt;
static bool s_stt_set;

cap_im_tg_ui_config_t cap_im_tg_ui_config(void)
{
    return s_ui;
}

esp_err_t cap_im_tg_set_ui_config(const cap_im_tg_ui_config_t *config)
{
    if (!config) {
        return ESP_ERR_INVALID_ARG;
    }
    bool auto_changed = s_ui.auto_register_commands != config->auto_register_commands;

    s_ui = *config;
    if (auto_changed && config->auto_register_commands) {
        (void)cap_im_tg_request_command_sync(false);
    }
    return ESP_OK;
}

esp_err_t cap_im_tg_get_ui_config(cap_im_tg_ui_config_t *out_config)
{
    if (!out_config) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_config = s_ui;
    return ESP_OK;
}

esp_err_t cap_im_tg_set_ui_persist_hook(cap_im_tg_ui_persist_fn persist, void *user_ctx)
{
    s_persist = persist;
    s_persist_ctx = user_ctx;
    return ESP_OK;
}

esp_err_t cap_im_tg_ui_config_save(const cap_im_tg_ui_config_t *config)
{
    if (!config) {
        return ESP_ERR_INVALID_ARG;
    }
    s_ui = *config;
    if (!s_persist) {
        return ESP_OK;
    }
    return s_persist(config, s_persist_ctx);
}

esp_err_t cap_im_tg_set_stt_provider(const cap_im_tg_stt_provider_t *provider)
{
    if (!provider || !provider->transcribe) {
        s_stt_set = false;
        memset(&s_stt, 0, sizeof(s_stt));
        return ESP_OK;
    }
    s_stt = *provider;
    s_stt_set = true;
    return ESP_OK;
}

const cap_im_tg_stt_provider_t *cap_im_tg_stt_provider(void)
{
    return s_stt_set ? &s_stt : NULL;
}

void cap_im_tg_lang_note_client(const char *telegram_language_code)
{
    if (!telegram_language_code || !telegram_language_code[0]) {
        return;
    }
    strlcpy(s_client_language, telegram_language_code, sizeof(s_client_language));
}

cap_im_tg_lang_t cap_im_tg_lang_resolve(const char *telegram_language_code)
{
    if (s_ui.language == CAP_IM_TG_LANGUAGE_RU) {
        return CAP_IM_TG_LANG_RU;
    }
    if (s_ui.language == CAP_IM_TG_LANGUAGE_EN) {
        return CAP_IM_TG_LANG_EN;
    }
    const char *code = telegram_language_code && telegram_language_code[0]
                       ? telegram_language_code : s_client_language;

    if (code && (code[0] == 'r' || code[0] == 'R') && (code[1] == 'u' || code[1] == 'U')) {
        return CAP_IM_TG_LANG_RU;
    }
    return CAP_IM_TG_LANG_EN;
}

cap_im_tg_lang_t cap_im_tg_lang_current(void)
{
    return cap_im_tg_lang_resolve(NULL);
}
