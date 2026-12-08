/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Scheduler commands: /tasks and /remind.
 *
 * Reminders are regular scheduler entries reached through the existing
 * scheduler capabilities. Delivery is a router rule that the Telegram gateway
 * registers once (idempotently), so reminders arrive without waking the LLM.
 */
#include "cap_im_tg_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "claw_event_router.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "cap_im_tg_sched";

#define CAP_IM_TG_SCHED_BUF          2048
#define CAP_IM_TG_SCHED_MAX_ITEMS    10
#define CAP_IM_TG_REMIND_RULE_ID     "telegram_reminder_delivery"
#define CAP_IM_TG_TASK_RULE_ID       "telegram_scheduled_task"
#define CAP_IM_TG_REMIND_DEFAULT_MS  (10 * 60 * 1000LL)
#define CAP_IM_TG_REMIND_ID_PREFIX   "tgrem_"

static const char *cap_im_tg_sched_status_name(cap_im_tg_lang_t lang, const char *status)
{
    if (!status) {
        return "-";
    }
    if (strcmp(status, "scheduled") == 0) {
        return cap_im_tg_tr(lang, "tasks_status_scheduled");
    }
    if (strcmp(status, "paused") == 0) {
        return cap_im_tg_tr(lang, "tasks_status_paused");
    }
    if (strcmp(status, "running") == 0) {
        return cap_im_tg_tr(lang, "tasks_status_running");
    }
    if (strcmp(status, "completed") == 0) {
        return cap_im_tg_tr(lang, "tasks_status_completed");
    }
    if (strcmp(status, "error") == 0) {
        return cap_im_tg_tr(lang, "tasks_status_error");
    }
    if (strcmp(status, "disabled") == 0) {
        return cap_im_tg_tr(lang, "tasks_status_disabled");
    }
    return status;
}

esp_err_t cap_im_tg_scheduler_setup(void)
{
    claw_event_router_rule_t existing = {0};

    if (claw_event_router_get_rule(CAP_IM_TG_REMIND_RULE_ID, &existing) == ESP_OK) {
        claw_event_router_free_rule(&existing);
        return ESP_OK;
    }
    static const char rule_json[] =
        "{\"id\":\"" CAP_IM_TG_REMIND_RULE_ID "\","
        "\"description\":\"Deliver reminders created with /remind to the Telegram admin chat.\","
        "\"enabled\":true,\"consume_on_match\":true,"
        "\"ack\":\"telegram reminder delivered\","
        "\"match\":{\"event_type\":\"telegram_reminder\"},"
        "\"actions\":[{\"type\":\"send_message\",\"input\":{"
        "\"event_type\":\"out_message\",\"channel\":\"telegram\","
        "\"chat_id\":\"{{event.chat_id}}\",\"message\":\"{{event.text}}\"}}]}";
    esp_err_t err = claw_event_router_add_rule_json(rule_json);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Registered Telegram reminder delivery rule");
    } else {
        ESP_LOGW(TAG, "Could not register reminder rule: %s", esp_err_to_name(err));
    }

    /* Scheduled tasks run the instruction through the agent and deliver the
     * answer to the same chat. */
    if (claw_event_router_get_rule(CAP_IM_TG_TASK_RULE_ID, &existing) == ESP_OK) {
        claw_event_router_free_rule(&existing);
    } else {
        static const char task_rule_json[] =
            "{\"id\":\"" CAP_IM_TG_TASK_RULE_ID "\","
            "\"description\":\"Run tasks created with /schedule through the agent.\","
            "\"enabled\":true,\"consume_on_match\":true,"
            "\"ack\":\"telegram scheduled task started\","
            "\"match\":{\"event_type\":\"telegram_task\"},"
            "\"actions\":[{\"type\":\"run_agent\",\"input\":{"
            "\"target_channel\":\"telegram\",\"session_policy\":\"trigger\"}}]}";
        esp_err_t task_err = claw_event_router_add_rule_json(task_rule_json);

        if (task_err == ESP_OK) {
            ESP_LOGI(TAG, "Registered Telegram scheduled-task rule");
        } else {
            ESP_LOGW(TAG, "Could not register scheduled-task rule: %s",
                     esp_err_to_name(task_err));
        }
    }
    return err;
}

