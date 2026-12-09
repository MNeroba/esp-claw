/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * LLM commands: /model, /reasoning, /tokens, /usage.
 *
 * All changes go through the existing llm_config capability, which owns the
 * NVS-backed configuration and applies it to the running agent without a
 * reboot. No API key is ever rendered.
 */
#include "cap_im_tg_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "llm/claw_llm_runtime.h"

static const char *TAG = "cap_im_tg_llm";

#define CAP_IM_TG_LLM_BUF 1536
#define CAP_IM_TG_MODEL_ID_MAX 64

static cJSON *cap_im_tg_llm_status(void)
{
    char output[CAP_IM_TG_LLM_BUF];
    cJSON *root = NULL;

    if (cap_im_tg_call_cap("llm_config_command",
                           "{\"command\":\"status_json\"}",
                           output,
                           sizeof(output)) != ESP_OK) {
        return NULL;
    }
    /* The capability may wrap the JSON in text on older builds. */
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

static esp_err_t cap_im_tg_llm_apply(const char *command_format, const char *value)
{
    char command[192];
    char input[256];
    char output[512];
    cJSON *body;
    char *input_json;
    esp_err_t err;

    snprintf(command, sizeof(command), command_format, value);
    body = cJSON_CreateObject();
    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(body, "command", command);
    input_json = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!input_json) {
        return ESP_ERR_NO_MEM;
    }
    err = cap_im_tg_call_cap("llm_config_command", input_json, output, sizeof(output));
    free(input_json);
    return err;
}

static const char *cap_im_tg_llm_field(cJSON *root, const char *name)
{
    cJSON *item = cJSON_GetObjectItem(root, name);

    return cJSON_IsString(item) && item->valuestring ? item->valuestring : "";
}

static bool cap_im_tg_llm_supports(cJSON *root, const char *name)
{
    cJSON *item = cJSON_GetObjectItem(root, name);

    return cJSON_IsTrue(item);
}

static void cap_im_tg_llm_close_button(cJSON *keyboard)
{
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(cap_im_tg_lang_current(), CAP_IM_TG_STR_BTN_CLOSE),
                           "dlg:close");
}

static esp_err_t cap_im_tg_model_menu(const cap_im_tg_cmd_ctx_t *ctx,
                                      cJSON *status,
                                      const char *note)
{
    const char *model = cap_im_tg_llm_field(status, "model");
    const char *backend = cap_im_tg_llm_field(status, "backend_type");
    char text[640];
    size_t used = 0;
    char line[160];
    cJSON *keyboard = NULL;
    int options = 0;

    cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_MODEL_TITLE,
                  model[0] ? model : cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_MODEL_UNKNOWN));
    used = strlen(text);
    if (backend[0]) {
        cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_MODEL_PROVIDER, backend);
        snprintf(text + used, sizeof(text) - used, "\n%s", line);
        used = strlen(text);
    }
    if (note && note[0]) {
        snprintf(text + used, sizeof(text) - used, "\n\n%s", note);
        used = strlen(text);
    }
    cJSON *opts = cJSON_GetObjectItem(status, "model_options");
    cJSON *item = NULL;

    if (cJSON_IsArray(opts)) {
        cJSON_ArrayForEach(item, opts) {
            const char *value = cJSON_GetStringValue(item);
            char token[16];
            char data[32];

            if (!value || !value[0]) {
                continue;
            }
            if (!keyboard) {
                keyboard = cap_im_tg_kb_new();
            }
            if (!keyboard ||
                    cap_im_tg_cb_store("model", value, CAP_IM_TG_MENU_TTL_MS,
                                       false, token, sizeof(token)) != ESP_OK) {
                continue;
            }
            snprintf(data, sizeof(data), "llm:m:%s", token);
            if (cap_im_tg_kb_add(keyboard, value, data) == ESP_OK) {
                options++;
            }
        }
    }
    if (options > 0) {
        cap_im_tg_llm_close_button(keyboard);
        char *markup = cap_im_tg_kb_finish(keyboard);

        return cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_MENU, text, markup);
    }
    cJSON_Delete(keyboard);
    snprintf(text + used, sizeof(text) - used, "\n\n%s",
             cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_MODEL_USAGE));
    return cap_im_tg_ui_update(ctx, text, NULL);
}

