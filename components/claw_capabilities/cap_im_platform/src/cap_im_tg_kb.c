/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Inline keyboards, compact callback payloads with a TTL, and confirmation
 * tokens for destructive actions.
 *
 * Telegram limits callback_data to 64 bytes, so anything that does not fit
 * (paths, long model ids, task ids) is stored in a small bounded table and
 * referenced by a short token. The table is generation-based and expires.
 */
#include "cap_im_tg_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"

static const char *TAG = "cap_im_tg_kb";

#define CAP_IM_TG_CB_SLOTS        16
#define CAP_IM_TG_CB_KIND_MAX     12
#define CAP_IM_TG_CB_TOKEN_MAX    10
#define CAP_IM_TG_CB_VALUE_MAX    128
#define CAP_IM_TG_CONFIRM_SLOTS   8
#define CAP_IM_TG_CONFIRM_TTL_MS  (5 * 60 * 1000)

typedef struct {
    bool used;
    bool single_use;
    char kind[CAP_IM_TG_CB_KIND_MAX];
    char token[CAP_IM_TG_CB_TOKEN_MAX];
    char value[CAP_IM_TG_CB_VALUE_MAX];
    int64_t expires_ms;
} cap_im_tg_cb_slot_t;

typedef struct {
    bool used;
    char token[CAP_IM_TG_CB_TOKEN_MAX];
    char action[24];
    char arg[CAP_IM_TG_CB_VALUE_MAX];
    int64_t expires_ms;
} cap_im_tg_confirm_slot_t;

static cap_im_tg_cb_slot_t s_slots[CAP_IM_TG_CB_SLOTS];
static cap_im_tg_confirm_slot_t s_confirms[CAP_IM_TG_CONFIRM_SLOTS];

/* ------------------------------------------------------------------------ */
/* Keyboard builder                                                         */
/* ------------------------------------------------------------------------ */

cJSON *cap_im_tg_kb_new(void)
{
    cJSON *keyboard = cJSON_CreateArray();

    return keyboard;
}

static esp_err_t cap_im_tg_kb_add_row(cJSON *keyboard, cJSON **out_row)
{
    cJSON *row;

    if (!keyboard) {
        return ESP_ERR_INVALID_ARG;
    }
    row = cJSON_CreateArray();
    if (!row) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddItemToArray(keyboard, row);
    if (out_row) {
        *out_row = row;
    }
    return ESP_OK;
}

esp_err_t cap_im_tg_kb_add(cJSON *keyboard, const char *text, const char *data)
{
    cJSON *row = NULL;
    cJSON *button;
    esp_err_t err;

    if (!keyboard || !text || !data) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strlen(data) > CAP_IM_TG_CALLBACK_DATA_MAX) {
        ESP_LOGW(TAG, "callback data too long: %u bytes", (unsigned)strlen(data));
        return ESP_ERR_INVALID_SIZE;
    }
    err = cap_im_tg_kb_add_row(keyboard, &row);
    if (err != ESP_OK) {
        return err;
    }
    button = cJSON_CreateObject();
    if (!button) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(button, "text", text);
    cJSON_AddStringToObject(button, "callback_data", data);
    cJSON_AddItemToArray(row, button);
    return ESP_OK;
}

esp_err_t cap_im_tg_kb_add_url(cJSON *keyboard, const char *text, const char *url)
{
    cJSON *row = NULL;
    cJSON *button;
    esp_err_t err;

    if (!keyboard || !text || !url) {
        return ESP_ERR_INVALID_ARG;
    }
    err = cap_im_tg_kb_add_row(keyboard, &row);
    if (err != ESP_OK) {
        return err;
    }
    button = cJSON_CreateObject();
    if (!button) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(button, "text", text);
    cJSON_AddStringToObject(button, "url", url);
    cJSON_AddItemToArray(row, button);
    return ESP_OK;
}

