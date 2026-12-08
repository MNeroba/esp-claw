/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Scheduling commands: /schedule, /task_run, /task_edit, /notifications.
 *
 * Everything is stored by the existing scheduler capability. Tasks created
 * here publish a `telegram_task` event; the gateway registers one router rule
 * that runs the instruction through the agent and delivers the answer to the
 * same chat.
 */
#include "cap_im_tg_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "cap_im_tg_sched2";

#define CAP_IM_TG_SCHED2_JSON_MAX   4096
#define CAP_IM_TG_SCHED2_TEXT_MAX   256
#define CAP_IM_TG_SCHED2_CRON_MAX   32
#define CAP_IM_TG_SCHED2_ID_MAX     48
#define CAP_IM_TG_SCHED2_MAX_LIST   10

typedef enum {
    TG_SCHED_ONCE = 0,
    TG_SCHED_DAILY,
    TG_SCHED_WEEKLY,
    TG_SCHED_EVERY,
} tg_sched_kind_t;

typedef struct {
    tg_sched_kind_t kind;
    int64_t start_ms;
    int64_t interval_ms;
    char cron[CAP_IM_TG_SCHED2_CRON_MAX];
    char text[CAP_IM_TG_SCHED2_TEXT_MAX];
} tg_sched_spec_t;

static tg_sched_kind_t s_pending_kind;
static char s_edit_id[CAP_IM_TG_SCHED2_ID_MAX];

static bool cap_im_tg_sched_parse_kind(const char *text, tg_sched_kind_t *out)
{
    if (!text || !out) {
        return false;
    }
    if (strcmp(text, "once") == 0) {
        *out = TG_SCHED_ONCE;
    } else if (strcmp(text, "daily") == 0) {
        *out = TG_SCHED_DAILY;
    } else if (strcmp(text, "weekly") == 0) {
        *out = TG_SCHED_WEEKLY;
    } else if (strcmp(text, "every") == 0 || strcmp(text, "interval") == 0) {
        *out = TG_SCHED_EVERY;
    } else {
        return false;
    }
    return true;
}

static bool cap_im_tg_sched_parse_hhmm(const char **cursor, int *hour, int *minute)
{
    const char *text = cap_im_tg_trim(*cursor);
    int h = 0;
    int m = 0;
    int digits = 0;

    while (digits < 2 && isdigit((unsigned char)text[digits])) {
        h = h * 10 + (text[digits] - '0');
        digits++;
    }
    if (digits == 0 || text[digits] != ':') {
        return false;
    }
    text += digits + 1;
    if (!isdigit((unsigned char)text[0]) || !isdigit((unsigned char)text[1]) ||
            (text[2] && isdigit((unsigned char)text[2]))) {
        return false;
    }
    m = (text[0] - '0') * 10 + (text[1] - '0');
    if (h > 23 || m > 59) {
        return false;
    }
    *hour = h;
    *minute = m;
    *cursor = text + 2;
    return true;
}

static int cap_im_tg_sched_weekday(const char *token)
{
    static const char *const names[] = { "sun", "mon", "tue", "wed", "thu", "fri", "sat" };

    for (int i = 0; i < 7; i++) {
        if (strcasecmp(token, names[i]) == 0) {
            return i;
        }
    }
    return -1;
}

static int64_t cap_im_tg_sched_next_occurrence(int hour, int minute)
{
    time_t now = time(NULL);
    struct tm local = {0};

    localtime_r(&now, &local);
    local.tm_hour = hour;
    local.tm_min = minute;
    local.tm_sec = 0;
    time_t candidate = mktime(&local);

    if (candidate <= now) {
        local.tm_mday += 1;
        candidate = mktime(&local);
    }
    return (int64_t)candidate * 1000;
}

