/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * /health: one compact report about the device and the agent.
 *
 * It reads existing snapshots only (core diagnostics, LLM runtime counters,
 * scheduler list, skill catalog, Telegram menu status) and never calls the
 * model.
 */
#include "cap_im_tg_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_agent_mgr.h"
#include "claw_core.h"
#include "claw_skill.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "llm/claw_llm_runtime.h"

#define CAP_IM_TG_HEALTH_BUF 1024

typedef struct {
    size_t count;
} cap_im_tg_skill_count_t;

static esp_err_t cap_im_tg_health_count_skill(const claw_skill_catalog_entry_t *entry,
                                              void *user_ctx)
{
    cap_im_tg_skill_count_t *counter = user_ctx;

    (void)entry;
    if (counter) {
        counter->count++;
    }
    return ESP_OK;
}

static int cap_im_tg_health_scheduler_counts(void)
{
    char *output = calloc(1, 4096);
    cJSON *root;
    int count = 0;

    if (!output) {
        return -1;
    }
    if (cap_im_tg_call_cap("scheduler_list", "{}", output, 4096) != ESP_OK) {
        free(output);
        return -1;
    }
    const char *json = strchr(output, '[');
    root = json ? cJSON_Parse(json) : NULL;

    free(output);
    if (!cJSON_IsArray(root)) {
        cJSON_Delete(root);
        return -1;
    }
    count = cJSON_GetArraySize(root);
    cJSON_Delete(root);
    return count;
}

static void cap_im_tg_health_line(char *buf, size_t size, size_t *used, const char *line)
{
    if (!buf || !used || !line || *used + strlen(line) + 4 >= size) {
        return;
    }
    snprintf(buf + *used, size - *used, "\n%s", line);
    *used = strlen(buf);
}

