/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * System commands: /tools, /system, /diagnostics, /version, /reboot.
 *
 * System data comes from the existing get_system_info capability and the core
 * diagnostics snapshot; this module only renders it for Telegram. Identity
 * details that could leak the network (SSID, BSSID, IP) are never included.
 */
#include "cap_im_tg_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "claw_agent_mgr.h"
#include "claw_cap.h"
#include "claw_core.h"
#include "claw_paths.h"
#include "claw_version.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "llm/claw_llm_runtime.h"

static const char *TAG = "cap_im_tg_system";

#define CAP_IM_TG_SYS_BUF       1536
#define CAP_IM_TG_DIAG_BUF      4096

static cJSON *cap_im_tg_system_info(const char *sections)
{
    char output[2048];
    char input[128];
    esp_err_t err;

    snprintf(input, sizeof(input), "{\"sections\":[%s]}", sections);
    err = cap_im_tg_call_cap("get_system_info", input, output, sizeof(output));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "get_system_info failed: %s", esp_err_to_name(err));
        return NULL;
    }
    cJSON *root = cJSON_Parse(output);

    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

static const char *cap_im_tg_phase_name(claw_core_agent_loop_phase_t phase)
{
    switch (phase) {
    case CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_BUILD_ITERATION_CONTEXT:
        return "iteration_context_start";
    case CLAW_CORE_AGENT_LOOP_PHASE_BUILDING_ITERATION_CONTEXT:
        return "iteration_context";
    case CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_LLM_HTTP:
        return "llm_request_start";
    case CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP:
        return "llm_request";
    case CLAW_CORE_AGENT_LOOP_PHASE_AFTER_LLM_BEFORE_TOOL:
        return "tool_prepare";
    case CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL:
        return "tool";
    case CLAW_CORE_AGENT_LOOP_PHASE_FINALIZING:
        return "finalizing";
    default:
        return "idle";
    }
}

static double cap_im_tg_system_number(cJSON *root, const char *name)
{
    cJSON *item = cJSON_GetObjectItem(root, name);

    return cJSON_IsNumber(item) ? item->valuedouble : 0;
}

esp_err_t cap_im_tg_cmd_tools(const cap_im_tg_cmd_ctx_t *ctx)
{
    claw_cap_list_t list = claw_cap_list();
    char *text = calloc(1, 4096);
    size_t used = 0;
    int shown = 0;

    if (!text) {
        return ESP_ERR_NO_MEM;
    }
    for (size_t i = 0; i < list.count && used + 128 < 4096; i++) {
        const claw_cap_descriptor_t *item = &list.items[i];
        if (!item->id) {
            continue;
        }
        snprintf(text + used, 4096 - used, "\n• %s (%s)", item->id,
                 item->family ? item->family : "-");
        used = strlen(text);
        shown++;
    }
    if (shown == 0) {
        free(text);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "tools_empty"));
    }
    char header[64];
    char *document = calloc(1, strlen(text) + 128);

    if (!document) {
        free(text);
        return ESP_ERR_NO_MEM;
    }
    cap_im_tg_fmt(header, sizeof(header), ctx->lang, "tools_title", shown);
    snprintf(document, strlen(text) + 128, "%s%s", header, text);
    esp_err_t err = cap_im_tg_reply(ctx, document);

    free(document);
    free(text);
    return err;
}

static void cap_im_tg_system_line(char *text,
                                  size_t size,
                                  size_t *used,
                                  const char *line)
{
    if (!text || !used || !line || *used + strlen(line) + 4 >= size) {
        return;
    }
    snprintf(text + *used, size - *used, "\n%s", line);
    *used = strlen(text);
}