static bool cap_im_tg_sched_parse_once(const char **cursor, tg_sched_spec_t *spec)
{
    const char *text = cap_im_tg_trim(*cursor);
    struct tm local = {0};
    int year = 0;
    int month = 0;
    int day = 0;

    /* Optional absolute date: YYYY-MM-DD */
    if (isdigit((unsigned char)text[0]) && isdigit((unsigned char)text[1]) &&
            isdigit((unsigned char)text[2]) && isdigit((unsigned char)text[3]) &&
            text[4] == '-') {
        if (sscanf(text, "%d-%d-%d", &year, &month, &day) != 3) {
            return false;
        }
        const char *after = strchr(text, ' ');
        if (!after) {
            return false;
        }
        text = cap_im_tg_trim(after);
        int hour = 0;
        int minute = 0;
        const char *time_cursor = text;

        if (!cap_im_tg_sched_parse_hhmm(&time_cursor, &hour, &minute)) {
            return false;
        }
        local.tm_year = year - 1900;
        local.tm_mon = month - 1;
        local.tm_mday = day;
        local.tm_hour = hour;
        local.tm_min = minute;
        local.tm_isdst = -1;
        spec->start_ms = (int64_t)mktime(&local) * 1000;
        *cursor = time_cursor;
    } else {
        int hour = 0;
        int minute = 0;

        if (!cap_im_tg_sched_parse_hhmm(&text, &hour, &minute)) {
            return false;
        }
        spec->start_ms = cap_im_tg_sched_next_occurrence(hour, minute);
        *cursor = text;
    }
    spec->kind = TG_SCHED_ONCE;
    return true;
}

static bool cap_im_tg_sched_parse_daily(const char **cursor, tg_sched_spec_t *spec)
{
    const char *text = cap_im_tg_trim(*cursor);
    int hour = 0;
    int minute = 0;

    if (!cap_im_tg_sched_parse_hhmm(&text, &hour, &minute)) {
        return false;
    }
    snprintf(spec->cron, sizeof(spec->cron), "%d %d * * *", minute, hour);
    spec->kind = TG_SCHED_DAILY;
    *cursor = text;
    return true;
}

static bool cap_im_tg_sched_parse_weekly(const char **cursor, tg_sched_spec_t *spec)
{
    const char *text = cap_im_tg_trim(*cursor);
    char weekday[8];
    size_t len = 0;
    int hour = 0;
    int minute = 0;

    while (text[len] && !isspace((unsigned char)text[len]) && len + 1 < sizeof(weekday)) {
        weekday[len] = text[len];
        len++;
    }
    weekday[len] = '\0';
    if (len == 0) {
        return false;
    }
    int day = cap_im_tg_sched_weekday(weekday);

    if (day < 0) {
        return false;
    }
    text = cap_im_tg_trim(text + len);
    if (!cap_im_tg_sched_parse_hhmm(&text, &hour, &minute)) {
        return false;
    }
    snprintf(spec->cron, sizeof(spec->cron), "%d %d * * %d", minute, hour, day);
    spec->kind = TG_SCHED_WEEKLY;
    *cursor = text;
    return true;
}

static bool cap_im_tg_sched_parse_every(const char **cursor, tg_sched_spec_t *spec)
{
    const char *text = cap_im_tg_trim(*cursor);
    int64_t interval_ms = 0;

    if (!cap_im_tg_parse_delay(&text, &interval_ms)) {
        return false;
    }
    spec->kind = TG_SCHED_EVERY;
    spec->interval_ms = interval_ms;
    *cursor = text;
    return true;
}

static bool cap_im_tg_sched_parse(tg_sched_kind_t kind,
                                  const char *details,
                                  bool require_text,
                                  tg_sched_spec_t *spec,
                                  char *err,
                                  size_t err_size)
{
    const char *cursor = details;
    bool ok;

    memset(spec, 0, sizeof(*spec));
    spec->kind = kind;
    switch (kind) {
    case TG_SCHED_DAILY:
        ok = cap_im_tg_sched_parse_daily(&cursor, spec);
        break;
    case TG_SCHED_WEEKLY:
        ok = cap_im_tg_sched_parse_weekly(&cursor, spec);
        break;
    case TG_SCHED_EVERY:
        ok = cap_im_tg_sched_parse_every(&cursor, spec);
        break;
    case TG_SCHED_ONCE:
    default:
        ok = cap_im_tg_sched_parse_once(&cursor, spec);
        break;
    }
    if (!ok) {
        snprintf(err, err_size, "%s", cap_im_tg_tr(cap_im_tg_lang_current(), "schedule_bad_time"));
        return false;
    }
    cursor = cap_im_tg_trim(cursor);
    if (!cursor[0]) {
        if (!require_text) {
            return true;
        }
        snprintf(err, err_size, "%s", cap_im_tg_tr(cap_im_tg_lang_current(), "schedule_empty_text"));
        return false;
    }
    if (strlen(cursor) >= sizeof(spec->text)) {
        snprintf(err, err_size, "%s", cap_im_tg_tr(cap_im_tg_lang_current(), "schedule_text_long"));
        return false;
    }
    strlcpy(spec->text, cursor, sizeof(spec->text));
    return true;
}