esp_err_t cap_im_tg_cmd_health(const cap_im_tg_cmd_ctx_t *ctx)
{
    char *text = calloc(1, CAP_IM_TG_HEALTH_BUF);
    char line[192];
    char value[32];
    size_t used = 0;
    bool warning = false;
    claw_core_handle_t core = claw_agent_mgr_get_root_core();
    claw_core_diagnostics_t diag = {0};
    claw_llm_runtime_diagnostics_t llm = {0};
    esp_err_t err;

    if (!text) {
        return ESP_ERR_NO_MEM;
    }
    snprintf(text, CAP_IM_TG_HEALTH_BUF, "%s", cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_HEALTH_TITLE));
    used = strlen(text);

    cap_im_tg_format_duration(esp_timer_get_time() / 1000000LL, value, sizeof(value));
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_HEALTH_UPTIME, value);
    cap_im_tg_health_line(text, CAP_IM_TG_HEALTH_BUF, &used, line);

    cap_im_tg_format_bytes(heap_caps_get_free_size(MALLOC_CAP_INTERNAL), value, sizeof(value));
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_HEALTH_RAM, value);
    cap_im_tg_health_line(text, CAP_IM_TG_HEALTH_BUF, &used, line);
    if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0) {
        cap_im_tg_format_bytes(heap_caps_get_free_size(MALLOC_CAP_SPIRAM), value, sizeof(value));
        cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_HEALTH_PSRAM, value);
        cap_im_tg_health_line(text, CAP_IM_TG_HEALTH_BUF, &used, line);
    }

    wifi_ap_record_t ap = {0};
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        snprintf(line, sizeof(line), "%s (%d dBm)",
                 cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_HEALTH_CONNECTED), ap.rssi);
    } else {
        strlcpy(line, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_STATUS_WIFI_NONE), sizeof(line));
        warning = true;
    }
    char wifi_line[128];

    cap_im_tg_fmt(wifi_line, sizeof(wifi_line), ctx->lang, CAP_IM_TG_STR_HEALTH_WIFI, line);
    cap_im_tg_health_line(text, CAP_IM_TG_HEALTH_BUF, &used, wifi_line);

    char phase[96];

    strlcpy(phase, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_HEALTH_PHASE_IDLE), sizeof(phase));
    if (core && claw_core_get_diagnostics(core, &diag) == ESP_OK) {
        switch (diag.phase) {
        case CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP:
        case CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_LLM_HTTP:
            strlcpy(phase, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_HEALTH_PHASE_LLM), sizeof(phase));
            break;
        case CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL:
            cap_im_tg_fmt(phase, sizeof(phase), ctx->lang, CAP_IM_TG_STR_HEALTH_PHASE_TOOL,
                          diag.current_tool[0] ? diag.current_tool : "-");
            break;
        case CLAW_CORE_AGENT_LOOP_PHASE_FINALIZING:
            strlcpy(phase, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_HEALTH_PHASE_FINALIZING), sizeof(phase));
            break;
        case CLAW_CORE_AGENT_LOOP_PHASE_IDLE:
            break;
        default:
            strlcpy(phase, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_HEALTH_PHASE_CONTEXT), sizeof(phase));
            break;
        }
    }
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_HEALTH_AGENT, phase);
    cap_im_tg_health_line(text, CAP_IM_TG_HEALTH_BUF, &used, line);

    if (claw_llm_runtime_get_diagnostics(CLAW_LLM_SCOPE_PRODUCTION, &llm) == ESP_OK) {
        const char *status = llm.has_request
                             ? claw_llm_request_status_name(llm.last_status)
                             : cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_HEALTH_NEVER);

        snprintf(line, sizeof(line), "%s (%llu ok, %llu failed)",
                 status,
                 (unsigned long long)llm.success_count,
                 (unsigned long long)(llm.failure_count + llm.timeout_count));
        if (llm.has_request && (llm.last_status != CLAW_LLM_REQUEST_SUCCESS)) {
            warning = true;
        }
    } else {
        strlcpy(line, "-", sizeof(line));
    }
    char llm_line[160];

    cap_im_tg_fmt(llm_line, sizeof(llm_line), ctx->lang, CAP_IM_TG_STR_HEALTH_LLM, line);
    cap_im_tg_health_line(text, CAP_IM_TG_HEALTH_BUF, &used, llm_line);

    int tasks = cap_im_tg_health_scheduler_counts();
    if (tasks < 0) {
        strlcpy(line, "-", sizeof(line));
    } else {
        snprintf(line, sizeof(line), "%d", tasks);
    }
    cap_im_tg_fmt(llm_line, sizeof(llm_line), ctx->lang, CAP_IM_TG_STR_HEALTH_SCHEDULER, line);
    cap_im_tg_health_line(text, CAP_IM_TG_HEALTH_BUF, &used, llm_line);

    cap_im_tg_skill_count_t skills = {0};

    if (claw_skill_foreach_catalog_entry(cap_im_tg_health_count_skill, &skills) != ESP_OK) {
        skills.count = 0;
    }
    cap_im_tg_fmt(llm_line, sizeof(llm_line), ctx->lang, CAP_IM_TG_STR_HEALTH_SKILLS,
                  (int)skills.count);
    cap_im_tg_health_line(text, CAP_IM_TG_HEALTH_BUF, &used, llm_line);

    cJSON *menu = cap_im_tg_build_menu_status_json();
    const char *menu_state = "pending";

    if (menu) {
        const char *state = cJSON_GetStringValue(cJSON_GetObjectItem(menu, "state"));

        if (state) {
            menu_state = state;
        }
        if (strcmp(menu_state, "ok") != 0) {
            warning = true;
        }
        cJSON_Delete(menu);
    }
    cap_im_tg_fmt(llm_line, sizeof(llm_line), ctx->lang, CAP_IM_TG_STR_HEALTH_MENU, menu_state);
    cap_im_tg_health_line(text, CAP_IM_TG_HEALTH_BUF, &used, llm_line);

    cap_im_tg_health_line(text, CAP_IM_TG_HEALTH_BUF, &used, "");
    cap_im_tg_health_line(text, CAP_IM_TG_HEALTH_BUF, &used,
                          cap_im_tg_tr(ctx->lang, warning ? CAP_IM_TG_STR_HEALTH_WARN : CAP_IM_TG_STR_HEALTH_OK));
    err = cap_im_tg_reply(ctx, text);
    free(text);
    return err;
}