esp_err_t cap_im_tg_cmd_system(const cap_im_tg_cmd_ctx_t *ctx)
{
    cJSON *info = cap_im_tg_system_info("\"uptime\",\"memory\",\"cpu\",\"wifi\",\"storage\",\"chip\"");
    char *text;
    char line[192];
    char value[32];
    char value2[32];
    size_t used = 0;

    if (!info) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "system_failed"));
    }
    text = calloc(1, CAP_IM_TG_SYS_BUF);
    if (!text) {
        cJSON_Delete(info);
        return ESP_ERR_NO_MEM;
    }
    snprintf(text, CAP_IM_TG_SYS_BUF, "%s", cap_im_tg_tr(ctx->lang, "system_title"));
    used = strlen(text);

    cJSON *memory = cJSON_GetObjectItem(info, "memory");
    cJSON *cpu = cJSON_GetObjectItem(info, "cpu");
    cJSON *wifi = cJSON_GetObjectItem(info, "wifi");
    cJSON *storage = cJSON_GetObjectItem(info, "storage");

    if (cJSON_IsObject(cpu)) {
        cJSON *supported = cJSON_GetObjectItem(cpu, "supported");

        if (cJSON_IsTrue(supported)) {
            snprintf(line, sizeof(line), "%.1f %%", cap_im_tg_system_number(cpu, "usage_percent"));
        } else {
            strlcpy(line, cap_im_tg_tr(ctx->lang, "system_cpu_unsupported"), sizeof(line));
        }
        char formatted[96];

        cap_im_tg_fmt(formatted, sizeof(formatted), ctx->lang, "system_cpu", line);
        cap_im_tg_system_line(text, CAP_IM_TG_SYS_BUF, &used, formatted);
    }
    if (cJSON_IsObject(memory)) {
        cap_im_tg_format_bytes((uint64_t)cap_im_tg_system_number(memory, "internal_free"),
                               value, sizeof(value));
        cap_im_tg_format_bytes((uint64_t)cap_im_tg_system_number(memory, "internal_total"),
                               value2, sizeof(value2));
        cap_im_tg_fmt(line, sizeof(line), ctx->lang, "system_ram", value, value2);
        cap_im_tg_system_line(text, CAP_IM_TG_SYS_BUF, &used, line);
        if (cap_im_tg_system_number(memory, "psram_total") > 0) {
            cap_im_tg_format_bytes((uint64_t)cap_im_tg_system_number(memory, "psram_free"),
                                   value, sizeof(value));
            cap_im_tg_format_bytes((uint64_t)cap_im_tg_system_number(memory, "psram_total"),
                                   value2, sizeof(value2));
            cap_im_tg_fmt(line, sizeof(line), ctx->lang, "system_psram", value, value2);
            cap_im_tg_system_line(text, CAP_IM_TG_SYS_BUF, &used, line);
        }
    }
    if (cJSON_IsObject(wifi)) {
        cJSON *connected = cJSON_GetObjectItem(wifi, "connected");

        if (cJSON_IsTrue(connected)) {
            snprintf(line, sizeof(line), "%d dBm",
                     (int)cap_im_tg_system_number(wifi, "rssi"));
        } else {
            strlcpy(line, cap_im_tg_tr(ctx->lang, "status_wifi_none"), sizeof(line));
        }
        char formatted[128];

        cap_im_tg_fmt(formatted, sizeof(formatted), ctx->lang, "system_wifi", line);
        cap_im_tg_system_line(text, CAP_IM_TG_SYS_BUF, &used, formatted);
    }
    if (cJSON_IsObject(storage)) {
        double total = cap_im_tg_system_number(storage, "storage_total");
        double free_bytes = cap_im_tg_system_number(storage, "storage_free");

        if (total > 0) {
            cap_im_tg_format_bytes((uint64_t)free_bytes, value, sizeof(value));
            cap_im_tg_format_bytes((uint64_t)total, value2, sizeof(value2));
            cap_im_tg_fmt(line, sizeof(line), ctx->lang, "system_storage", value, value2);
            cap_im_tg_system_line(text, CAP_IM_TG_SYS_BUF, &used, line);
        }
        double app_size = cap_im_tg_system_number(storage, "app_size");

        if (app_size > 0) {
            cap_im_tg_format_bytes((uint64_t)app_size, value, sizeof(value));
            cap_im_tg_fmt(line, sizeof(line), ctx->lang, "system_flash", value);
            cap_im_tg_system_line(text, CAP_IM_TG_SYS_BUF, &used, line);
        }
    }
    double uptime_ms = cap_im_tg_system_number(info, "uptime_ms");

    if (uptime_ms <= 0) {
        uptime_ms = (double)(esp_timer_get_time() / 1000LL);
    }
    cap_im_tg_format_duration((int64_t)(uptime_ms / 1000.0), value, sizeof(value));
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, "system_uptime", value);
    cap_im_tg_system_line(text, CAP_IM_TG_SYS_BUF, &used, line);

    cJSON_Delete(info);
    esp_err_t err = cap_im_tg_reply(ctx, text);

    free(text);
    return err;
}

