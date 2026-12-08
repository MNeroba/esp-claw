/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Bot command menu publication.
 *
 * One worker owns every setMyCommands call. It runs when something actually
 * changes (start, token, administrator id, capability set, manual refresh),
 * retries a few times with backoff and never blocks polling or commands.
 * Registration failures are recorded and surfaced in /settings and the Web UI
 * but never disable the Telegram gateway.
 */
#include "cap_im_tg_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "claw_task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "cap_im_tg_menu";

#define CAP_IM_TG_MENU_POLL_MS        500
#define CAP_IM_TG_MENU_RETRY_BASE_MS  3000
#define CAP_IM_TG_MENU_STACK_SIZE     10240

typedef struct {
    bool registered_once;
    bool last_ok;
    bool scope_default;
    bool scope_ru;
    bool scope_en;
    bool scope_chat;
    uint32_t attempts;
    uint32_t command_count;
    uint32_t signature;
    int64_t last_attempt_ms;
    int64_t last_success_ms;
    char last_error[96];
} cap_im_tg_menu_status_t;

static struct {
    TaskHandle_t task;
    volatile bool stop;
    volatile bool request;
    volatile bool force;
    cap_im_tg_menu_status_t status;
} s_menu;

static int64_t cap_im_tg_menu_now_ms(void)
{
    return esp_timer_get_time() / 1000LL;
}

static uint32_t cap_im_tg_menu_hash(const char *text)
{
    uint32_t hash = 2166136261U;

    if (!text) {
        return hash;
    }
    while (*text) {
        hash ^= (uint8_t)(*text++);
        hash *= 16777619U;
    }
    return hash;
}

static cJSON *cap_im_tg_menu_build_commands(cap_im_tg_lang_t lang, size_t *out_count)
{
    cJSON *array = cJSON_CreateArray();
    size_t count = 0;

    if (!array) {
        return NULL;
    }
    for (size_t i = 0; i < cap_im_tg_command_count(); i++) {
        const cap_im_tg_command_t *cmd = cap_im_tg_command_at(i);
        const char *description;

        if (!cmd || !cmd->in_menu || !cap_im_tg_command_available(cmd)) {
            continue;
        }
        description = cap_im_tg_command_description(cmd, lang);
        if (!description || !description[0]) {
            continue;
        }
        cJSON *item = cJSON_CreateObject();

        if (!item) {
            cJSON_Delete(array);
            return NULL;
        }
        cJSON_AddStringToObject(item, "command", cmd->id);
        cJSON_AddStringToObject(item, "description", description);
        cJSON_AddItemToArray(array, item);
        count++;
    }
    if (out_count) {
        *out_count = count;
    }
    return array;
}

static uint32_t cap_im_tg_menu_signature(void)
{
    uint32_t hash = 2166136261U;

    for (size_t i = 0; i < cap_im_tg_command_count(); i++) {
        const cap_im_tg_command_t *cmd = cap_im_tg_command_at(i);
        char flag[8];

        if (!cmd || !cmd->in_menu) {
            continue;
        }
        hash ^= cap_im_tg_menu_hash(cmd->id);
        hash *= 16777619U;
        hash ^= cap_im_tg_menu_hash(cmd->desc_en);
        hash *= 16777619U;
        hash ^= cap_im_tg_menu_hash(cmd->desc_ru);
        hash *= 16777619U;
        snprintf(flag, sizeof(flag), "%u", cap_im_tg_command_available(cmd) ? 1U : 0U);
        hash ^= cap_im_tg_menu_hash(flag);
        hash *= 16777619U;
    }
    hash ^= cap_im_tg_menu_hash(cap_im_tg_admin_id());
    return hash;
}