static cJSON *cap_im_tg_sched_build_item(const tg_sched_spec_t *spec, const char *id)
{
    cJSON *item = cJSON_CreateObject();

    if (!item) {
        return NULL;
    }
    cJSON_AddStringToObject(item, "id", id);
    cJSON_AddBoolToObject(item, "enabled", true);
    cJSON_AddNumberToObject(item, "max_runs", spec->kind == TG_SCHED_ONCE ? 1 : 0);
    switch (spec->kind) {
    case TG_SCHED_DAILY:
    case TG_SCHED_WEEKLY:
        cJSON_AddStringToObject(item, "kind", "cron");
        cJSON_AddStringToObject(item, "cron_expr", spec->cron);
        break;
    case TG_SCHED_EVERY:
        cJSON_AddStringToObject(item, "kind", "interval");
        cJSON_AddNumberToObject(item, "interval_ms", (double)spec->interval_ms);
        break;
    case TG_SCHED_ONCE:
    default:
        cJSON_AddStringToObject(item, "kind", "once");
        cJSON_AddNumberToObject(item, "start_at_ms", (double)spec->start_ms);
        break;
    }
    cJSON_AddStringToObject(item, "event_type", "telegram_task");
    cJSON_AddStringToObject(item, "event_key", id);
    cJSON_AddStringToObject(item, "source_channel", "telegram");
    cJSON_AddStringToObject(item, "chat_id", cap_im_tg_admin_id());
    cJSON_AddStringToObject(item, "content_type", "text");
    cJSON_AddStringToObject(item, "session_policy", "trigger");
    cJSON_AddStringToObject(item, "text", spec->text);
    cJSON_AddStringToObject(item, "payload_json", "{}");
    return item;
}

static esp_err_t cap_im_tg_sched_add(const tg_sched_spec_t *spec, char *id_out, size_t id_size)
{
    char id[CAP_IM_TG_SCHED2_ID_MAX];
    cJSON *item;
    char *item_json;
    char *input_json;
    cJSON *input;
    char output[512];

    snprintf(id, sizeof(id), "tgtask_%lld",
             (long long)(esp_timer_get_time() / 1000000LL));
    item = cap_im_tg_sched_build_item(spec, id);
    if (!item) {
        return ESP_ERR_NO_MEM;
    }
    item_json = cJSON_PrintUnformatted(item);
    cJSON_Delete(item);
    if (!item_json) {
        return ESP_ERR_NO_MEM;
    }
    input = cJSON_CreateObject();
    if (!input) {
        free(item_json);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(input, "schedule_json", item_json);
    free(item_json);
    input_json = cJSON_PrintUnformatted(input);
    cJSON_Delete(input);
    if (!input_json) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = cap_im_tg_call_cap("scheduler_add", input_json, output, sizeof(output));

    free(input_json);
    if (err == ESP_OK && id_out && id_size > 0) {
        strlcpy(id_out, id, id_size);
    }
    return err;
}

static bool cap_im_tg_sched_next_run(const char *id, char *out, size_t size)
{
    char input[96];
    char *output = calloc(1, 1024);
    bool ok = false;

    if (!output) {
        return false;
    }
    snprintf(input, sizeof(input), "{\"id\":\"%s\"}", id);
    if (cap_im_tg_call_cap("scheduler_get", input, output, 1024) == ESP_OK) {
        const char *json = strchr(output, '{');
        cJSON *root = json ? cJSON_Parse(json) : NULL;
        cJSON *next = root ? cJSON_GetObjectItem(root, "next_fire_ms") : NULL;

        if (cJSON_IsNumber(next) && next->valuedouble > 0) {
            cap_im_tg_format_clock((int64_t)(next->valuedouble / 1000.0), out, size);
            ok = true;
        } else if (root) {
            cJSON *cron = cJSON_GetObjectItem(root, "cron_expr");
            const char *expr = cJSON_GetStringValue(cron);

            if (expr && expr[0]) {
                strlcpy(out, expr, size);
                ok = true;
            }
        }
        cJSON_Delete(root);
    }
    free(output);
    return ok;
}

static esp_err_t cap_im_tg_sched_create(const cap_im_tg_cmd_ctx_t *ctx,
                                        tg_sched_kind_t kind,
                                        const char *details)
{
    tg_sched_spec_t spec;
    char err[160];
    char id[CAP_IM_TG_SCHED2_ID_MAX] = {0};
    char next[40] = "-";
    char reply[384];
    time_t now = time(NULL);

    if (!cap_im_tg_sched_parse(kind, details, true, &spec, err, sizeof(err))) {
        return cap_im_tg_ui_close(ctx, err);
    }
    if (kind != TG_SCHED_EVERY && now < 1735689600) {
        return cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, "schedule_no_clock"));
    }
    (void)cap_im_tg_scheduler_setup();
    esp_err_t err_code = cap_im_tg_sched_add(&spec, id, sizeof(id));

    if (err_code != ESP_OK) {
        cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, "schedule_failed",
                      esp_err_to_name(err_code));
        return cap_im_tg_ui_close(ctx, reply);
    }
    if (!cap_im_tg_sched_next_run(id, next, sizeof(next))) {
        strlcpy(next, "-", sizeof(next));
    }
    cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, "schedule_created", id, next);
    size_t used = strlen(reply);

    snprintf(reply + used, sizeof(reply) - used, "\n%s",
             cap_im_tg_tr(ctx->lang, "schedule_list_hint"));
    return cap_im_tg_ui_close(ctx, reply);
}