esp_err_t cap_im_tg_cmd_version(const cap_im_tg_cmd_ctx_t *ctx)
{
    const esp_app_desc_t *app = esp_app_get_description();
    char text[512];
    size_t used = 0;
    char line[192];
    cJSON *info = cap_im_tg_system_info("\"version\",\"chip\"");

    snprintf(text, sizeof(text), "%s", cap_im_tg_tr(ctx->lang, "version_title"));
    used = strlen(text);
    const char *firmware = app ? app->version : claw_get_version();

    cap_im_tg_fmt(line, sizeof(line), ctx->lang, "version_firmware",
                  firmware ? firmware : "-");
    cap_im_tg_system_line(text, sizeof(text), &used, line);
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, "version_git", claw_get_git_version());
    cap_im_tg_system_line(text, sizeof(text), &used, line);
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, "version_idf", esp_get_idf_version());
    cap_im_tg_system_line(text, sizeof(text), &used, line);
    if (info) {
        cJSON *version = cJSON_GetObjectItem(info, "version");
        const char *esp_claw = cJSON_IsObject(version)
                               ? cJSON_GetStringValue(cJSON_GetObjectItem(version, "esp_claw"))
                               : NULL;

        if (esp_claw && esp_claw[0]) {
            snprintf(line, sizeof(line), "ESP-Claw: %s", esp_claw);
            cap_im_tg_system_line(text, sizeof(text), &used, line);
        }
        cJSON_Delete(info);
    }
    return cap_im_tg_reply(ctx, text);
}