static char *cap_im_tg_menu_chat_scope(void)
{
    const char *admin = cap_im_tg_admin_id();

    if (!admin || !admin[0]) {
        return NULL;
    }
    int needed = snprintf(NULL, 0, "{\"type\":\"chat\",\"chat_id\":%s}", admin);

    if (needed < 0) {
        return NULL;
    }
    char *scope = calloc(1, (size_t)needed + 1);

    if (scope) {
        snprintf(scope, (size_t)needed + 1, "{\"type\":\"chat\",\"chat_id\":%s}", admin);
    }
    return scope;
}

typedef struct {
    bool default_ok;
    bool ru_ok;
    bool en_ok;
    bool chat_ok;
    esp_err_t first_error;
} cap_im_tg_menu_result_t;

static esp_err_t cap_im_tg_menu_publish_once(cap_im_tg_menu_result_t *result)
{
    cJSON *commands_en = NULL;
    cJSON *commands_ru = NULL;
    char *json_en = NULL;
    char *json_ru = NULL;
    char *scope_chat = NULL;
    size_t count_en = 0;
    size_t count_ru = 0;
    esp_err_t err = ESP_OK;

    memset(result, 0, sizeof(*result));
    result->first_error = ESP_OK;

    commands_en = cap_im_tg_menu_build_commands(CAP_IM_TG_LANG_EN, &count_en);
    commands_ru = cap_im_tg_menu_build_commands(CAP_IM_TG_LANG_RU, &count_ru);
    if (!commands_en || !commands_ru) {
        cJSON_Delete(commands_en);
        cJSON_Delete(commands_ru);
        return ESP_ERR_NO_MEM;
    }
    if (count_en == 0 || count_ru == 0) {
        cJSON_Delete(commands_en);
        cJSON_Delete(commands_ru);
        return ESP_ERR_NOT_FOUND;
    }
    json_en = cJSON_PrintUnformatted(commands_en);
    json_ru = cJSON_PrintUnformatted(commands_ru);
    cJSON_Delete(commands_en);
    cJSON_Delete(commands_ru);
    if (!json_en || !json_ru) {
        free(json_en);
        free(json_ru);
        return ESP_ERR_NO_MEM;
    }

    err = cap_im_tg_api_set_my_commands(json_en, NULL, NULL);
    result->default_ok = err == ESP_OK;
    if (err != ESP_OK && result->first_error == ESP_OK) {
        result->first_error = err;
    }
    err = cap_im_tg_api_set_my_commands(json_ru, "ru", NULL);
    result->ru_ok = err == ESP_OK;
    if (err != ESP_OK && result->first_error == ESP_OK) {
        result->first_error = err;
    }
    err = cap_im_tg_api_set_my_commands(json_en, "en", NULL);
    result->en_ok = err == ESP_OK;
    if (err != ESP_OK && result->first_error == ESP_OK) {
        result->first_error = err;
    }

    scope_chat = cap_im_tg_menu_chat_scope();
    if (scope_chat) {
        err = cap_im_tg_api_set_my_commands(json_en, NULL, scope_chat);
        if (err == ESP_OK) {
            err = cap_im_tg_api_set_my_commands(json_ru, "ru", scope_chat);
        }
        result->chat_ok = err == ESP_OK;
        if (err != ESP_OK && result->first_error == ESP_OK) {
            result->first_error = err;
        }
        free(scope_chat);
    }

    s_menu.status.command_count = (uint32_t)count_en;
    free(json_en);
    free(json_ru);
    return result->default_ok && result->ru_ok && result->en_ok ? ESP_OK : result->first_error;
}

static void cap_im_tg_menu_record(const cap_im_tg_menu_result_t *result,
                                  esp_err_t err,
                                  uint32_t signature)
{
    cap_im_tg_menu_status_t *status = &s_menu.status;

    status->last_attempt_ms = cap_im_tg_menu_now_ms();
    status->attempts++;
    status->scope_default = result ? result->default_ok : false;
    status->scope_ru = result ? result->ru_ok : false;
    status->scope_en = result ? result->en_ok : false;
    status->scope_chat = result ? result->chat_ok : false;
    if (err == ESP_OK) {
        status->last_ok = true;
        status->registered_once = true;
        status->last_success_ms = status->last_attempt_ms;
        status->signature = signature;
        status->last_error[0] = '\0';
    } else {
        status->last_ok = false;
        strlcpy(status->last_error, esp_err_to_name(err), sizeof(status->last_error));
        ESP_LOGW(TAG, "Command menu registration failed: %s", status->last_error);
    }
}