esp_err_t cap_im_tg_cmd_schedule(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *args = cap_im_tg_trim(ctx->args);
    char kind_text[16] = {0};
    size_t len = 0;

    if (ctx->from_pending) {
        return cap_im_tg_sched_create(ctx, s_pending_kind, args);
    }
    if (!args[0]) {
        cJSON *keyboard = cap_im_tg_kb_new();
        char *markup;

        if (!keyboard) {
            return ESP_ERR_NO_MEM;
        }
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, "btn_once"), "sch:new:once");
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, "btn_daily"), "sch:new:daily");
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, "btn_weekly"), "sch:new:weekly");
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, "btn_every"), "sch:new:every");
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, "btn_close"), "dlg:close");
        markup = cap_im_tg_kb_finish(keyboard);
        esp_err_t err = cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_MENU,
                                          cap_im_tg_tr(ctx->lang, "schedule_choose"),
                                          markup);
        free(markup);
        return err;
    }
    while (args[len] && !isspace((unsigned char)args[len]) && len + 1 < sizeof(kind_text)) {
        kind_text[len] = args[len];
        len++;
    }
    kind_text[len] = '\0';
    tg_sched_kind_t kind;

    if (!cap_im_tg_sched_parse_kind(kind_text, &kind)) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "schedule_usage"));
    }
    return cap_im_tg_sched_create(ctx, kind, cap_im_tg_trim(args + len));
}

static esp_err_t cap_im_tg_sched_trigger(const cap_im_tg_cmd_ctx_t *ctx, const char *id)
{
    char input[128];
    char output[512];
    char reply[192];

    snprintf(input, sizeof(input), "{\"id\":\"%s\"}", id);
    esp_err_t err = cap_im_tg_call_cap("scheduler_trigger_now", input, output, sizeof(output));

    if (err != ESP_OK) {
        cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, "task_run_failed", esp_err_to_name(err));
        return cap_im_tg_ui_close(ctx, reply);
    }
    cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, "task_run_started", id);
    return cap_im_tg_ui_close(ctx, reply);
}

