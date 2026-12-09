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
#include <strings.h>
#include <time.h>
#include <stdarg.h>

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

#if defined(__GNUC__)
/* Optional application-level diagnostic accessor. The capability component does
 * not depend on the HTTP component; the link resolves this weak symbol when the
 * runtime diagnostic module is present. */
extern uint32_t http_server_runtime_diag_alloc_failures(void) __attribute__((weak));
#endif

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
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_TOOLS_EMPTY));
    }
    char header[64];
    char *document = calloc(1, strlen(text) + 128);

    if (!document) {
        free(text);
        return ESP_ERR_NO_MEM;
    }
    cap_im_tg_fmt(header, sizeof(header), ctx->lang, CAP_IM_TG_STR_TOOLS_TITLE, shown);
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
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SYSTEM_FAILED));
    }
    text = calloc(1, CAP_IM_TG_SYS_BUF);
    if (!text) {
        cJSON_Delete(info);
        return ESP_ERR_NO_MEM;
    }
    snprintf(text, CAP_IM_TG_SYS_BUF, "%s", cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SYSTEM_TITLE));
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
            strlcpy(line, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SYSTEM_CPU_UNSUPPORTED), sizeof(line));
        }
        char formatted[96];

        cap_im_tg_fmt(formatted, sizeof(formatted), ctx->lang, CAP_IM_TG_STR_SYSTEM_CPU, line);
        cap_im_tg_system_line(text, CAP_IM_TG_SYS_BUF, &used, formatted);
    }
    if (cJSON_IsObject(memory)) {
        cap_im_tg_format_bytes((uint64_t)cap_im_tg_system_number(memory, "internal_free"),
                               value, sizeof(value));
        cap_im_tg_format_bytes((uint64_t)cap_im_tg_system_number(memory, "internal_total"),
                               value2, sizeof(value2));
        cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_SYSTEM_RAM, value, value2);
        cap_im_tg_system_line(text, CAP_IM_TG_SYS_BUF, &used, line);
        if (cap_im_tg_system_number(memory, "psram_total") > 0) {
            cap_im_tg_format_bytes((uint64_t)cap_im_tg_system_number(memory, "psram_free"),
                                   value, sizeof(value));
            cap_im_tg_format_bytes((uint64_t)cap_im_tg_system_number(memory, "psram_total"),
                                   value2, sizeof(value2));
            cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_SYSTEM_PSRAM, value, value2);
            cap_im_tg_system_line(text, CAP_IM_TG_SYS_BUF, &used, line);
        }
    }
    if (cJSON_IsObject(wifi)) {
        cJSON *connected = cJSON_GetObjectItem(wifi, "connected");

        if (cJSON_IsTrue(connected)) {
            snprintf(line, sizeof(line), "%d dBm",
                     (int)cap_im_tg_system_number(wifi, "rssi"));
        } else {
            strlcpy(line, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_STATUS_WIFI_NONE), sizeof(line));
        }
        char formatted[128];

        cap_im_tg_fmt(formatted, sizeof(formatted), ctx->lang, CAP_IM_TG_STR_SYSTEM_WIFI, line);
        cap_im_tg_system_line(text, CAP_IM_TG_SYS_BUF, &used, formatted);
    }
    if (cJSON_IsObject(storage)) {
        double total = cap_im_tg_system_number(storage, "storage_total");
        double free_bytes = cap_im_tg_system_number(storage, "storage_free");

        if (total > 0) {
            cap_im_tg_format_bytes((uint64_t)free_bytes, value, sizeof(value));
            cap_im_tg_format_bytes((uint64_t)total, value2, sizeof(value2));
            cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_SYSTEM_STORAGE, value, value2);
            cap_im_tg_system_line(text, CAP_IM_TG_SYS_BUF, &used, line);
        }
        double app_size = cap_im_tg_system_number(storage, "app_size");

        if (app_size > 0) {
            cap_im_tg_format_bytes((uint64_t)app_size, value, sizeof(value));
            cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_SYSTEM_FLASH, value);
            cap_im_tg_system_line(text, CAP_IM_TG_SYS_BUF, &used, line);
        }
    }
    double uptime_ms = cap_im_tg_system_number(info, "uptime_ms");

    if (uptime_ms <= 0) {
        uptime_ms = (double)(esp_timer_get_time() / 1000LL);
    }
    cap_im_tg_format_duration((int64_t)(uptime_ms / 1000.0), value, sizeof(value));
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_SYSTEM_UPTIME, value);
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

    snprintf(text, sizeof(text), "%s", cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_VERSION_TITLE));
    used = strlen(text);
    const char *firmware = app ? app->version : claw_get_version();

    cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_VERSION_FIRMWARE,
                  firmware ? firmware : "-");
    cap_im_tg_system_line(text, sizeof(text), &used, line);
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_VERSION_GIT, claw_get_git_version());
    cap_im_tg_system_line(text, sizeof(text), &used, line);
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_VERSION_IDF, esp_get_idf_version());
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