esp_err_t cap_im_tg_cmd_model(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *requested = cap_im_tg_trim(ctx->args);
    cJSON *status = cap_im_tg_llm_status();

    if (!status) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_LLM_UNAVAILABLE));
    }
    if (!requested[0]) {
        esp_err_t err = cap_im_tg_model_menu(ctx, status, NULL);

        cJSON_Delete(status);
        return err;
    }

    char model[CAP_IM_TG_MODEL_ID_MAX];
    char note[256];
    esp_err_t err = cap_im_tg_llm_apply("model %s", requested);

    if (err != ESP_OK) {
        cap_im_tg_fmt(note, sizeof(note), ctx->lang, CAP_IM_TG_STR_MODEL_FAILED, esp_err_to_name(err));
        /* Keep the menu: the administrator can pick another model. */
        if (status) {
            esp_err_t render_err = cap_im_tg_model_menu(ctx, status, note);

            cJSON_Delete(status);
            return render_err;
        }
        return cap_im_tg_ui_close(ctx, note);
    }
    cJSON_Delete(status);
    strlcpy(model, requested, sizeof(model));
    cap_im_tg_fmt(note, sizeof(note), ctx->lang, CAP_IM_TG_STR_MODEL_SET_OK, model);
    status = cap_im_tg_llm_status();
    if (!status) {
        return cap_im_tg_ui_close(ctx, note);
    }
    err = cap_im_tg_model_menu(ctx, status, note);
    cJSON_Delete(status);
    return err;
}

static void cap_im_tg_llm_option_keyboard(cJSON *status,
                                          const char *field,
                                          const char *verb,
                                          const char *current,
                                          char **out_markup,
                                          int *out_count)
{
    cJSON *options = cJSON_GetObjectItem(status, field);
    cJSON *item = NULL;
    cJSON *keyboard = NULL;

    *out_markup = NULL;
    *out_count = 0;
    if (!cJSON_IsArray(options)) {
        return;
    }
    cJSON_ArrayForEach(item, options) {
        const char *value = cJSON_GetStringValue(item);
        char data[32];
        char label[48];

        if (!value || !value[0]) {
            continue;
        }
        if (!keyboard) {
            keyboard = cap_im_tg_kb_new();
        }
        if (current && strcmp(current, value) == 0) {
            snprintf(label, sizeof(label), "◆ %s", value);
        } else {
            snprintf(label, sizeof(label), "%s", value);
        }
        snprintf(data, sizeof(data), "llm:%s:%s", verb, value);
        if (cap_im_tg_kb_add(keyboard, label, data) == ESP_OK) {
            (*out_count)++;
        }
    }
    if (keyboard) {
        cap_im_tg_llm_close_button(keyboard);
        *out_markup = cap_im_tg_kb_finish(keyboard);
    }
}

