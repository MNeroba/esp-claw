/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"
#include "claw_cap.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *storage_root_dir;
    size_t max_inbound_file_bytes;
    bool enable_inbound_attachments;
} cap_im_tg_attachment_config_t;

/** Interface language selected by the administrator. */
typedef enum {
    CAP_IM_TG_LANGUAGE_AUTO = 0,
    CAP_IM_TG_LANGUAGE_RU = 1,
    CAP_IM_TG_LANGUAGE_EN = 2,
} cap_im_tg_language_t;

/** Effective language of a rendered reply (not the saved preference). */
typedef enum {
    CAP_IM_TG_LANG_EN = 0,
    CAP_IM_TG_LANG_RU = 1,
} cap_im_tg_lang_t;

/**
 * @brief Runtime presentation settings owned by the application config.
 *
 * The Telegram component keeps a copy and reports changes back through the
 * optional persist hook so the application stays the single owner of NVS.
 */
typedef enum {
    CAP_IM_TG_IMAGE_FAST = 0,
    CAP_IM_TG_IMAGE_BALANCED,
    CAP_IM_TG_IMAGE_HIGH,
} cap_im_tg_image_quality_t;

typedef struct {
    cap_im_tg_language_t language;
    /** Show one editable progress message while the agent runs. */
    bool live_progress;
    /** Deliver unsolicited device notifications to the admin chat. */
    bool notifications;
    /** Attach Retry/Continue/Save-as-skill buttons to final agent replies. */
    bool quick_actions;
    /** Image target profile and effective incoming-image ceiling. */
    cap_im_tg_image_quality_t image_quality;
    size_t image_max_bytes;
    bool image_auto_optimize;
    uint32_t session_retention_days;
    /** Re-register the native command menu when the command set changes. */
    bool auto_register_commands;
} cap_im_tg_ui_config_t;

/** Called after the administrator changes a setting from Telegram. */
typedef esp_err_t (*cap_im_tg_ui_persist_fn)(const cap_im_tg_ui_config_t *config,
                                             void *user_ctx);

/** Optional speech-to-text backend used for Telegram voice messages. */
typedef struct {
    esp_err_t (*transcribe)(const char *path,
                            const char *mime,
                            char **out_text,
                            void *user_ctx);
    void *user_ctx;
} cap_im_tg_stt_provider_t;

esp_err_t cap_im_tg_register_group(void);
esp_err_t cap_im_tg_set_token(const char *bot_token);
esp_err_t cap_im_tg_set_admin_user_id(const char *admin_user_id);
esp_err_t cap_im_tg_set_attachment_config(
    const cap_im_tg_attachment_config_t *config);
/** Apply presentation settings; safe to call before or after start. */
esp_err_t cap_im_tg_set_ui_config(const cap_im_tg_ui_config_t *config);
/** Register the callback that persists settings changed from Telegram. */
esp_err_t cap_im_tg_set_ui_persist_hook(cap_im_tg_ui_persist_fn persist, void *user_ctx);
/** Install an STT backend for voice messages. Unset means "not configured". */
esp_err_t cap_im_tg_set_stt_provider(const cap_im_tg_stt_provider_t *provider);
esp_err_t cap_im_tg_get_ui_config(cap_im_tg_ui_config_t *out_config);
esp_err_t cap_im_tg_start(void);
esp_err_t cap_im_tg_stop(void);
esp_err_t cap_im_tg_send_text(const char *chat_id, const char *text);
esp_err_t cap_im_tg_send_image(const char *chat_id, const char *path, const char *caption);
esp_err_t cap_im_tg_send_file(const char *chat_id, const char *path, const char *caption);
/** Send an automation draft with Confirm/Cancel buttons. The preview is
 * re-rendered from the stored draft; summary is retained for compatibility. */
esp_err_t cap_im_tg_send_automation_draft(const char *chat_id,
                                          const char *draft_id,
                                          const char *summary);

/** Ask the command-menu worker to publish the current command set. */
esp_err_t cap_im_tg_request_command_sync(bool force);
/** Command registry and last registration snapshot for the settings UI. */
cJSON *cap_im_tg_build_commands_json(void);
cJSON *cap_im_tg_build_menu_status_json(void);

#ifdef __cplusplus
}
#endif