static cJSON *cap_im_tg_sched_list(void)
{
    char output[CAP_IM_TG_SCHED_BUF * 2] = {0};
    cJSON *root;

    if (cap_im_tg_call_cap("scheduler_list", "{}", output, sizeof(output)) != ESP_OK) {
        return NULL;
    }
    const char *json = strchr(output, '[');

    if (!json) {
        return NULL;
    }
    root = cJSON_Parse(json);
    if (!cJSON_IsArray(root)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

static cJSON *cap_im_tg_sched_get(const char *id)
{
    char input[128];
    char output[CAP_IM_TG_SCHED_BUF] = {0};
    cJSON *root;
    esp_err_t err;

    snprintf(input, sizeof(input), "{\"id\":\"%s\"}", id);
    err = cap_im_tg_call_cap("scheduler_get", input, output, sizeof(output));
    if (err != ESP_OK) {
        return NULL;
    }
    const char *json = strchr(output, '{');

    if (!json) {
        return NULL;
    }
    root = cJSON_Parse(json);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

static void cap_im_tg_sched_send_details(const cap_im_tg_cmd_ctx_t *ctx,
                                         const char *id,
                                         const char *note)
{
    cJSON *snapshot;
    char text[640];
    char next[32];

    if (!id || !id[0]) {
        (void)cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "task_missing"));
        return;
    }
    snapshot = cap_im_tg_sched_get(id);
    if (!snapshot) {
        (void)cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "task_missing"));
        return;
    }
    const char *status = cJSON_GetStringValue(cJSON_GetObjectItem(snapshot, "status"));
    cJSON *next_json = cJSON_GetObjectItem(snapshot, "next_fire_ms");
    cJSON *runs_json = cJSON_GetObjectItem(snapshot, "run_count");
    cJSON *item_text = cJSON_GetObjectItem(snapshot, "text");

    if (cJSON_IsNumber(next_json) && next_json->valuedouble > 0) {
        cap_im_tg_format_clock((int64_t)(next_json->valuedouble / 1000.0), next, sizeof(next));
    } else {
        strlcpy(next, "-", sizeof(next));
    }
    cap_im_tg_fmt(text, sizeof(text), ctx->lang, "task_details",
                  id,
                  cJSON_IsString(item_text) ? item_text->valuestring : "",
                  cap_im_tg_sched_status_name(ctx->lang, status),
                  next,
                  cJSON_IsNumber(runs_json) ? (int)runs_json->valuedouble : 0);
    cJSON_Delete(snapshot);
    if (note && note[0]) {
        size_t used = strlen(text);

        snprintf(text + used, sizeof(text) - used, "\n\n%s", note);
    }

    cJSON *keyboard = cap_im_tg_kb_new();

    if (keyboard) {
        static const struct {
            const char *verb;
            const char *label;
        } actions[] = {
            { "p", "btn_pause" },
            { "r", "btn_resume" },
            { "del", "btn_delete" },
        };
        for (size_t i = 0; i < sizeof(actions) / sizeof(actions[0]); i++) {
            char token[16];
            char data[32];

            if (cap_im_tg_cb_store("task", id, CAP_IM_TG_MENU_TTL_MS, false,
                                   token, sizeof(token)) != ESP_OK) {
                continue;
            }
            snprintf(data, sizeof(data), "sch:%s:%s", actions[i].verb, token);
            (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, actions[i].label), data);
        }
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, "btn_back"), "sch:list");
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, "btn_close"), "dlg:close");
    }
    char *markup = keyboard ? cap_im_tg_kb_finish(keyboard) : NULL;

    (void)cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_MENU, text, markup);
    free(markup);
}

static bool cap_im_tg_sched_call(const char *cap, const char *id, char *output, size_t size)
{
    char input[128];

    snprintf(input, sizeof(input), "{\"id\":\"%s\"}", id);
    return cap_im_tg_call_cap(cap, input, output, size) == ESP_OK;
}