esp_err_t cap_im_tg_cmd_task_run(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *id = cap_im_tg_trim(ctx->args);

    if (id[0]) {
        return cap_im_tg_sched_trigger(ctx, id);
    }

    /* No id: show the runnable tasks as buttons. */
    char *output = calloc(1, CAP_IM_TG_SCHED2_JSON_MAX * 2);
    char *text = calloc(1, CAP_IM_TG_SCHED2_JSON_MAX);
    cJSON *keyboard = cap_im_tg_kb_new();

    if (!output || !text || !keyboard) {
        free(output);
        free(text);
        cJSON_Delete(keyboard);
        return ESP_ERR_NO_MEM;
    }
    if (cap_im_tg_call_cap("scheduler_list", "{}", output, CAP_IM_TG_SCHED2_JSON_MAX * 2) != ESP_OK) {
        free(output);
        free(text);
        cJSON_Delete(keyboard);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "tasks_failed"));
    }
    const char *json = strchr(output, '[');
    cJSON *root = json ? cJSON_Parse(json) : NULL;

    free(output);
    if (!cJSON_IsArray(root) || cJSON_GetArraySize(root) == 0) {
        cJSON_Delete(root);
        free(text);
        cJSON_Delete(keyboard);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "tasks_empty"));
    }
    snprintf(text, CAP_IM_TG_SCHED2_JSON_MAX, "%s", cap_im_tg_tr(ctx->lang, "task_run_choose"));
    size_t used = strlen(text);
    cJSON *item = NULL;
    int shown = 0;

    cJSON_ArrayForEach(item, root) {
        const char *id_value = cJSON_GetStringValue(cJSON_GetObjectItem(item, "id"));
        const char *item_text = cJSON_GetStringValue(cJSON_GetObjectItem(item, "text"));
        char token[16];
        char data[32];

        if (!id_value || shown >= CAP_IM_TG_SCHED2_MAX_LIST) {
            continue;
        }
        if (used + 80 < CAP_IM_TG_SCHED2_JSON_MAX) {
            snprintf(text + used, CAP_IM_TG_SCHED2_JSON_MAX - used, "\n• %s — %.60s",
                     id_value, item_text ? item_text : "");
            used = strlen(text);
        }
        if (cap_im_tg_cb_store("task", id_value, CAP_IM_TG_MENU_TTL_MS, false,
                               token, sizeof(token)) == ESP_OK) {
            snprintf(data, sizeof(data), "sch:run:%s", token);
            (void)cap_im_tg_kb_add(keyboard, id_value, data);
        }
        shown++;
    }
    cJSON_Delete(root);
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, "btn_close"), "dlg:close");
    char *markup = cap_im_tg_kb_finish(keyboard);
    esp_err_t err = cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_MENU, text, markup);

    free(markup);
    free(text);
    return err;
}

static esp_err_t cap_im_tg_sched_update(const cap_im_tg_cmd_ctx_t *ctx,
                                        const char *id,
                                        const tg_sched_spec_t *spec,
                                        const char *new_text)
{
    char input[96];
    char *output = calloc(1, CAP_IM_TG_SCHED2_JSON_MAX);
    char *item_json = NULL;
    char *request_json = NULL;
    char reply[192];
    cJSON *root = NULL;
    cJSON *request = NULL;
    esp_err_t err;

    if (!output) {
        return ESP_ERR_NO_MEM;
    }
    snprintf(input, sizeof(input), "{\"id\":\"%s\"}", id);
    err = cap_im_tg_call_cap("scheduler_get", input, output, CAP_IM_TG_SCHED2_JSON_MAX);
    if (err != ESP_OK) {
        free(output);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "task_edit_missing"));
    }
    const char *json = strchr(output, '{');
    root = json ? cJSON_Parse(json) : NULL;
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        free(output);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "task_edit_missing"));
    }
    if (new_text) {
        cJSON_DeleteItemFromObjectCaseSensitive(root, "text");
        cJSON_AddStringToObject(root, "text", new_text);
    }
    if (spec) {
        cJSON_DeleteItemFromObjectCaseSensitive(root, "kind");
        cJSON_DeleteItemFromObjectCaseSensitive(root, "cron_expr");
        cJSON_DeleteItemFromObjectCaseSensitive(root, "interval_ms");
        cJSON_DeleteItemFromObjectCaseSensitive(root, "start_at_ms");
        cJSON_DeleteItemFromObjectCaseSensitive(root, "end_at_ms");
        switch (spec->kind) {
        case TG_SCHED_DAILY:
        case TG_SCHED_WEEKLY:
            cJSON_AddStringToObject(root, "kind", "cron");
            cJSON_AddStringToObject(root, "cron_expr", spec->cron);
            cJSON_AddNumberToObject(root, "max_runs", 0);
            break;
        case TG_SCHED_EVERY:
            cJSON_AddStringToObject(root, "kind", "interval");
            cJSON_AddNumberToObject(root, "interval_ms", (double)spec->interval_ms);
            cJSON_AddNumberToObject(root, "max_runs", 0);
            break;
        case TG_SCHED_ONCE:
        default:
            cJSON_AddStringToObject(root, "kind", "once");
            cJSON_AddNumberToObject(root, "start_at_ms", (double)spec->start_ms);
            cJSON_AddNumberToObject(root, "max_runs", 1);
            break;
        }
    }
    item_json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!item_json) {
        return ESP_ERR_NO_MEM;
    }
    request = cJSON_CreateObject();
    if (!request) {
        free(item_json);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(request, "schedule_json", item_json);
    free(item_json);
    request_json = cJSON_PrintUnformatted(request);
    cJSON_Delete(request);
    if (!request_json) {
        return ESP_ERR_NO_MEM;
    }
    output[0] = '\0';
    err = cap_im_tg_call_cap("scheduler_update", request_json, output, CAP_IM_TG_SCHED2_JSON_MAX);
    free(output);
    free(request_json);
    if (err != ESP_OK) {
        cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, "task_edit_failed", esp_err_to_name(err));
        return cap_im_tg_ui_close(ctx, reply);
    }
    cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, "task_edit_ok", id);
    return cap_im_tg_ui_close(ctx, reply);
}