#define CAP_IM_TG_DIAG_HTML_CAP 12288

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool truncated;
} cap_im_tg_diag_html_t;

static void cap_im_tg_diag_append(cap_im_tg_diag_html_t *out, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int written = vsnprintf(out->buf + out->len, out->cap - out->len, fmt, args);
    va_end(args);
    if (written < 0 || (size_t)written >= out->cap - out->len) {
        out->truncated = true;
        out->len = out->cap - 1;
        out->buf[out->len] = '\0';
    } else {
        out->len += (size_t)written;
    }
}

static void cap_im_tg_diag_escape(const char *src, char *dst, size_t size)
{
    size_t used = 0;
    if (!dst || size == 0) return;
    if (!src) src = "";
    for (const char *p = src; *p && used + 1 < size; p++) {
        const char *replacement = NULL;
        switch (*p) {
        case '&': replacement = "&amp;"; break;
        case '<': replacement = "&lt;"; break;
        case '>': replacement = "&gt;"; break;
        default: break;
        }
        if (replacement) {
            size_t n = strlen(replacement);
            if (used + n >= size) break;
            memcpy(dst + used, replacement, n);
            used += n;
        } else {
            dst[used++] = *p;
        }
    }
    dst[used] = '\0';
}

static const char *cap_im_tg_diag_bytes(uint64_t bytes, char *buf, size_t size)
{
    if (bytes >= 1024U * 1024U) {
        snprintf(buf, size, "%.2f MiB", (double)bytes / (1024.0 * 1024.0));
    } else {
        snprintf(buf, size, "%.1f KiB", (double)bytes / 1024.0);
    }
    return buf;
}

static void cap_im_tg_diag_bar(uint32_t used_percent, char *buf, size_t size)
{
    size_t filled = ((size_t)used_percent * 10U + 50U) / 100U;
    if (filled > 10) filled = 10;
    size_t used = 0;
    for (size_t i = 0; i < 10 && used + 4 < size; i++) {
        const char *part = i < filled ? "█" : "░";
        size_t n = strlen(part);
        memcpy(buf + used, part, n);
        used += n;
    }
    buf[used] = '\0';
}

static const char *cap_im_tg_diag_phase(const cap_im_tg_lang_t lang,
                                        claw_core_agent_loop_phase_t phase)
{
    cap_im_tg_i18n_id_t id = CAP_IM_TG_STR_DIAG_PHASE_IDLE;
    switch (phase) {
    case CLAW_CORE_AGENT_LOOP_PHASE_BUILDING_ITERATION_CONTEXT:
    case CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_BUILD_ITERATION_CONTEXT:
        id = CAP_IM_TG_STR_DIAG_PHASE_CONTEXT;
        break;
    case CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_LLM_HTTP:
    case CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP:
        id = CAP_IM_TG_STR_DIAG_PHASE_LLM;
        break;
    case CLAW_CORE_AGENT_LOOP_PHASE_AFTER_LLM_BEFORE_TOOL:
    case CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL:
        id = CAP_IM_TG_STR_DIAG_PHASE_TOOL;
        break;
    case CLAW_CORE_AGENT_LOOP_PHASE_FINALIZING:
        id = CAP_IM_TG_STR_DIAG_PHASE_FINAL;
        break;
    default:
        break;
    }
    return cap_im_tg_tr(lang, id);
}

