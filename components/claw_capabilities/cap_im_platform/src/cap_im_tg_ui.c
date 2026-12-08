/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Interactive Message Manager.
 *
 * One interactive process per chat: menus and confirmations reuse a single
 * message, are edited in place, and disappear (or become a final status)
 * when the process ends. No extra task or timer: expiry is enforced by the
 * existing menu worker and lazily on any interaction.
 */
#include "cap_im_tg_internal.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "cap_im_tg_ui";

typedef struct {
    char chat_id[32];
    char message_id[24];
    cap_im_tg_ui_kind_t kind;
    int64_t opened_ms;
} cap_im_tg_ui_state_t;

static cap_im_tg_ui_state_t s_ui;
static SemaphoreHandle_t s_ui_lock;

static void cap_im_tg_ui_lock(void)
{
    if (s_ui_lock) {
        xSemaphoreTakeRecursive(s_ui_lock, portMAX_DELAY);
    }
}

static void cap_im_tg_ui_unlock(void)
{
    if (s_ui_lock) {
        xSemaphoreGiveRecursive(s_ui_lock);
    }
}

void cap_im_tg_ui_init(void)
{
    if (!s_ui_lock) {
        s_ui_lock = xSemaphoreCreateRecursiveMutex();
    }
}

static void cap_im_tg_ui_track(const char *chat_id,
                               const char *message_id,
                               cap_im_tg_ui_kind_t kind)
{
    strlcpy(s_ui.chat_id, chat_id ? chat_id : "", sizeof(s_ui.chat_id));
    strlcpy(s_ui.message_id, message_id ? message_id : "", sizeof(s_ui.message_id));
    s_ui.kind = kind;
    s_ui.opened_ms = cap_im_tg_now_ms();
}

static void cap_im_tg_ui_forget(void)
{
    s_ui.chat_id[0] = '\0';
    s_ui.message_id[0] = '\0';
    s_ui.opened_ms = 0;
}

static bool cap_im_tg_ui_fresh(void)
{
    return s_ui.message_id[0] &&
           cap_im_tg_now_ms() - s_ui.opened_ms <= CAP_IM_TG_MENU_TTL_MS;
}

/* Resolve the message this interaction must update. Caller holds the lock. */
static const char *cap_im_tg_ui_target(const cap_im_tg_cmd_ctx_t *ctx, char *buf, size_t size)
{
    if (ctx->from_callback && ctx->message_id && ctx->message_id[0]) {
        /* A button on an older menu: remove that stale message and reuse the
         * current menu so the chat never shows two live keyboards. */
        if (s_ui.message_id[0] && strcmp(ctx->message_id, s_ui.message_id) != 0) {
            (void)cap_im_tg_api_delete_message(ctx->chat_id, ctx->message_id);
            strlcpy(buf, s_ui.message_id, size);
            return buf;
        }
        strlcpy(buf, ctx->message_id, size);
        return buf;
    }
    if (s_ui.message_id[0] && strcmp(s_ui.chat_id, ctx->chat_id) == 0) {
        strlcpy(buf, s_ui.message_id, size);
        return buf;
    }
    return NULL;
}

esp_err_t cap_im_tg_ui_open(const cap_im_tg_cmd_ctx_t *ctx,
                            cap_im_tg_ui_kind_t kind,
                            const char *text,
                            const char *reply_markup_json)
{
    char target[24];
    const char *message = NULL;
    char created[24] = {0};
    esp_err_t err;

    if (!ctx || !text) {
        return ESP_ERR_INVALID_ARG;
    }
    cap_im_tg_ui_init();
    cap_im_tg_ui_lock();
    if (s_ui.message_id[0] && !cap_im_tg_ui_fresh()) {
        char stale_chat[32];
        char stale_id[24];

        strlcpy(stale_chat, s_ui.chat_id, sizeof(stale_chat));
        strlcpy(stale_id, s_ui.message_id, sizeof(stale_id));
        cap_im_tg_ui_forget();
        cap_im_tg_ui_unlock();
        (void)cap_im_tg_api_delete_message(stale_chat, stale_id);
        cap_im_tg_ui_lock();
    }
    message = cap_im_tg_ui_target(ctx, target, sizeof(target));
    cap_im_tg_ui_unlock();

    if (message) {
        bool unchanged = false;

        err = cap_im_tg_api_edit_markup(ctx->chat_id, message, text, reply_markup_json,
                                        &unchanged);
        if (err == ESP_OK) {
            cap_im_tg_ui_lock();
            cap_im_tg_ui_track(ctx->chat_id, message, kind);
            cap_im_tg_ui_unlock();
            return ESP_OK;
        }
        ESP_LOGD(TAG, "menu edit failed (%s); recreating", esp_err_to_name(err));
        (void)cap_im_tg_api_delete_message(ctx->chat_id, message);
        cap_im_tg_ui_lock();
        if (s_ui.message_id[0] && strcmp(s_ui.message_id, message) == 0) {
            cap_im_tg_ui_forget();
        }
        cap_im_tg_ui_unlock();
    }
    err = cap_im_tg_api_send_menu(ctx->chat_id, text, reply_markup_json,
                                  created, sizeof(created));
    if (err == ESP_OK && created[0]) {
        cap_im_tg_ui_lock();
        cap_im_tg_ui_track(ctx->chat_id, created, kind);
        cap_im_tg_ui_unlock();
    }
    return err;
}