esp_err_t cap_im_tg_cmd_task_edit(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *args = cap_im_tg_trim(ctx->args);
    char id[CAP_IM_TG_SCHED2_ID_MAX] = {0};
    size_t len = 0;

    if (ctx->from_pending) {
        if (!s_edit_id[0] || !args[0]) {
            return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "task_edit_usage"));
        }
        return cap_im_tg_sched_update(ctx, s_edit_id, NULL, args);
    }
    while (args[len] && !isspace((unsigned char)args[len]) && len + 1 < sizeof(id)) {
        id[len] = args[len];
        len++;
    }
    id[len] = '\0';
    if (!id[0]) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "task_edit_usage"));
    }
    const char *rest = cap_im_tg_trim(args + len);

    if (!rest[0]) {
        strlcpy(s_edit_id, id, sizeof(s_edit_id));
        cap_im_tg_pending_set(CAP_IM_TG_PENDING_TASK_EDIT);
        char prompt[192];

        cap_im_tg_fmt(prompt, sizeof(prompt), ctx->lang, "task_edit_prompt", id);
        size_t used = strlen(prompt);

        snprintf(prompt + used, sizeof(prompt) - used, "\n%s",
                 cap_im_tg_tr(ctx->lang, "task_edit_schedule_hint"));
        return cap_im_tg_ui_update(ctx, prompt, NULL);
    }
    if (strncmp(rest, "schedule ", 9) == 0) {
        const char *spec_text = cap_im_tg_trim(rest + 9);
        char kind_text[16] = {0};
        size_t kind_len = 0;

        while (spec_text[kind_len] && !isspace((unsigned char)spec_text[kind_len]) &&
                kind_len + 1 < sizeof(kind_text)) {
            kind_text[kind_len] = spec_text[kind_len];
            kind_len++;
        }
        kind_text[kind_len] = '\0';
        tg_sched_kind_t kind;

        if (!cap_im_tg_sched_parse_kind(kind_text, &kind)) {
            return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "task_edit_schedule_hint"));
        }
        const char *details = cap_im_tg_trim(spec_text + kind_len);
        tg_sched_spec_t spec;
        char err[160];

        if (!cap_im_tg_sched_parse(kind, details, false, &spec, err, sizeof(err))) {
            return cap_im_tg_reply(ctx, err);
        }
        return cap_im_tg_sched_update(ctx, id, &spec, spec.text[0] ? spec.text : NULL);
    }
    return cap_im_tg_sched_update(ctx, id, NULL, rest);
}

static void cap_im_tg_sched_counts(int *reminders, int *tasks)
{
    char *output = calloc(1, CAP_IM_TG_SCHED2_JSON_MAX * 2);
    cJSON *root;
    cJSON *item = NULL;

    if (reminders) {
        *reminders = 0;
    }
    if (tasks) {
        *tasks = 0;
    }
    if (!output) {
        return;
    }
    if (cap_im_tg_call_cap("scheduler_list", "{}", output, CAP_IM_TG_SCHED2_JSON_MAX * 2) != ESP_OK) {
        free(output);
        return;
    }
    const char *json = strchr(output, '[');
    root = json ? cJSON_Parse(json) : NULL;

    free(output);
    if (!cJSON_IsArray(root)) {
        cJSON_Delete(root);
        return;
    }
    cJSON_ArrayForEach(item, root) {
        const char *type = cJSON_GetStringValue(cJSON_GetObjectItem(item, "event_type"));

        if (!type) {
            continue;
        }
        if (strcmp(type, "telegram_reminder") == 0 && reminders) {
            (*reminders)++;
        } else if (strcmp(type, "telegram_task") == 0 && tasks) {
            (*tasks)++;
        }
    }
    cJSON_Delete(root);
}