esp_err_t cap_im_tg_cmd_diagnostics(const cap_im_tg_cmd_ctx_t *ctx)
{
    cJSON *report = cJSON_CreateObject();
    claw_core_handle_t core = claw_agent_mgr_get_root_core();
    claw_core_diagnostics_t diag = {0};
    claw_llm_runtime_diagnostics_t llm = {0};
    char *json;

    if (!report) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(report, "kind", "esp-claw-diagnostics");
    cJSON_AddNumberToObject(report, "schema", 1);
    cJSON_AddNumberToObject(report, "uptime_s", (double)(esp_timer_get_time() / 1000000LL));
    cJSON_AddStringToObject(report, "firmware", esp_app_get_description()->version);
    cJSON_AddStringToObject(report, "git", claw_get_git_version());
    cJSON_AddStringToObject(report, "idf", esp_get_idf_version());
    if (core) {
        (void)claw_core_get_diagnostics(core, &diag);
    }
    cJSON_AddStringToObject(report, "model", diag.model[0] ? diag.model : "unknown");
    cJSON_AddBoolToObject(report, "vision", diag.supports_vision);

    cJSON *memory = cJSON_CreateObject();

    if (memory) {
        cJSON_AddNumberToObject(memory, "internal_free",
                                (double)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        cJSON_AddNumberToObject(memory, "internal_total",
                                (double)heap_caps_get_total_size(MALLOC_CAP_INTERNAL));
        cJSON_AddNumberToObject(memory, "psram_free",
                                (double)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        cJSON_AddNumberToObject(memory, "psram_total",
                                (double)heap_caps_get_total_size(MALLOC_CAP_SPIRAM));
        cJSON_AddItemToObject(report, "memory", memory);
    }
    if (core) {
        cJSON *agent = cJSON_CreateObject();

        if (agent) {
            cJSON_AddStringToObject(agent, "phase", cap_im_tg_phase_name(diag.phase));
            cJSON_AddNumberToObject(agent, "tool_calls", (double)diag.tool_calls);
            cJSON_AddNumberToObject(agent, "successful_runs", (double)diag.successful_runs);
            cJSON_AddNumberToObject(agent, "failed_runs", (double)diag.failed_runs);
            cJSON_AddNumberToObject(agent, "queue_depth", (double)diag.queue_depth);
            cJSON_AddItemToObject(report, "agent", agent);
        }
    }
    if (claw_llm_runtime_get_diagnostics(CLAW_LLM_SCOPE_PRODUCTION, &llm) == ESP_OK) {
        cJSON *llm_json = cJSON_CreateObject();

        if (llm_json) {
            cJSON_AddNumberToObject(llm_json, "success", (double)llm.success_count);
            cJSON_AddNumberToObject(llm_json, "failures", (double)llm.failure_count);
            cJSON_AddNumberToObject(llm_json, "timeouts", (double)llm.timeout_count);
            cJSON_AddNumberToObject(llm_json, "cancelled", (double)llm.cancelled_count);
            cJSON_AddNumberToObject(llm_json, "incomplete", (double)llm.incomplete_count);
            cJSON_AddNumberToObject(llm_json, "input_tokens", (double)llm.input_tokens_total);
            cJSON_AddNumberToObject(llm_json, "output_tokens", (double)llm.output_tokens_total);
            cJSON_AddItemToObject(report, "llm", llm_json);
        }
    }
    json = cJSON_PrintUnformatted(report);
    cJSON_Delete(report);
    if (!json) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "diagnostics_failed"));
    }
    esp_err_t err;

    if (strlen(json) > 3500) {
        char caption[96];

        cap_im_tg_fmt(caption, sizeof(caption), ctx->lang, "diagnostics_title");
        err = cap_im_tg_api_send_text_document(ctx->chat_id, "diagnostics.json", json, caption);
        if (err != ESP_OK) {
            err = cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "diagnostics_failed"));
        }
    } else {
        err = cap_im_tg_reply(ctx, json);
    }
    free(json);
    return err;
}

esp_err_t cap_im_tg_cmd_reboot(const cap_im_tg_cmd_ctx_t *ctx)
{
    char text[160];

    if (!ctx->confirmed) {
        char token[16];
        char data[32];
        cJSON *keyboard = cap_im_tg_kb_new();

        if (!keyboard ||
                cap_im_tg_confirm_create("reboot", "", token, sizeof(token)) != ESP_OK) {
            cJSON_Delete(keyboard);
            return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, "err_generic"));
        }
        snprintf(data, sizeof(data), "cfm:%s", token);
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, "btn_confirm"), data);
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, "btn_cancel"), "dlg:cancel");
        char *markup = cap_im_tg_kb_finish(keyboard);
        esp_err_t err = cap_im_tg_ui_open(ctx,
                                          CAP_IM_TG_UI_CONFIRM,
                                          cap_im_tg_tr(ctx->lang, "reboot_confirm"),
                                          markup);

        free(markup);
        return err;
    }

    char output[256];

    if (cap_im_tg_call_cap("restart_device", "{\"delay_ms\":1500}",
                           output, sizeof(output)) != ESP_OK) {
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, "reboot_failed", "restart_device");
        return cap_im_tg_ui_close(ctx, text);
    }
    return cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, "reboot_done"));
}

void cap_im_tg_cmd_system_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                   const char *verb,
                                   const char *arg)
{
    (void)arg;
    if (!ctx || !verb) {
        return;
    }
    if (strcmp(verb, "sys") == 0) {
        (void)cap_im_tg_cmd_system(ctx);
        return;
    }
    if (strcmp(verb, "diag") == 0) {
        (void)cap_im_tg_cmd_diagnostics(ctx);
        return;
    }
    if (strcmp(verb, "ver") == 0) {
        (void)cap_im_tg_cmd_version(ctx);
        return;
    }
    ESP_LOGW(TAG, "unknown system callback '%s'", verb);
}