esp_err_t cap_im_tg_cmd_reasoning(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *requested = cap_im_tg_trim(ctx->args);
    cJSON *status = cap_im_tg_llm_status();
    char text[640];
    char *markup = NULL;
    int count = 0;
    esp_err_t err;

    if (!status) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_LLM_UNAVAILABLE));
    }
    const char *current = cap_im_tg_llm_field(status, "reasoning_effort");
    char note[256] = {0};

    if (requested[0]) {
        cJSON *options = cJSON_GetObjectItem(status, "reasoning_options");
        cJSON *item = NULL;
        bool supported = false;

        cJSON_ArrayForEach(item, options) {
            const char *value = cJSON_GetStringValue(item);

            if (value && strcasecmp(value, requested) == 0) {
                supported = true;
                break;
            }
        }
        if (!supported) {
            char allowed[256] = {0};
            size_t used_allowed = 0;

            cJSON_ArrayForEach(item, options) {
                const char *value = cJSON_GetStringValue(item);
                int written;

                if (!value) {
                    continue;
                }
                written = snprintf(allowed + used_allowed, sizeof(allowed) - used_allowed,
                                   "%s%s", used_allowed ? "|" : "", value);
                if (written <= 0 || (size_t)written >= sizeof(allowed) - used_allowed) {
                    break;
                }
                used_allowed += (size_t)written;
            }
            /* Keep the menu: the administrator can pick another level. */
            cap_im_tg_fmt(note, sizeof(note), ctx->lang, CAP_IM_TG_STR_REASONING_INVALID,
                          allowed[0] ? allowed : "none|low|medium|high");
        } else {
            err = cap_im_tg_llm_apply("reasoning %s", requested);
            cJSON_Delete(status);
            if (err != ESP_OK) {
                cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_MODEL_FAILED,
                              esp_err_to_name(err));
                return cap_im_tg_ui_close(ctx, text);
            }
            status = cap_im_tg_llm_status();
            if (!status) {
                return cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_REASONING_OK));
            }
            cap_im_tg_fmt(note, sizeof(note), ctx->lang, CAP_IM_TG_STR_REASONING_OK, requested);
            current = cap_im_tg_llm_field(status, "reasoning_effort");
        }
    }

    cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_REASONING_TITLE,
                  current[0] ? current : "-");
    size_t used = strlen(text);

    snprintf(text + used, sizeof(text) - used, "\n%s",
             cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_REASONING_NOTE));
    used = strlen(text);
    if (note[0]) {
        snprintf(text + used, sizeof(text) - used, "\n\n%s", note);
    }
    cap_im_tg_llm_option_keyboard(status, "reasoning_options", "r", current, &markup, &count);
    err = cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_MENU, text, count > 0 ? markup : NULL);
    free(markup);
    cJSON_Delete(status);
    return err;
}

esp_err_t cap_im_tg_cmd_tokens(const cap_im_tg_cmd_ctx_t *ctx);

static esp_err_t cap_im_tg_llm_set_tokens(const cap_im_tg_cmd_ctx_t *ctx, uint32_t tokens)
{
    char text[160];
    char value[16];

    if (tokens < CAP_IM_TG_MAX_TOKENS_MIN || tokens > CAP_IM_TG_MAX_TOKENS_MAX) {
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_TOKENS_INVALID,
                      CAP_IM_TG_MAX_TOKENS_MIN, CAP_IM_TG_MAX_TOKENS_MAX);
        return cap_im_tg_ui_update(ctx, text, NULL);
    }
    snprintf(value, sizeof(value), "%u", (unsigned)tokens);
    esp_err_t err = cap_im_tg_llm_apply("max-tokens %s", value);

    if (err != ESP_OK) {
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_MODEL_FAILED, esp_err_to_name(err));
        return cap_im_tg_ui_close(ctx, text);
    }
    /* Re-render the tokens menu with the new current value. */
    cap_im_tg_cmd_ctx_t next = *ctx;

    next.args = "";
    return cap_im_tg_cmd_tokens(&next);
}