static void cap_im_tg_sched_notifications_render(const cap_im_tg_cmd_ctx_t *ctx)
{
    cap_im_tg_ui_config_t config = cap_im_tg_ui_config();
    int reminders = 0;
    int tasks = 0;
    char text[512];
    size_t used = 0;
    char line[192];

    cap_im_tg_sched_counts(&reminders, &tasks);
    snprintf(text, sizeof(text), "%s", cap_im_tg_tr(ctx->lang, "notifications_title"));
    used = strlen(text);
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, "notifications_state",
                  cap_im_tg_tr(ctx->lang, config.notifications ? "settings_on" : "settings_off"));
    snprintf(text + used, sizeof(text) - used, "\n%s", line);
    used = strlen(text);
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, "notifications_reminders", reminders);
    snprintf(text + used, sizeof(text) - used, "\n%s", line);
    used = strlen(text);
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, "notifications_tasks", tasks);
    snprintf(text + used, sizeof(text) - used, "\n%s", line);
    used = strlen(text);
    snprintf(text + used, sizeof(text) - used, "\n\n%s",
             cap_im_tg_tr(ctx->lang, "notifications_hint"));

    cJSON *keyboard = cap_im_tg_kb_new();
    char *markup = NULL;

    if (keyboard) {
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, "settings_on"), "ntf:on");
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, "settings_off"), "ntf:off");
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, "btn_details"), "sch:list");
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, "btn_close"), "dlg:close");
        markup = cap_im_tg_kb_finish(keyboard);
    }
    (void)cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_MENU, text, markup);
    free(markup);
}

esp_err_t cap_im_tg_cmd_notifications(const cap_im_tg_cmd_ctx_t *ctx)
{
    cap_im_tg_sched_notifications_render(ctx);
    return ESP_OK;
}

void cap_im_tg_cmd_notifications_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                          const char *verb,
                                          const char *arg)
{
    (void)arg;
    cap_im_tg_ui_config_t config = cap_im_tg_ui_config();

    if (!ctx || !verb) {
        return;
    }
    if (strcmp(verb, "on") == 0 || strcmp(verb, "off") == 0) {
        config.notifications = strcmp(verb, "on") == 0;
        (void)cap_im_tg_ui_config_save(&config);
        cap_im_tg_sched_notifications_render(ctx);
        return;
    }
    ESP_LOGW(TAG, "unknown notifications callback '%s'", verb);
}

void cap_im_tg_schedule_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                 const char *verb,
                                 const char *arg)
{
    if (!ctx || !verb) {
        return;
    }
    if (strcmp(verb, "new") == 0) {
        tg_sched_kind_t kind;

        if (!cap_im_tg_sched_parse_kind(arg, &kind)) {
            return;
        }
        s_pending_kind = kind;
        cap_im_tg_pending_set(CAP_IM_TG_PENDING_SCHEDULE);
        const char *prompt = kind == TG_SCHED_DAILY ? "schedule_prompt_daily"
                              : kind == TG_SCHED_WEEKLY ? "schedule_prompt_weekly"
                              : kind == TG_SCHED_EVERY ? "schedule_prompt_every"
                              : "schedule_prompt_once";

        (void)cap_im_tg_ui_update(ctx, cap_im_tg_tr(ctx->lang, prompt), NULL);
        return;
    }
    if (strcmp(verb, "run") == 0) {
        char id[CAP_IM_TG_SCHED2_ID_MAX];

        if (cap_im_tg_cb_lookup("task", arg, id, sizeof(id)) != CAP_IM_TG_CB_OK) {
            (void)cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "pending_expired"));
            return;
        }
        (void)cap_im_tg_sched_trigger(ctx, id);
        return;
    }
    if (strcmp(verb, "list") == 0) {
        (void)cap_im_tg_cmd_tasks(ctx);
        return;
    }
    ESP_LOGW(TAG, "unknown schedule callback '%s'", verb);
}