static const char *cap_im_tg_diag_llm_status(const cap_im_tg_lang_t lang,
                                               claw_llm_request_status_t status)
{
    cap_im_tg_i18n_id_t id = CAP_IM_TG_STR_DIAG_STATUS_NEVER;
    switch (status) {
    case CLAW_LLM_REQUEST_RUNNING: id = CAP_IM_TG_STR_DIAG_STATUS_RUNNING; break;
    case CLAW_LLM_REQUEST_SUCCESS: id = CAP_IM_TG_STR_DIAG_STATUS_SUCCESS; break;
    case CLAW_LLM_REQUEST_INCOMPLETE: id = CAP_IM_TG_STR_DIAG_STATUS_INCOMPLETE; break;
    case CLAW_LLM_REQUEST_CANCELLED: id = CAP_IM_TG_STR_DIAG_STATUS_CANCELLED; break;
    case CLAW_LLM_REQUEST_TIMEOUT: id = CAP_IM_TG_STR_DIAG_STATUS_TIMEOUT; break;
    case CLAW_LLM_REQUEST_ERROR: id = CAP_IM_TG_STR_DIAG_STATUS_ERROR; break;
    default: break;
    }
    return cap_im_tg_tr(lang, id);
}

static void cap_im_tg_diag_memory_line(cap_im_tg_diag_html_t *out,
                                       const char *label,
                                       uint64_t free_bytes,
                                       uint64_t total_bytes,
                                       bool full,
                                       const cap_im_tg_lang_t lang,
                                       bool psram)
{
    uint32_t used_percent = 0;
    uint32_t free_percent = 0;
    char free_text[32];
    char total_text[32];
    char bar[64];

    if (total_bytes) {
        if (free_bytes > total_bytes) free_bytes = total_bytes;
        used_percent = (uint32_t)(((total_bytes - free_bytes) * 100U + total_bytes / 2U) /
                                  total_bytes);
        free_percent = 100U - used_percent;
    }
    cap_im_tg_diag_bytes(free_bytes, free_text, sizeof(free_text));
    cap_im_tg_diag_bytes(total_bytes, total_text, sizeof(total_text));
    cap_im_tg_diag_bar(used_percent, bar, sizeof(bar));
    char memory_line[128];
    cap_im_tg_fmt(memory_line, sizeof(memory_line), lang, CAP_IM_TG_STR_DIAG_MEM_LINE,
                  free_text, total_text, free_percent);
    cap_im_tg_diag_append(out, "<b>%s</b> <code>[%s]</code> %u%% %s\n%s\n",
                          label, bar, used_percent, cap_im_tg_tr(lang, CAP_IM_TG_STR_DIAG_USED),
                          memory_line);
    if (full) {
        char min_text[32];
        char largest_text[32];
        cap_im_tg_diag_bytes((uint64_t)heap_caps_get_minimum_free_size(
                                 psram ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL),
                             min_text, sizeof(min_text));
        cap_im_tg_diag_bytes((uint64_t)heap_caps_get_largest_free_block(
                                 psram ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL),
                             largest_text, sizeof(largest_text));
        cap_im_tg_diag_append(out, "%s: %s · %s: %s\n",
                              cap_im_tg_tr(lang, CAP_IM_TG_STR_DIAG_MIN_HEAP), min_text,
                              cap_im_tg_tr(lang, CAP_IM_TG_STR_DIAG_LARGEST_BLOCK), largest_text);
    }
}