esp_err_t cap_im_tg_cmd_tokens(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *requested = cap_im_tg_trim(ctx->args);
    cJSON *status = cap_im_tg_llm_status();
    char text[512];
    char *markup = NULL;
    cJSON *keyboard = NULL;
    int count = 0;
    esp_err_t err;

    if (!status) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_LLM_UNAVAILABLE));
    }
    if (requested[0]) {
        uint32_t tokens = 0;

        if (!cap_im_tg_parse_u32(requested,
                                 CAP_IM_TG_MAX_TOKENS_MIN,
                                 CAP_IM_TG_MAX_TOKENS_MAX,
                                 &tokens)) {
            cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_TOKENS_INVALID,
                          CAP_IM_TG_MAX_TOKENS_MIN, CAP_IM_TG_MAX_TOKENS_MAX);
            cJSON_Delete(status);
            return cap_im_tg_ui_update(ctx, text, NULL);
        }
        cJSON_Delete(status);
        return cap_im_tg_llm_set_tokens(ctx, tokens);
    }

    cJSON *current_json = cJSON_GetObjectItem(status, "max_tokens");
    int current = cJSON_IsNumber(current_json) ? (int)current_json->valuedouble : 0;
    char current_text[24];

    snprintf(current_text, sizeof(current_text), "%d", current);
    cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_TOKENS_TITLE,
                  current > 0 ? current_text : "-");
    size_t used = strlen(text);

    snprintf(text + used, sizeof(text) - used, "\n\n%s",
             cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_TOKENS_CHOOSE));
    keyboard = cap_im_tg_kb_new();
    if (keyboard) {
        static const uint32_t s_choices[] = { 8192, 16384, 32768 };

        for (size_t i = 0; i < sizeof(s_choices) / sizeof(s_choices[0]); i++) {
            char data[24];
            char label[32];

            if ((uint32_t)current == s_choices[i]) {
                snprintf(label, sizeof(label), "◆ %u", (unsigned)s_choices[i]);
            } else {
                snprintf(label, sizeof(label), "%u", (unsigned)s_choices[i]);
            }
            snprintf(data, sizeof(data), "llm:t:%u", (unsigned)s_choices[i]);
            if (cap_im_tg_kb_add(keyboard, label, data) == ESP_OK) {
                count++;
            }
        }
        if (cap_im_tg_kb_add(keyboard,
                             cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_BTN_MANUAL),
                             "llm:t:m") == ESP_OK) {
            count++;
        }
        cap_im_tg_llm_close_button(keyboard);
        if (count > 0) {
            markup = cap_im_tg_kb_finish(keyboard);
        } else {
            cJSON_Delete(keyboard);
        }
    }
    err = cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_MENU, text, markup);
    free(markup);
    cJSON_Delete(status);
    return err;
}