static void cap_im_tg_menu_publish(uint32_t signature)
{
    cap_im_tg_menu_result_t result;
    esp_err_t err = ESP_FAIL;

    for (uint32_t attempt = 1; attempt <= CAP_IM_TG_MENU_MAX_ATTEMPTS; attempt++) {
        err = cap_im_tg_menu_publish_once(&result);
        if (err == ESP_OK || s_menu.stop) {
            break;
        }
        if (attempt < CAP_IM_TG_MENU_MAX_ATTEMPTS) {
            vTaskDelay(pdMS_TO_TICKS(CAP_IM_TG_MENU_RETRY_BASE_MS * attempt));
        }
    }
    cap_im_tg_menu_record(&result, err, signature);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Command menu registered: %u commands",
                 (unsigned)s_menu.status.command_count);
    }
}

static void cap_im_tg_menu_task(void *arg)
{
    (void)arg;

    while (!s_menu.stop) {
        vTaskDelay(pdMS_TO_TICKS(CAP_IM_TG_MENU_POLL_MS));
        if (s_menu.stop) {
            break;
        }
        /* Expired interactive menus lose their buttons without a new task. */
        cap_im_tg_ui_expire();

        bool forced = s_menu.force;
        bool requested = s_menu.request || forced;
        bool auto_sync = cap_im_tg_ui_config().auto_register_commands;
        uint32_t signature = 0;

        if (!requested && !auto_sync) {
            continue;
        }
        if (cap_im_tg_menu_now_ms() - s_menu.status.last_attempt_ms < CAP_IM_TG_MENU_MIN_INTERVAL_MS &&
                !forced) {
            continue;
        }
        if (!cap_im_tg_bot_token()[0] || !cap_im_tg_is_started()) {
            s_menu.request = false;
            s_menu.force = false;
            continue;
        }

        signature = cap_im_tg_menu_signature();
        if (!forced && s_menu.status.registered_once && signature == s_menu.status.signature) {
            s_menu.request = false;
            s_menu.force = false;
            continue;
        }

        s_menu.request = false;
        s_menu.force = false;
        cap_im_tg_menu_publish(signature);
    }

    s_menu.task = NULL;
    claw_task_delete(NULL);
}

esp_err_t cap_im_tg_request_command_sync(bool force)
{
    if (!s_menu.task) {
        return ESP_ERR_INVALID_STATE;
    }
    if (force) {
        s_menu.force = true;
    }
    s_menu.request = true;
    return ESP_OK;
}