esp_err_t cap_im_tg_cmd_tasks(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *args = cap_im_tg_trim(ctx->args);
    char action[16] = {0};
    const char *id = "";

    if (args[0]) {
        const char *cursor = args;
        size_t len = 0;

        while (cursor[len] && cursor[len] != ' ' && len + 1 < sizeof(action)) {
            len++;
        }
        memcpy(action, cursor, len);
        action[len] = '\0';
        id = cap_im_tg_trim(cursor + len);
    }

    if (action[0] && strcmp(action, "details") == 0) {
        cap_im_tg_sched_send_details(ctx, id, NULL);
        return ESP_OK;
    }
    if (action[0] && (strcmp(action, "pause") == 0 || strcmp(action, "resume") == 0)) {
        char output[256];
        char text[192];
        bool ok = cap_im_tg_sched_call(strcmp(action, "pause") == 0 ?
                                       "scheduler_pause" : "scheduler_resume",
                                       id, output, sizeof(output));

        if (!ok) {
            cap_im_tg_fmt(text, sizeof(text), ctx->lang, "task_action_failed", output);
            /* Keep the menu: the action can be retried from it. */
            cap_im_tg_sched_send_details(ctx, id, text);
            return ESP_OK;
        }
        /* The details menu shows the new state immediately. */
        cap_im_tg_sched_send_details(ctx, id, NULL);
        return ESP_OK;
    }
    if (action[0] && strcmp(action, "delete") == 0) {
        if (!id[0]) {
            return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "task_missing"));
        }
        if (!ctx->confirmed) {
            char token[16];
            char data[32];
            char question[256];
            char payload[96];
            cJSON *keyboard = cap_im_tg_kb_new();

            snprintf(payload, sizeof(payload), "delete %s", id);
            if (!keyboard ||
                    cap_im_tg_confirm_create("tasks", payload, token, sizeof(token)) != ESP_OK) {
                cJSON_Delete(keyboard);
                return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "err_generic"));
            }
            snprintf(data, sizeof(data), "cfm:%s", token);
            (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, "btn_delete"), data);
            (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, "btn_cancel"), "dlg:cancel");
            char *markup = cap_im_tg_kb_finish(keyboard);

            cap_im_tg_fmt(question, sizeof(question), ctx->lang, "task_delete_confirm", id);
            esp_err_t err = cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_CONFIRM,
                                              question, markup);

            free(markup);
            return err;
        }
        char output[256];
        char text[192];

        if (!cap_im_tg_sched_call("scheduler_remove", id, output, sizeof(output))) {
            cap_im_tg_fmt(text, sizeof(text), ctx->lang, "task_action_failed", output);
            return cap_im_tg_ui_close(ctx, text);
        }
        return cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, "task_deleted"));
    }

    cJSON *root = cap_im_tg_sched_list();
    char *text;
    size_t used = 0;

    if (!root) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "tasks_failed"));
    }
    int total = cJSON_GetArraySize(root);

    if (total == 0) {
        cJSON_Delete(root);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "tasks_empty"));
    }
    text = calloc(1, CAP_IM_TG_SCHED_BUF);
    if (!text) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    cap_im_tg_fmt(text, CAP_IM_TG_SCHED_BUF, ctx->lang, "tasks_title", total);
    used = strlen(text);
    cJSON *item = NULL;
    int shown = 0;
    cJSON *keyboard = cap_im_tg_kb_new();

    cJSON_ArrayForEach(item, root) {
        const char *id_value = cJSON_GetStringValue(cJSON_GetObjectItem(item, "id"));
        const char *status = cJSON_GetStringValue(cJSON_GetObjectItem(item, "status"));
        const char *item_text = cJSON_GetStringValue(cJSON_GetObjectItem(item, "text"));
        cJSON *next_json = cJSON_GetObjectItem(item, "next_fire_ms");
        char next[32] = "-";
        char line[256];

        if (!id_value || shown >= CAP_IM_TG_SCHED_MAX_ITEMS) {
            continue;
        }
        if (cJSON_IsNumber(next_json) && next_json->valuedouble > 0) {
            cap_im_tg_format_clock((int64_t)(next_json->valuedouble / 1000.0), next, sizeof(next));
        }
        snprintf(line, sizeof(line), "\n• %s [%s] %s",
                 id_value,
                 cap_im_tg_sched_status_name(ctx->lang, status),
                 next);
        if (item_text && item_text[0]) {
            size_t line_len = strlen(line);

            snprintf(line + line_len, sizeof(line) - line_len, " — %s", item_text);
        }
        if (used + strlen(line) + 8 < CAP_IM_TG_SCHED_BUF) {
            snprintf(text + used, CAP_IM_TG_SCHED_BUF - used, "%s", line);
            used = strlen(text);
        }
        if (keyboard) {
            char token[16];
            char data[32];

            if (cap_im_tg_cb_store("task", id_value, CAP_IM_TG_MENU_TTL_MS, false,
                                   token, sizeof(token)) == ESP_OK) {
                snprintf(data, sizeof(data), "sch:det:%s", token);
                char label[72];

                snprintf(label, sizeof(label), "%s %s",
                         cap_im_tg_tr(ctx->lang, "btn_details"), id_value);
                label[sizeof(label) - 1] = '\0';
                (void)cap_im_tg_kb_add(keyboard, label, data);
            }
        }
        shown++;
    }
    cJSON_Delete(root);
    if (keyboard) {
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, "btn_close"), "dlg:close");
    }
    char *markup = keyboard ? cap_im_tg_kb_finish(keyboard) : NULL;
    esp_err_t err = cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_MENU, text, markup);

    free(markup);
    free(text);
    return err;
}