esp_err_t cap_im_tg_cmd_usage(const cap_im_tg_cmd_ctx_t *ctx)
{
    claw_llm_runtime_diagnostics_t production = {0};
    claw_llm_runtime_diagnostics_t diagnostic = {0};
    char text[1024];
    size_t used = 0;
    char line[256];
    char cached[64];
    char cost[48];
    esp_err_t err;

    err = claw_llm_runtime_get_diagnostics(CLAW_LLM_SCOPE_PRODUCTION, &production);
    if (err != ESP_OK) {
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_USAGE_FAILED, esp_err_to_name(err));
        return cap_im_tg_reply(ctx, text);
    }
    (void)claw_llm_runtime_get_diagnostics(CLAW_LLM_SCOPE_DIAGNOSTIC, &diagnostic);

    snprintf(text, sizeof(text), "%s", cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_USAGE_TITLE));
    used = strlen(text);
    char counters[320];

    cap_im_tg_fmt(counters, sizeof(counters), ctx->lang, CAP_IM_TG_STR_USAGE_REQUESTS,
                  (unsigned)production.success_count,
                  (unsigned)production.failure_count,
                  (unsigned)production.timeout_count,
                  (unsigned)production.cancelled_count,
                  (unsigned)production.incomplete_count);
    snprintf(text + used, sizeof(text) - used, "\n%s", counters);
    used = strlen(text);

    cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_USAGE_TOKENS,
                  (unsigned)production.input_tokens_total,
                  (unsigned)production.output_tokens_total,
                  (unsigned)production.reasoning_tokens_total);
    snprintf(text + used, sizeof(text) - used, "\n%s", line);
    used = strlen(text);

    if (production.cached_input_available) {
        snprintf(cached, sizeof(cached), "%llu",
                 (unsigned long long)production.cached_input_tokens_total);
    } else {
        strlcpy(cached, "-", sizeof(cached));
    }
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_USAGE_CACHED, cached);
    snprintf(text + used, sizeof(text) - used, "\n%s", line);
    used = strlen(text);

    cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_USAGE_LAST,
                  (unsigned)production.last_prompt_tokens,
                  (unsigned)production.last_completion_tokens,
                  (unsigned)production.last_duration_ms);
    snprintf(text + used, sizeof(text) - used, "\n%s", line);
    used = strlen(text);

    cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_USAGE_AVERAGE,
                  (unsigned)production.average_duration_ms);
    snprintf(text + used, sizeof(text) - used, "\n%s", line);
    used = strlen(text);

    if (production.total_cost_available) {
        snprintf(cost, sizeof(cost), "$%.4f", production.total_cost_usd);
    } else {
        strlcpy(cost, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_USAGE_COST_UNKNOWN), sizeof(cost));
    }
    cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_USAGE_COST, cost);
    snprintf(text + used, sizeof(text) - used, "\n%s", line);
    used = strlen(text);

    if (diagnostic.success_count + diagnostic.failure_count + diagnostic.timeout_count +
            diagnostic.cancelled_count + diagnostic.incomplete_count > 0) {
        cap_im_tg_fmt(line, sizeof(line), ctx->lang, CAP_IM_TG_STR_USAGE_DIAGNOSTICS,
                      (unsigned)(diagnostic.success_count + diagnostic.failure_count +
                                 diagnostic.timeout_count + diagnostic.cancelled_count +
                                 diagnostic.incomplete_count));
        snprintf(text + used, sizeof(text) - used, "\n%s", line);
    }
    return cap_im_tg_reply(ctx, text);
}

void cap_im_tg_cmd_llm_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                const char *verb,
                                const char *arg)
{
    char value[CAP_IM_TG_MODEL_ID_MAX];

    if (!ctx || !verb || !arg) {
        return;
    }
    if (strcmp(verb, "m") == 0) {
        if (cap_im_tg_cb_lookup("model", arg, value, sizeof(value)) != CAP_IM_TG_CB_OK) {
            (void)cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_PENDING_EXPIRED));
            return;
        }
        cap_im_tg_cmd_ctx_t model_ctx = *ctx;

        model_ctx.args = value;
        (void)cap_im_tg_cmd_model(&model_ctx);
        return;
    }
    if (strcmp(verb, "r") == 0) {
        cap_im_tg_cmd_ctx_t reasoning_ctx = *ctx;

        reasoning_ctx.args = arg;
        (void)cap_im_tg_cmd_reasoning(&reasoning_ctx);
        return;
    }
    if (strcmp(verb, "t") == 0) {
        if (strcmp(arg, "m") == 0) {
            char prompt[256];

            cap_im_tg_fmt(prompt, sizeof(prompt), ctx->lang, CAP_IM_TG_STR_TOKENS_USAGE,
                          CAP_IM_TG_MAX_TOKENS_MIN, CAP_IM_TG_MAX_TOKENS_MAX);
            cap_im_tg_pending_set(CAP_IM_TG_PENDING_TOKENS);
            (void)cap_im_tg_ui_update(ctx, prompt, NULL);
            return;
        }
        uint32_t tokens = 0;

        if (cap_im_tg_parse_u32(arg,
                                CAP_IM_TG_MAX_TOKENS_MIN,
                                CAP_IM_TG_MAX_TOKENS_MAX,
                                &tokens)) {
            (void)cap_im_tg_llm_set_tokens(ctx, tokens);
        }
        return;
    }
    ESP_LOGW(TAG, "unknown llm callback '%s'", verb);
}