static char *cap_im_tg_build_diag_html(const cap_im_tg_cmd_ctx_t *ctx,
                                       claw_core_handle_t core,
                                       const claw_core_diagnostics_t *diag,
                                       bool llm_ok,
                                       const claw_llm_runtime_diagnostics_t *llm,
                                       uint64_t uptime_s,
                                       bool full)
{
    cap_im_tg_diag_html_t out = {
        .buf = calloc(1, CAP_IM_TG_DIAG_HTML_CAP),
        .cap = CAP_IM_TG_DIAG_HTML_CAP,
    };
    char model[96];
    char firmware[64];
    char git[64];
    char idf[48];
    char uptime[96];
    uint32_t days = (uint32_t)(uptime_s / 86400U);
    uint32_t hours = (uint32_t)((uptime_s / 3600U) % 24U);
    uint32_t minutes = (uint32_t)((uptime_s / 60U) % 60U);
    uint32_t seconds = (uint32_t)(uptime_s % 60U);

    if (!out.buf) return NULL;
    cap_im_tg_diag_escape(diag->model[0] ? diag->model : "unknown", model, sizeof(model));
    cap_im_tg_diag_escape(esp_app_get_description()->version, firmware, sizeof(firmware));
    cap_im_tg_diag_escape(claw_get_git_version(), git, sizeof(git));
    cap_im_tg_diag_escape(esp_get_idf_version(), idf, sizeof(idf));
    cap_im_tg_fmt(uptime, sizeof(uptime), ctx->lang, CAP_IM_TG_STR_DIAG_UPTIME_VALUE,
                  days, hours, minutes, seconds);

    cap_im_tg_diag_append(&out, "<b>🩺 %s</b>\n\n",
                          cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_REPORT_TITLE));
    cap_im_tg_diag_append(&out, "<b>⏱ %s</b>\n%s\n\n",
                          cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_UPTIME), uptime);
    cap_im_tg_diag_append(&out, "<b>🧠 %s</b>\n<code>%s</code> · %s %s\n\n",
                          cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_MODEL), model,
                          cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_VISION),
                          diag->supports_vision ? "✅" : "❌");

    cap_im_tg_diag_append(&out, "<b>💾 %s</b>\n",
                          cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_MEMORY));
    cap_im_tg_diag_memory_line(&out, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_INTERNAL),
                               heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                               heap_caps_get_total_size(MALLOC_CAP_INTERNAL),
                               full, ctx->lang, false);
    if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM)) {
        cap_im_tg_diag_memory_line(&out, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_PSRAM),
                                   heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                                   heap_caps_get_total_size(MALLOC_CAP_SPIRAM),
                                   full, ctx->lang, true);
    }
    if (full) {
        if (http_server_runtime_diag_alloc_failures) {
            cap_im_tg_diag_append(&out, "%s: <b>%u</b>\n\n",
                                  cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_ALLOC_FAILURES),
                                  http_server_runtime_diag_alloc_failures());
        } else {
            cap_im_tg_diag_append(&out, "%s: %s\n\n",
                                  cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_ALLOC_FAILURES),
                                  cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_ALLOC_NA));
        }
    } else {
        cap_im_tg_diag_append(&out, "\n");
    }

    cap_im_tg_diag_append(&out, "<b>⚙️ %s</b>\n",
                          cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_AGENT));
    if (core) {
        cap_im_tg_diag_append(&out, "%s: <b>%s</b> · %s: %u\n",
                              cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_PHASE),
                              cap_im_tg_diag_phase(ctx->lang, diag->phase),
                              cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_QUEUE), diag->queue_depth);
        cap_im_tg_diag_append(&out,
                              "%s: <code>%llu</code> %s / <code>%llu</code> %s · %s: <code>%llu</code>\n",
                              cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_RUNS),
                              (unsigned long long)diag->successful_runs,
                              cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_SUCCESS),
                              (unsigned long long)diag->failed_runs,
                              cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_FAILURES),
                              cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_TOOLS),
                              (unsigned long long)diag->tool_calls);
        if (full) {
            char tool[96];
            cap_im_tg_diag_escape(diag->current_tool[0] ? diag->current_tool : "—",
                                  tool, sizeof(tool));
            cap_im_tg_diag_append(&out,
                                  "%s: %u · %s: %llu\n%s: <code>%s</code> (%u/%u)\n",
                                  cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_ACTIVE_SESSIONS),
                                  diag->active_sessions,
                                  cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_MESSAGES),
                                  (unsigned long long)diag->messages_received,
                                  cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_ACTIVE_TOOL),
                                  tool, diag->active_tool_calls, diag->active_iterations);
            cap_im_tg_diag_append(&out, "%s: <b>%s</b>\n",
                                  cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_LAST_RUN),
                                  diag->last_run_failed
                                      ? cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_FAILED)
                                      : cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_OK));
        }
    } else {
        cap_im_tg_diag_append(&out, "%s: %s\n", cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_PHASE),
                              cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_NA));
    }
    cap_im_tg_diag_append(&out, "\n");

    cap_im_tg_diag_append(&out, "<b>🤖 %s</b>\n",
                          cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_LLM));
    if (llm_ok) {
        cap_im_tg_diag_append(&out,
                              "✅ %s %llu · ❌ %s %llu · ⏱ %s %llu\n%s: <code>%llu/%llu</code>\n",
                              cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_SUCCESS),
                              (unsigned long long)llm->success_count,
                              cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_FAILURES),
                              (unsigned long long)llm->failure_count,
                              cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_TIMEOUTS),
                              (unsigned long long)llm->timeout_count,
                              cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_TOKENS),
                              (unsigned long long)llm->input_tokens_total,
                              (unsigned long long)llm->output_tokens_total);
        if (full) {
            cap_im_tg_diag_append(&out,
                                  "%s: %u ms · %s: %u ms · %s: <b>%s</b>\n",
                                  cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_AVG_LLM),
                                  llm->average_duration_ms,
                                  cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_LAST_LLM),
                                  llm->last_duration_ms,
                                  cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_LLM_STATUS),
                                  cap_im_tg_diag_llm_status(ctx->lang, llm->last_status));
            char before_text[32];
            char after_text[32];
            cap_im_tg_diag_bytes(llm->last_psram_free_before_bytes,
                                 before_text, sizeof(before_text));
            cap_im_tg_diag_bytes(llm->last_psram_free_bytes,
                                 after_text, sizeof(after_text));
            cap_im_tg_diag_append(&out, "%s: %s / %s\n",
                                  cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_PSRAM_LLM),
                                  before_text, after_text);
        }
    } else {
        cap_im_tg_diag_append(&out, "%s\n", cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_NA));
    }

    if (full) {
        cap_im_tg_diag_append(&out, "\n<b>%s</b>\n%s: <code>%s</code>\n%s: <code>%s</code>\n%s: <code>%s</code>\n",
                              cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_BUILD),
                              cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_FIRMWARE), firmware,
                              cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_GIT), git,
                              cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_IDF), idf);
    }
    cap_im_tg_diag_append(&out, "\n<i>%s</i>",
                          cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAG_FULL_HINT));
    if (out.truncated) {
        free(out.buf);
        return NULL;
    }
    return out.buf;
}