char *cap_im_tg_kb_finish(cJSON *keyboard)
{
    cJSON *root;
    char *json;

    if (!keyboard) {
        return NULL;
    }
    root = cJSON_CreateObject();
    if (!root) {
        cJSON_Delete(keyboard);
        return NULL;
    }
    cJSON_AddItemToObject(root, "inline_keyboard", keyboard);
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

/* ------------------------------------------------------------------------ */
/* Callback payload store                                                   */
/* ------------------------------------------------------------------------ */

static int64_t cap_im_tg_kb_now_ms(void)
{
    return esp_timer_get_time() / 1000LL;
}

static void cap_im_tg_cb_expire(void)
{
    int64_t now = cap_im_tg_kb_now_ms();

    for (size_t i = 0; i < CAP_IM_TG_CB_SLOTS; i++) {
        if (s_slots[i].used && s_slots[i].expires_ms <= now) {
            s_slots[i].used = false;
        }
    }
    for (size_t i = 0; i < CAP_IM_TG_CONFIRM_SLOTS; i++) {
        if (s_confirms[i].used && s_confirms[i].expires_ms <= now) {
            s_confirms[i].used = false;
        }
    }
}

static void cap_im_tg_cb_make_token(char *out, size_t size)
{
    static uint32_t counter;

    snprintf(out, size, "%08x", (unsigned)(esp_random() ^ (counter++ * 2654435761U)));
}

esp_err_t cap_im_tg_cb_store(const char *kind,
                             const char *value,
                             uint32_t ttl_ms,
                             bool single_use,
                             char *out_token,
                             size_t token_size)
{
    cap_im_tg_cb_slot_t *slot = NULL;
    int free_index = -1;
    int64_t now = cap_im_tg_kb_now_ms();

    if (!kind || !kind[0] || !out_token || token_size < CAP_IM_TG_CB_TOKEN_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!value || strlen(value) >= CAP_IM_TG_CB_VALUE_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    cap_im_tg_cb_expire();

    /* Reuse an expired slot, otherwise the first free one. */
    for (int i = 0; i < CAP_IM_TG_CB_SLOTS; i++) {
        if (!s_slots[i].used) {
            free_index = i;
            break;
        }
    }
    if (free_index < 0) {
        int64_t oldest = now;
        int oldest_index = -1;

        for (int i = 0; i < CAP_IM_TG_CB_SLOTS; i++) {
            if (s_slots[i].expires_ms < oldest) {
                oldest = s_slots[i].expires_ms;
                oldest_index = i;
            }
        }
        free_index = oldest_index;
    }
    if (free_index < 0) {
        return ESP_ERR_NO_MEM;
    }

    slot = &s_slots[free_index];
    memset(slot, 0, sizeof(*slot));
    cap_im_tg_cb_make_token(slot->token, sizeof(slot->token));
    strlcpy(slot->kind, kind, sizeof(slot->kind));
    strlcpy(slot->value, value, sizeof(slot->value));
    slot->expires_ms = now + (int64_t)(ttl_ms ? ttl_ms : CAP_IM_TG_MENU_TTL_MS);
    slot->single_use = single_use;
    slot->used = true;
    strlcpy(out_token, slot->token, token_size);
    return ESP_OK;
}

static cap_im_tg_cb_slot_t *cap_im_tg_cb_find(const char *kind, const char *token)
{
    if (!kind || !token || !token[0]) {
        return NULL;
    }
    cap_im_tg_cb_expire();
    for (size_t i = 0; i < CAP_IM_TG_CB_SLOTS; i++) {
        if (!s_slots[i].used) {
            continue;
        }
        if (strcmp(s_slots[i].token, token) == 0 && strcmp(s_slots[i].kind, kind) == 0) {
            return &s_slots[i];
        }
    }
    return NULL;
}

int cap_im_tg_cb_lookup(const char *kind,
                        const char *token,
                        char *out_value,
                        size_t out_value_size)
{
    cap_im_tg_cb_slot_t *slot = cap_im_tg_cb_find(kind, token);

    if (!slot) {
        return CAP_IM_TG_CB_UNKNOWN;
    }
    if (out_value && out_value_size > 0) {
        strlcpy(out_value, slot->value, out_value_size);
    }
    return CAP_IM_TG_CB_OK;
}

int cap_im_tg_cb_take(const char *kind,
                      const char *token,
                      char *out_value,
                      size_t out_value_size)
{
    cap_im_tg_cb_slot_t *slot = cap_im_tg_cb_find(kind, token);
    int result = CAP_IM_TG_CB_OK;

    if (!slot) {
        return CAP_IM_TG_CB_UNKNOWN;
    }
    if (out_value && out_value_size > 0) {
        strlcpy(out_value, slot->value, out_value_size);
    }
    if (slot->single_use) {
        slot->used = false;
    }
    return result;
}

/* ------------------------------------------------------------------------ */
/* Confirmation tokens                                                      */
/* ------------------------------------------------------------------------ */

esp_err_t cap_im_tg_confirm_create(const char *action,
                                   const char *arg,
                                   char *out_token,
                                   size_t token_size)
{
    cap_im_tg_confirm_slot_t *slot = NULL;
    int free_index = -1;
    int64_t now = cap_im_tg_kb_now_ms();

    if (!action || !action[0] || !out_token || token_size < CAP_IM_TG_CB_TOKEN_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    cap_im_tg_cb_expire();
    for (int i = 0; i < CAP_IM_TG_CONFIRM_SLOTS; i++) {
        if (!s_confirms[i].used) {
            free_index = i;
            break;
        }
    }
    if (free_index < 0) {
        return ESP_ERR_NO_MEM;
    }
    slot = &s_confirms[free_index];
    memset(slot, 0, sizeof(*slot));
    cap_im_tg_cb_make_token(slot->token, sizeof(slot->token));
    strlcpy(slot->action, action, sizeof(slot->action));
    if (arg) {
        strlcpy(slot->arg, arg, sizeof(slot->arg));
    }
    slot->expires_ms = now + CAP_IM_TG_CONFIRM_TTL_MS;
    slot->used = true;
    strlcpy(out_token, slot->token, token_size);
    return ESP_OK;
}

int cap_im_tg_confirm_take(const char *token,
                           char *out_action,
                           size_t action_size,
                           char *out_arg,
                           size_t arg_size)
{
    int64_t now = cap_im_tg_kb_now_ms();

    if (!token || !token[0]) {
        return CAP_IM_TG_CB_UNKNOWN;
    }
    cap_im_tg_cb_expire();
    for (size_t i = 0; i < CAP_IM_TG_CONFIRM_SLOTS; i++) {
        if (!s_confirms[i].used || strcmp(s_confirms[i].token, token) != 0) {
            continue;
        }
        if (s_confirms[i].expires_ms <= now) {
            s_confirms[i].used = false;
            return CAP_IM_TG_CB_EXPIRED;
        }
        if (out_action && action_size > 0) {
            strlcpy(out_action, s_confirms[i].action, action_size);
        }
        if (out_arg && arg_size > 0) {
            strlcpy(out_arg, s_confirms[i].arg, arg_size);
        }
        s_confirms[i].used = false;
        return CAP_IM_TG_CB_OK;
    }
    return CAP_IM_TG_CB_UNKNOWN;
}