esp_err_t cap_im_tg_cmd_remind(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *cursor = cap_im_tg_trim(ctx->args);
    int64_t delay_ms = CAP_IM_TG_REMIND_DEFAULT_MS;
    char text[1024];
    time_t now = time(NULL);
    bool wall_clock;

    if (!cap_im_tg_ui_config().notifications) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "remind_disabled"));
    }
    if (!cursor[0]) {
        cap_im_tg_pending_set(CAP_IM_TG_PENDING_REMIND);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "remind_prompt"));
    }
    if (strncasecmp(cursor, "in ", 3) == 0) {
        cursor = cap_im_tg_trim(cursor + 3);
    }
    if (!cap_im_tg_parse_delay(&cursor, &delay_ms)) {
        delay_ms = CAP_IM_TG_REMIND_DEFAULT_MS;
    }
    cursor = cap_im_tg_trim(cursor);
    if (!cursor[0]) {
        cap_im_tg_pending_set(CAP_IM_TG_PENDING_REMIND);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "remind_prompt"));
    }
    if (strlen(cursor) > 250) {
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, "err_too_long", 250);
        return cap_im_tg_reply(ctx, text);
    }
    (void)cap_im_tg_scheduler_setup();

    wall_clock = now > 1735689600; /* 2025-01-01 */
    cJSON *item = cJSON_CreateObject();
    cJSON *args = cJSON_CreateObject();
    char id[48];
    char *item_json;
    char *input_json;
    char output[512];

    if (!item || !args) {
        cJSON_Delete(item);
        cJSON_Delete(args);
        return ESP_ERR_NO_MEM;
    }
    snprintf(id, sizeof(id), "%s%lld",
             CAP_IM_TG_REMIND_ID_PREFIX, (long long)(esp_timer_get_time() / 1000000LL));
    cJSON_AddStringToObject(item, "id", id);
    cJSON_AddBoolToObject(item, "enabled", true);
    if (wall_clock) {
        cJSON_AddStringToObject(item, "kind", "once");
        cJSON_AddNumberToObject(item, "start_at_ms",
                                (double)((double)now * 1000.0 + (double)delay_ms));
    } else {
        cJSON_AddStringToObject(item, "kind", "interval");
        cJSON_AddNumberToObject(item, "interval_ms", (double)delay_ms);
    }
    cJSON_AddNumberToObject(item, "max_runs", 1);
    cJSON_AddStringToObject(item, "event_type", "telegram_reminder");
    cJSON_AddStringToObject(item, "event_key", id);
    cJSON_AddStringToObject(item, "source_channel", "telegram");
    cJSON_AddStringToObject(item, "chat_id", cap_im_tg_admin_id());
    cJSON_AddStringToObject(item, "content_type", "text");
    cJSON_AddStringToObject(item, "session_policy", "nosave");
    cJSON_AddStringToObject(item, "text", cursor);

    item_json = cJSON_PrintUnformatted(item);
    cJSON_Delete(item);
    if (!item_json) {
        cJSON_Delete(args);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(args, "schedule_json", item_json);
    free(item_json);
    input_json = cJSON_PrintUnformatted(args);
    cJSON_Delete(args);
    if (!input_json) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = cap_im_tg_call_cap("scheduler_add", input_json, output, sizeof(output));

    free(input_json);
    if (err != ESP_OK) {
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, "remind_failed", esp_err_to_name(err));
        return cap_im_tg_reply(ctx, text);
    }
    char when[48];

    if (wall_clock) {
        cap_im_tg_format_clock((int64_t)now + delay_ms / 1000, when, sizeof(when));
    } else {
        cap_im_tg_format_duration(delay_ms / 1000, when, sizeof(when));
    }
    cap_im_tg_fmt(text, sizeof(text), ctx->lang, "remind_created", when);
    return cap_im_tg_reply(ctx, text);
}

void cap_im_tg_cmd_sched_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                  const char *verb,
                                  const char *arg)
{
    char id[64];

    if (!ctx || !verb || !arg) {
        return;
    }
    if (strcmp(verb, "det") == 0) {
        if (cap_im_tg_cb_lookup("task", arg, id, sizeof(id)) != CAP_IM_TG_CB_OK) {
            (void)cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "pending_expired"));
            return;
        }
        cap_im_tg_sched_send_details(ctx, id, NULL);
        return;
    }
    if (strcmp(verb, "p") == 0 || strcmp(verb, "r") == 0 || strcmp(verb, "del") == 0) {
        cap_im_tg_cmd_ctx_t sub = *ctx;
        char action[96];

        if (cap_im_tg_cb_lookup("task", arg, id, sizeof(id)) != CAP_IM_TG_CB_OK) {
            (void)cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "pending_expired"));
            return;
        }
        snprintf(action, sizeof(action), "%s %s",
                 verb[0] == 'p' ? "pause" : verb[0] == 'r' ? "resume" : "delete",
                 id);
        sub.args = action;
        (void)cap_im_tg_cmd_tasks(&sub);
        return;
    }
    cap_im_tg_schedule_callback(ctx, verb, arg);
}