esp_err_t cap_im_tg_cmd_diagnostics(const cap_im_tg_cmd_ctx_t *ctx)
{
    cJSON *report = cJSON_CreateObject();
    claw_core_handle_t core = claw_agent_mgr_get_root_core();
    claw_core_diagnostics_t diag = {0};
    claw_llm_runtime_diagnostics_t llm = {0};
    char *json;
    const char *args = ctx->args ? ctx->args : "";
    bool want_json = strcasecmp(args, "json") == 0;
    bool want_full = strcasecmp(args, "full") == 0;
    uint64_t uptime_s = (uint64_t)(esp_timer_get_time() / 1000000LL);

    if (!report) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(report, "kind", "esp-claw-diagnostics");
    cJSON_AddNumberToObject(report, "schema", 1);
    cJSON_AddNumberToObject(report, "uptime_s", (double)uptime_s);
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
    bool llm_ok = claw_llm_runtime_get_diagnostics(CLAW_LLM_SCOPE_PRODUCTION, &llm) == ESP_OK;
    if (llm_ok) {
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
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAGNOSTICS_FAILED));
    }
    esp_err_t err;

    if (want_json) {
        if (strlen(json) > 3500) {
            char caption[96];

            cap_im_tg_fmt(caption, sizeof(caption), ctx->lang, CAP_IM_TG_STR_DIAGNOSTICS_TITLE);
            err = cap_im_tg_api_send_text_document(ctx->chat_id, "diagnostics.json", json, caption);
            if (err != ESP_OK) {
                err = cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAGNOSTICS_FAILED));
            }
        } else {
            err = cap_im_tg_reply(ctx, json);
        }
        free(json);
        return err;
    }

    char *html = cap_im_tg_build_diag_html(ctx, core, &diag, llm_ok, &llm,
                                           uptime_s, want_full);
    free(json);
    if (!html) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAGNOSTICS_FAILED));
    }
    err = cap_im_tg_send_html(ctx->chat_id, html);
    free(html);
    if (err != ESP_OK) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DIAGNOSTICS_FAILED));
    }
    return ESP_OK;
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
            return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_GENERIC));
        }
        snprintf(data, sizeof(data), "cfm:%s", token);
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_BTN_CONFIRM), data);
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_BTN_CANCEL), "dlg:cancel");
        char *markup = cap_im_tg_kb_finish(keyboard);
        esp_err_t err = cap_im_tg_ui_open(ctx,
                                          CAP_IM_TG_UI_CONFIRM,
                                          cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_REBOOT_CONFIRM),
                                          markup);

        free(markup);
        return err;
    }

    char output[256];

    if (cap_im_tg_call_cap("restart_device", "{\"delay_ms\":1500}",
                           output, sizeof(output)) != ESP_OK) {
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_REBOOT_FAILED, "restart_device");
        return cap_im_tg_ui_close(ctx, text);
    }
    return cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_REBOOT_DONE));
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
