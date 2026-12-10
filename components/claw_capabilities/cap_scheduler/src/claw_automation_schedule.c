/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Mapping between automation definitions and scheduler entries, plus the
 * "next five runs" preview which reuses the scheduler's own computation.
 */
#include "claw_automation_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "claw_cap_policy.h"
#include "esp_log.h"

static const char *TAG = "claw_automation_schedule";

static bool parse_hhmm(const char *text, int *hour, int *minute)
{
    int h = 0;
    int m = 0;
    int digits = 0;

    if (!text) {
        return false;
    }
    while (digits < 2 && isdigit((unsigned char)text[digits])) {
        h = h * 10 + (text[digits] - '0');
        digits++;
    }
    if (digits == 0 || text[digits] != ':') {
        return false;
    }
    text += digits + 1;
    if (!isdigit((unsigned char)text[0]) || !isdigit((unsigned char)text[1])) {
        return false;
    }
    m = (text[0] - '0') * 10 + (text[1] - '0');
    if (h > 23 || m > 59) {
        return false;
    }
    *hour = h;
    *minute = m;
    return true;
}

esp_err_t claw_automation_build_scheduler_item(const claw_automation_def_t *def,
                                               cap_scheduler_item_t *out)
{
    int hour = 0;
    int minute = 0;

    if (!def || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (def->id[0]) {
        snprintf(out->id, sizeof(out->id), "auto_%s", def->id);
        /* Additive AUTO-02 linkage marker; legacy files omit it (0). */
        out->managed_revision = def->revision;
    } else {
        strlcpy(out->id, "automation_preview", sizeof(out->id));
    }
    out->enabled = def->enabled && !def->paused;
    out->start_at_ms = def->start_at_ms;
    out->end_at_ms = def->end_at_ms;
    out->max_runs = def->max_runs;
    strlcpy(out->event_type, "automation_run", sizeof(out->event_type));
    strlcpy(out->event_key, def->id[0] ? def->id : "preview", sizeof(out->event_key));
    strlcpy(out->source_channel, "automation", sizeof(out->source_channel));
    strlcpy(out->chat_id, def->chat_id, sizeof(out->chat_id));
    strlcpy(out->content_type, "text", sizeof(out->content_type));
    strlcpy(out->session_policy, "trigger", sizeof(out->session_policy));
    strlcpy(out->text, def->name, sizeof(out->text));
    if (def->id[0]) {
        snprintf(out->payload_json, sizeof(out->payload_json),
                 "{\"automation_id\":\"%s\"}", def->id);
    }

    switch (def->schedule_kind) {
    case CLAW_AUTOMATION_SCHEDULE_ONCE:
        out->kind = CAP_SCHEDULER_ITEM_ONCE;
        out->start_at_ms = def->at_ms;
        if (out->max_runs <= 0) {
            out->max_runs = 1;
        }
        break;
    case CLAW_AUTOMATION_SCHEDULE_DAILY:
        if (!parse_hhmm(def->time, &hour, &minute)) {
            return ESP_ERR_INVALID_ARG;
        }
        out->kind = CAP_SCHEDULER_ITEM_CRON;
        snprintf(out->cron_expr, sizeof(out->cron_expr), "%d %d * * *", minute, hour);
        break;
    case CLAW_AUTOMATION_SCHEDULE_WEEKLY:
        if (!parse_hhmm(def->time, &hour, &minute) || def->weekdays == 0) {
            return ESP_ERR_INVALID_ARG;
        }
        out->kind = CAP_SCHEDULER_ITEM_CRON;
        {
            char days[24];
            size_t used = 0;

            for (int day = 0; day < 7; day++) {
                if (def->weekdays & (1U << day)) {
                    int written = snprintf(days + used, sizeof(days) - used,
                                           "%s%d", used ? "," : "", day);

                    if (written <= 0 || (size_t)written >= sizeof(days) - used) {
                        return ESP_ERR_INVALID_SIZE;
                    }
                    used += (size_t)written;
                }
            }
            snprintf(out->cron_expr, sizeof(out->cron_expr), "%d %d * * %s",
                     minute, hour, days);
        }
        break;
    case CLAW_AUTOMATION_SCHEDULE_INTERVAL:
        out->kind = CAP_SCHEDULER_ITEM_INTERVAL;
        out->interval_ms = def->interval_ms;
        break;
    case CLAW_AUTOMATION_SCHEDULE_CRON:
    default:
        out->kind = CAP_SCHEDULER_ITEM_CRON;
        strlcpy(out->cron_expr, def->cron, sizeof(out->cron_expr));
        break;
    }
    return ESP_OK;
}

esp_err_t claw_automation_preview_ms(const claw_automation_def_t *def,
                                     size_t count,
                                     int64_t *out_ms,
                                     size_t *out_count)
{
    cap_scheduler_item_t item;
    esp_err_t err = claw_automation_build_scheduler_item(def, &item);

    if (out_count) {
        *out_count = 0;
    }
    if (err != ESP_OK) {
        return err;
    }
    /* Preview is independent of the current enabled/paused state. */
    item.enabled = true;
    int64_t now_ms = (int64_t)time(NULL) * 1000LL;

    return cap_scheduler_preview_next(&item, now_ms, count, out_ms, out_count);
}

esp_err_t claw_automation_validate_def(const claw_automation_def_t *def,
                                       const char *instruction,
                                       char *err,
                                       size_t err_size)
{
    if (!def || !err || err_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    err[0] = '\0';
    if (!def->name[0]) {
        snprintf(err, err_size, "name is required");
        return ESP_ERR_INVALID_ARG;
    }
    if (def->schedule_kind != CLAW_AUTOMATION_SCHEDULE_INTERVAL &&
            time(NULL) < 1735689600) {
        snprintf(err, err_size, "system time is not valid yet; calendar schedules are disabled");
        return ESP_ERR_INVALID_STATE;
    }
    if (strlen(def->name) >= sizeof(def->name) ||
            strlen(def->description) >= sizeof(def->description)) {
        snprintf(err, err_size, "name or description is too long");
        return ESP_ERR_INVALID_SIZE;
    }
    if (def->timeout_ms < 1000 || def->timeout_ms > 3600000) {
        snprintf(err, err_size, "timeout_ms must be 1000..3600000");
        return ESP_ERR_INVALID_ARG;
    }
    if (def->token_budget > 1000000U) {
        snprintf(err, err_size, "token_budget is too large");
        return ESP_ERR_INVALID_ARG;
    }
    if (def->retries > 5) {
        snprintf(err, err_size, "retries must be 0..5");
        return ESP_ERR_INVALID_ARG;
    }
    if (def->max_runs < 0) {
        snprintf(err, err_size, "max_runs must be >= 0");
        return ESP_ERR_INVALID_ARG;
    }
    if ((def->type == CLAW_AUTOMATION_TYPE_AGENT_TASK) &&
            (!instruction || !instruction[0])) {
        snprintf(err, err_size, "instruction is required for agent_task");
        return ESP_ERR_INVALID_ARG;
    }
    if (instruction && strlen(instruction) > CLAW_AUTOMATION_INSTRUCTION_MAX) {
        snprintf(err, err_size, "instruction exceeds 16 KiB");
        return ESP_ERR_INVALID_SIZE;
    }
    if ((def->type == CLAW_AUTOMATION_TYPE_CAPABILITY_TASK ||
            def->type == CLAW_AUTOMATION_TYPE_MONITORING) &&
            !def->capability[0]) {
        snprintf(err, err_size, "capability is required");
        return ESP_ERR_INVALID_ARG;
    }
    /* Deterministic tasks run without the LLM authorizer: only the shared
     * default read-only allowlist is accepted. */
    if (def->capability[0] &&
            !claw_cap_policy_default_read_only(def->capability)) {
        snprintf(err, err_size,
                 "capability '%s' is not in the automation allowlist",
                 def->capability);
        return ESP_ERR_INVALID_ARG;
    }
    /* An Agent task's explicit tool list is usable only when every entry is a
     * read-only policy ID. Reject an unusable list at save time so an
     * owner/admin does not create an automation that can only fail closed. The
     * runtime authorizer remains the enforcement boundary. */
    if (def->type == CLAW_AUTOMATION_TYPE_AGENT_TASK && def->tools_csv[0]) {
        claw_cap_auth_decision_t tools_decision =
            claw_cap_policy_validate_tools(def->tools_csv);

        if (tools_decision != CLAW_CAP_AUTH_ALLOWED) {
            snprintf(err, err_size, "tools list rejected: %s",
                     claw_cap_auth_decision_name(tools_decision));
            return ESP_ERR_INVALID_ARG;
        }
    }
    switch (def->schedule_kind) {
    case CLAW_AUTOMATION_SCHEDULE_ONCE:
        if (def->at_ms <= 0) {
            snprintf(err, err_size, "schedule.at_ms is required for once");
            return ESP_ERR_INVALID_ARG;
        }
        break;
    case CLAW_AUTOMATION_SCHEDULE_DAILY:
        if (!parse_hhmm(def->time, &(int){0}, &(int){0})) {
            snprintf(err, err_size, "schedule.time must be HH:MM");
            return ESP_ERR_INVALID_ARG;
        }
        break;
    case CLAW_AUTOMATION_SCHEDULE_WEEKLY:
        if (!parse_hhmm(def->time, &(int){0}, &(int){0}) || def->weekdays == 0 ||
                (def->weekdays & 0x80)) {
            snprintf(err, err_size, "weekly needs time and at least one weekday");
            return ESP_ERR_INVALID_ARG;
        }
        break;
    case CLAW_AUTOMATION_SCHEDULE_INTERVAL:
        if (def->interval_ms < 1000) {
            snprintf(err, err_size, "interval_ms must be >= 1000");
            return ESP_ERR_INVALID_ARG;
        }
        break;
    case CLAW_AUTOMATION_SCHEDULE_CRON:
        if (!def->cron[0]) {
            snprintf(err, err_size, "schedule.cron is required");
            return ESP_ERR_INVALID_ARG;
        }
        break;
    default:
        snprintf(err, err_size, "unknown schedule kind");
        return ESP_ERR_INVALID_ARG;
    }
    if (def->compare_op[0] &&
            strcmp(def->compare_op, "gt") != 0 && strcmp(def->compare_op, "lt") != 0 &&
            strcmp(def->compare_op, "ge") != 0 && strcmp(def->compare_op, "le") != 0 &&
            strcmp(def->compare_op, "eq") != 0 && strcmp(def->compare_op, "ne") != 0) {
        snprintf(err, err_size, "compare.op must be gt/lt/ge/le/eq/ne");
        return ESP_ERR_INVALID_ARG;
    }
    if (def->end_at_ms > 0 && def->start_at_ms > 0 && def->end_at_ms <= def->start_at_ms) {
        snprintf(err, err_size, "end_at_ms must be after start_at_ms");
        return ESP_ERR_INVALID_ARG;
    }
    /* Reject an invalid cron expression early (same parser as the runtime). */
    cap_scheduler_item_t item;

    if (claw_automation_build_scheduler_item(def, &item) != ESP_OK) {
        snprintf(err, err_size, "invalid schedule");
        return ESP_ERR_INVALID_ARG;
    }
    int64_t preview[1];
    size_t preview_count = 0;
    esp_err_t preview_err = claw_automation_preview_ms(def, 1, preview, &preview_count);

    if (preview_err != ESP_OK || preview_count == 0) {
        snprintf(err, err_size, "schedule has no valid next run");
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

static bool automation_schedule_item_matches(const cap_scheduler_item_t *item,
                                             const cap_scheduler_snapshot_t *snapshot)
{
    return item->kind == snapshot->item.kind &&
           item->enabled == snapshot->item.enabled &&
           item->start_at_ms == snapshot->item.start_at_ms &&
           item->end_at_ms == snapshot->item.end_at_ms &&
           item->interval_ms == snapshot->item.interval_ms &&
           item->max_runs == snapshot->item.max_runs &&
           strcmp(item->cron_expr, snapshot->item.cron_expr) == 0 &&
           strcmp(item->event_type, snapshot->item.event_type) == 0 &&
           strcmp(item->event_key, snapshot->item.event_key) == 0 &&
           strcmp(item->chat_id, snapshot->item.chat_id) == 0 &&
           strcmp(item->text, snapshot->item.text) == 0;
}

esp_err_t claw_automation_link_probe(const claw_automation_def_t *def,
                                     claw_automation_link_sched_view_t *out_view)
{
    cap_scheduler_item_t item;
    cap_scheduler_snapshot_t snapshot;
    esp_err_t err;

    if (!def || !out_view) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_view, 0, sizeof(*out_view));
    err = claw_automation_build_scheduler_item(def, &item);
    if (err != ESP_OK) {
        return err;
    }
    err = cap_scheduler_get_snapshot(item.id, &snapshot);
    if (err == ESP_ERR_NOT_FOUND) {
        /* Proven absent, not ambiguous. */
        out_view->present = false;
        out_view->readable = true;
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }
    out_view->present = true;
    out_view->readable = true;
    out_view->managed_revision = snapshot.item.managed_revision;
    out_view->definition_matches = automation_schedule_item_matches(&item, &snapshot);
    out_view->item_enabled = snapshot.item.enabled;
    out_view->status_paused = snapshot.status == CAP_SCHEDULER_STATUS_PAUSED;
    return ESP_OK;
}

claw_automation_link_state_t claw_automation_link_state_for(
    const claw_automation_def_t *def)
{
    claw_automation_link_def_view_t def_view = {0};
    claw_automation_link_sched_view_t sched_view = {0};

    if (!def) {
        return CLAW_AUTOMATION_LINK_UNREADABLE;
    }
    def_view.revision = def->revision;
    def_view.enabled = def->enabled;
    def_view.paused = def->paused;
    if (claw_automation_link_probe(def, &sched_view) != ESP_OK) {
        return CLAW_AUTOMATION_LINK_UNREADABLE;
    }
    return claw_automation_link_classify(true, &def_view, &sched_view);
}

esp_err_t claw_automation_sync_scheduler(const claw_automation_def_t *def)
{
    cap_scheduler_item_t item;
    esp_err_t err = claw_automation_build_scheduler_item(def, &item);

    if (err != ESP_OK) {
        return err;
    }
    cap_scheduler_snapshot_t snapshot;

    if (cap_scheduler_get_snapshot(item.id, &snapshot) == ESP_OK) {
        err = cap_scheduler_update(&item);
    } else {
        err = cap_scheduler_add(&item);
    }
    if (err != ESP_OK) {
        return err;
    }
    /* Runtime pause state is part of the link. Never discard these errors: an
     * API success must not leave the definition enabled while the scheduler
     * stays paused (or disabled while it keeps firing). */
    if (def->paused) {
        err = cap_scheduler_pause(item.id);
    } else if (!def->enabled) {
        err = cap_scheduler_enable(item.id, false);
    } else {
        err = cap_scheduler_resume(item.id);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "scheduler runtime state sync failed for %s: %s",
                 item.id, esp_err_to_name(err));
        return err;
    }
    /* Read the durable/in-memory result back and prove the exact link rather
     * than trusting the write calls. */
    claw_automation_link_state_t state = claw_automation_link_state_for(def);

    if (state != CLAW_AUTOMATION_LINK_OK) {
        ESP_LOGE(TAG, "scheduler verification failed for %s: %s",
                 item.id, claw_automation_link_state_name(state));
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

esp_err_t claw_automation_remove_scheduler(const char *id)
{
    char sched_id[CAP_SCHEDULER_ID_LEN];

    snprintf(sched_id, sizeof(sched_id), "auto_%s", id);
    return cap_scheduler_remove(sched_id);
}