esp_err_t cap_im_tg_ui_update(const cap_im_tg_cmd_ctx_t *ctx,
                              const char *text,
                              const char *reply_markup_json)
{
    cap_im_tg_ui_kind_t kind;

    cap_im_tg_ui_init();
    cap_im_tg_ui_lock();
    kind = s_ui.kind;
    cap_im_tg_ui_unlock();
    return cap_im_tg_ui_open(ctx, kind, text, reply_markup_json);
}

esp_err_t cap_im_tg_ui_close(const cap_im_tg_cmd_ctx_t *ctx, const char *final_text)
{
    char target[24];
    const char *message;
    esp_err_t err = ESP_OK;

    if (!ctx) {
        return ESP_ERR_INVALID_ARG;
    }
    cap_im_tg_ui_init();
    cap_im_tg_ui_lock();
    message = cap_im_tg_ui_target(ctx, target, sizeof(target));
    cap_im_tg_ui_unlock();
    if (!message) {
        if (final_text && final_text[0]) {
            return cap_im_tg_api_send_text(ctx->chat_id, final_text);
        }
        return ESP_OK;
    }
    if (final_text && final_text[0]) {
        err = cap_im_tg_api_edit_text(ctx->chat_id, message, final_text, NULL);
        if (err != ESP_OK) {
            (void)cap_im_tg_api_delete_message(ctx->chat_id, message);
        }
    } else {
        err = cap_im_tg_api_delete_message(ctx->chat_id, message);
    }
    cap_im_tg_ui_lock();
    if (s_ui.message_id[0] && strcmp(s_ui.message_id, message) == 0) {
        cap_im_tg_ui_forget();
    }
    cap_im_tg_ui_unlock();
    return err;
}

esp_err_t cap_im_tg_ui_strip(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *message = NULL;
    char target[24];

    if (!ctx) {
        return ESP_ERR_INVALID_ARG;
    }
    cap_im_tg_ui_init();
    cap_im_tg_ui_lock();
    if (ctx->from_callback && ctx->message_id && ctx->message_id[0]) {
        message = ctx->message_id;
    } else if (s_ui.message_id[0]) {
        message = cap_im_tg_ui_target(ctx, target, sizeof(target));
    }
    cap_im_tg_ui_unlock();
    if (!message) {
        return ESP_OK;
    }
    esp_err_t err = cap_im_tg_api_clear_markup(ctx->chat_id, message);

    cap_im_tg_ui_lock();
    if (s_ui.message_id[0] && strcmp(s_ui.message_id, message) == 0) {
        cap_im_tg_ui_forget();
    }
    cap_im_tg_ui_unlock();
    return err;
}

bool cap_im_tg_ui_callback_expired(const cap_im_tg_cmd_ctx_t *ctx)
{
    bool expired = false;

    if (!ctx || !ctx->from_callback || !ctx->message_id || !ctx->message_id[0]) {
        return false;
    }
    cap_im_tg_ui_lock();
    expired = s_ui.message_id[0] &&
              strcmp(s_ui.message_id, ctx->message_id) == 0 &&
              !cap_im_tg_ui_fresh();
    cap_im_tg_ui_unlock();
    return expired;
}

void cap_im_tg_ui_expire(void)
{
    char chat_id[32];
    char message_id[24];
    bool expired = false;

    if (!s_ui.message_id[0]) {
        return;
    }
    cap_im_tg_ui_lock();
    if (s_ui.message_id[0] && !cap_im_tg_ui_fresh()) {
        strlcpy(chat_id, s_ui.chat_id, sizeof(chat_id));
        strlcpy(message_id, s_ui.message_id, sizeof(message_id));
        cap_im_tg_ui_forget();
        expired = true;
    }
    cap_im_tg_ui_unlock();
    if (expired) {
        ESP_LOGI(TAG, "deactivating expired menu %s", message_id);
        (void)cap_im_tg_api_delete_message(chat_id, message_id);
    }
}

void cap_im_tg_ui_reset(void)
{
    cap_im_tg_ui_init();
    cap_im_tg_ui_lock();
    cap_im_tg_ui_forget();
    cap_im_tg_ui_unlock();
}