esp_err_t cap_im_tg_menu_start(void)
{
    if (s_menu.task) {
        return ESP_OK;
    }
    s_menu.stop = false;
    s_menu.request = false;
    s_menu.force = false;
    BaseType_t ok = claw_task_create(&(claw_task_config_t) {
                                         .name = "tg_menu",
                                         .stack_size = CAP_IM_TG_MENU_STACK_SIZE,
                                         .priority = 4,
                                         .core_id = tskNO_AFFINITY,
                                         .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM,
                                     },
                                     cap_im_tg_menu_task,
                                     NULL,
                                     &s_menu.task);
    if (ok != pdPASS) {
        s_menu.task = NULL;
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t cap_im_tg_menu_stop(void)
{
    s_menu.stop = true;
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(3000);

    while (s_menu.task && xTaskGetTickCount() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return s_menu.task ? ESP_ERR_TIMEOUT : ESP_OK;
}

cJSON *cap_im_tg_build_menu_status_json(void)
{
    cJSON *root = cJSON_CreateObject();
    const cap_im_tg_menu_status_t *status = &s_menu.status;

    if (!root) {
        return NULL;
    }
    const char *state = !cap_im_tg_bot_token()[0] ? "disabled"
                        : status->last_ok ? "ok"
                        : status->registered_once ? "failed"
                        : status->last_attempt_ms > 0 ? "failed" : "pending";

    cJSON_AddStringToObject(root, "state", state);
    cJSON_AddBoolToObject(root, "ok", status->last_ok);
    cJSON_AddNumberToObject(root, "attempts", status->attempts);
    cJSON_AddNumberToObject(root, "commands", status->command_count);
    cJSON_AddNumberToObject(root, "last_attempt_ms", (double)status->last_attempt_ms);
    cJSON_AddNumberToObject(root, "last_success_ms", (double)status->last_success_ms);
    cJSON_AddStringToObject(root, "last_error", status->last_error[0] ? status->last_error : "");

    cJSON *scopes = cJSON_CreateObject();

    if (scopes) {
        cJSON_AddBoolToObject(scopes, "default", status->scope_default);
        cJSON_AddBoolToObject(scopes, "ru", status->scope_ru);
        cJSON_AddBoolToObject(scopes, "en", status->scope_en);
        cJSON_AddBoolToObject(scopes, "chat", status->scope_chat);
        cJSON_AddItemToObject(root, "scopes", scopes);
    }

    time_t now = time(NULL);

    if (now > 0) {
        cJSON_AddNumberToObject(root, "device_time", (double)now);
    }
    return root;
}

cJSON *cap_im_tg_build_commands_json(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *list = cJSON_CreateArray();

    if (!root || !list) {
        cJSON_Delete(root);
        cJSON_Delete(list);
        return NULL;
    }
    for (size_t i = 0; i < cap_im_tg_command_count(); i++) {
        const cap_im_tg_command_t *cmd = cap_im_tg_command_at(i);
        cJSON *item;

        if (!cmd) {
            continue;
        }
        item = cJSON_CreateObject();
        if (!item) {
            continue;
        }
        cJSON_AddStringToObject(item, "id", cmd->id);
        cJSON_AddStringToObject(item, "category",
                                cap_im_tg_category_name(cmd->category, CAP_IM_TG_LANG_EN));
        cJSON_AddStringToObject(item, "description_en", cmd->desc_en ? cmd->desc_en : "");
        cJSON_AddStringToObject(item, "description_ru", cmd->desc_ru ? cmd->desc_ru : "");
        cJSON_AddStringToObject(item, "args_en", cmd->args_hint_en ? cmd->args_hint_en : "");
        cJSON_AddStringToObject(item, "args_ru", cmd->args_hint_ru ? cmd->args_hint_ru : "");
        cJSON_AddBoolToObject(item, "available", cap_im_tg_command_available(cmd));
        cJSON_AddBoolToObject(item, "in_menu", cmd->in_menu);
        cJSON_AddBoolToObject(item, "needs_confirm", cmd->needs_confirm);
        cJSON_AddItemToArray(list, item);
    }
    cJSON_AddItemToObject(root, "commands", list);
    cJSON_AddStringToObject(root, "bot_username", cap_im_tg_bot_username());
    cJSON_AddBoolToObject(root, "running", cap_im_tg_is_started());
    cap_im_tg_ui_config_t config = cap_im_tg_ui_config();

    cJSON_AddStringToObject(root, "language",
                            config.language == CAP_IM_TG_LANGUAGE_RU ? "ru"
                            : config.language == CAP_IM_TG_LANGUAGE_EN ? "en" : "auto");
    cJSON_AddBoolToObject(root, "live_progress", config.live_progress);
    cJSON_AddBoolToObject(root, "auto_register_commands", config.auto_register_commands);
    cJSON_AddItemToObject(root, "registration", cap_im_tg_build_menu_status_json());
    return root;
}
