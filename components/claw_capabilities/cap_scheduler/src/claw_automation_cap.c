/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Automation capabilities: the single tool surface shared by the LLM,
 * Telegram (via the gateway) and the web API.
 */
#include "claw_automation_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_cap.h"
#include "esp_log.h"

static const char *TAG = "claw_automation_cap";

#define AUTOMATION_CAP_OUTPUT 8192

static esp_err_t copy_json(const char *json, char *output, size_t output_size)
{
    if (!json) {
        return ESP_ERR_NO_MEM;
    }
    if (strlen(json) >= output_size) {
        snprintf(output, output_size, "{\"error\":\"response_too_large\"}");
        free((void *)json);
        return ESP_ERR_INVALID_SIZE;
    }
    strlcpy(output, json, output_size);
    free((void *)json);
    return ESP_OK;
}

static esp_err_t execute_list(const char *input_json,
                              const claw_cap_call_context_t *ctx,
                              char *output,
                              size_t output_size)
{
    (void)ctx;
    cJSON *root = input_json && input_json[0] ? cJSON_Parse(input_json) : NULL;
    uint32_t offset = 0;
    uint32_t limit = 50;
    const char *query = NULL;

    if (cJSON_IsObject(root)) {
        cJSON *value = cJSON_GetObjectItem(root, "offset");

        if (cJSON_IsNumber(value) && value->valuedouble >= 0) {
            offset = (uint32_t)value->valuedouble;
        }
        value = cJSON_GetObjectItem(root, "limit");
        if (cJSON_IsNumber(value) && value->valuedouble > 0) {
            limit = (uint32_t)value->valuedouble;
        }
        query = cJSON_GetStringValue(cJSON_GetObjectItem(root, "query"));
    }
    char *json = NULL;
    esp_err_t err = claw_automation_list_json(offset, limit > 100 ? 100 : limit, query, &json);
    cJSON_Delete(root); /* query is borrowed from root until the list call returns. */

    if (err != ESP_OK) {
        snprintf(output, output_size, "{\"error\":\"%s\"}", esp_err_to_name(err));
        return err;
    }
    return copy_json(json, output, output_size);
}

static esp_err_t execute_get(const char *input_json,
                             const claw_cap_call_context_t *ctx,
                             char *output,
                             size_t output_size)
{
    (void)ctx;
    cJSON *root = cJSON_Parse(input_json);

    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "id"));
    bool with_instruction = cJSON_IsTrue(cJSON_GetObjectItem(root, "with_instruction"));
    char *json = NULL;
    esp_err_t err = id ? claw_automation_get_json(id, with_instruction, &json) :
                      ESP_ERR_INVALID_ARG;

    cJSON_Delete(root);
    if (err != ESP_OK) {
        snprintf(output, output_size, "{\"error\":\"%s\"}", esp_err_to_name(err));
        return err;
    }
    return copy_json(json, output, output_size);
}

static esp_err_t execute_create(const char *input_json,
                                const claw_cap_call_context_t *ctx,
                                char *output,
                                size_t output_size)
{
    (void)ctx;
    cJSON *root = cJSON_Parse(input_json);

    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    cJSON *def_json = cJSON_GetObjectItem(root, "definition");

    if (!cJSON_IsObject(def_json)) {
        def_json = root;
    }
    claw_automation_def_t def;

    esp_err_t err = claw_automation_def_from_json(def_json, &def);
    const char *instruction = cJSON_GetStringValue(
                                  cJSON_GetObjectItem(root, "instruction"));
    char id[CLAW_AUTOMATION_ID_LEN] = {0};

    if (err == ESP_OK) {
        err = claw_automation_create(&def, instruction ? instruction : "", id, sizeof(id));
    }
    cJSON_Delete(root);
    if (err != ESP_OK) {
        snprintf(output, output_size, "{\"error\":\"%s\"}", esp_err_to_name(err));
        return err;
    }
    snprintf(output, output_size, "{\"id\":\"%s\",\"enabled\":true}", id);
    return ESP_OK;
}

static esp_err_t execute_update(const char *input_json,
                                const claw_cap_call_context_t *ctx,
                                char *output,
                                size_t output_size)
{
    (void)ctx;
    cJSON *root = cJSON_Parse(input_json);

    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "id"));
    cJSON *def_json = cJSON_GetObjectItem(root, "definition");

    if (!cJSON_IsObject(def_json)) {
        def_json = root;
    }
    claw_automation_def_t def;
    esp_err_t err = id ? claw_automation_def_from_json(def_json, &def) :
                      ESP_ERR_INVALID_ARG;
    const char *instruction = cJSON_GetStringValue(
                                  cJSON_GetObjectItem(root, "instruction"));
    uint32_t revision = 0;
    cJSON *rev = cJSON_GetObjectItem(root, "revision");

    if (cJSON_IsNumber(rev)) {
        revision = (uint32_t)rev->valuedouble;
    }
    if (err == ESP_OK) {
        err = claw_automation_update(id, &def, instruction ? instruction : "", revision);
    }
    /* id is borrowed from root: format the response before releasing it. */
    if (err != ESP_OK) {
        snprintf(output, output_size, "{\"error\":\"%s\"}", esp_err_to_name(err));
    } else {
        snprintf(output, output_size, "{\"id\":\"%s\",\"updated\":true}", id);
    }
    cJSON_Delete(root);
    return err;
}

static esp_err_t execute_delete(const char *input_json,
                                const claw_cap_call_context_t *ctx,
                                char *output,
                                size_t output_size)
{
    (void)ctx;
    cJSON *root = cJSON_Parse(input_json);

    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "id"));
    esp_err_t err = id ? claw_automation_remove(id) : ESP_ERR_INVALID_ARG;

    cJSON_Delete(root);
    snprintf(output, output_size, "{\"deleted\":%s}", err == ESP_OK ? "true" : "false");
    return err;
}

static esp_err_t execute_run(const char *input_json,
                             const claw_cap_call_context_t *ctx,
                             char *output,
                             size_t output_size)
{
    (void)ctx;
    cJSON *root = cJSON_Parse(input_json);

    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "id"));
    char exec_id[CLAW_AUTOMATION_EXEC_ID_LEN] = {0};
    esp_err_t err = id ? claw_automation_run_now(id, exec_id, sizeof(exec_id)) :
                      ESP_ERR_INVALID_ARG;

    cJSON_Delete(root);
    if (err != ESP_OK) {
        snprintf(output, output_size, "{\"error\":\"%s\"}", esp_err_to_name(err));
        return err;
    }
    snprintf(output, output_size, "{\"execution_id\":\"%s\",\"queued\":true}", exec_id);
    return ESP_OK;
}

static esp_err_t execute_cancel(const char *input_json,
                                const claw_cap_call_context_t *ctx,
                                char *output,
                                size_t output_size)
{
    (void)ctx;
    cJSON *root = cJSON_Parse(input_json);

    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    const char *exec_id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "execution_id"));
    esp_err_t err = exec_id ? claw_automation_cancel(exec_id) : ESP_ERR_INVALID_ARG;

    cJSON_Delete(root);
    snprintf(output, output_size, "{\"cancelled\":%s}", err == ESP_OK ? "true" : "false");
    return err;
}

static esp_err_t execute_history(const char *input_json,
                                 const claw_cap_call_context_t *ctx,
                                 char *output,
                                 size_t output_size)
{
    (void)ctx;
    cJSON *root = cJSON_Parse(input_json);

    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "id"));
    uint32_t offset = 0;
    uint32_t limit = 20;
    cJSON *value = cJSON_GetObjectItem(root, "offset");

    if (cJSON_IsNumber(value) && value->valuedouble >= 0) {
        offset = (uint32_t)value->valuedouble;
    }
    value = cJSON_GetObjectItem(root, "limit");
    if (cJSON_IsNumber(value) && value->valuedouble > 0) {
        limit = (uint32_t)value->valuedouble;
    }
    char *json = NULL;
    esp_err_t err = claw_automation_history_json(id, offset,
                                                 limit > 50 ? 50 : limit, &json);

    cJSON_Delete(root);
    if (err != ESP_OK) {
        snprintf(output, output_size, "{\"error\":\"%s\"}", esp_err_to_name(err));
        return err;
    }
    return copy_json(json, output, output_size);
}

static esp_err_t execute_preview(const char *input_json,
                                 const claw_cap_call_context_t *ctx,
                                 char *output,
                                 size_t output_size)
{
    (void)ctx;
    cJSON *root = cJSON_Parse(input_json);

    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    cJSON *def_json = cJSON_GetObjectItem(root, "definition");
    claw_automation_def_t def;
    esp_err_t err;

    if (cJSON_IsObject(def_json)) {
        err = claw_automation_def_from_json(def_json, &def);
    } else {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "id"));
        char *instruction = NULL;

        err = id ? claw_automation_store_load_def(id, &def, &instruction) :
              ESP_ERR_INVALID_ARG;
        free(instruction);
    }
    uint32_t count = 5;
    cJSON *value = cJSON_GetObjectItem(root, "count");

    if (cJSON_IsNumber(value) && value->valuedouble > 0 && value->valuedouble <= 8) {
        count = (uint32_t)value->valuedouble;
    }
    cJSON_Delete(root);
    if (err != ESP_OK) {
        snprintf(output, output_size, "{\"error\":\"%s\"}", esp_err_to_name(err));
        return err;
    }
    char *json = NULL;

    err = claw_automation_preview_json(&def, count, &json);
    if (err != ESP_OK) {
        snprintf(output, output_size, "{\"error\":\"%s\"}", esp_err_to_name(err));
        return err;
    }
    return copy_json(json, output, output_size);
}

static esp_err_t execute_dispatch(const char *input_json,
                                  const claw_cap_call_context_t *ctx,
                                  char *output,
                                  size_t output_size)
{
    (void)ctx;
    cJSON *root = cJSON_Parse(input_json);

    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "automation_id"));
    const char *event_id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "event_id"));
    esp_err_t err = id ? claw_automation_dispatch(id, event_id) : ESP_ERR_INVALID_ARG;

    cJSON_Delete(root);
    snprintf(output, output_size, "{\"queued\":%s}", err == ESP_OK ? "true" : "false");
    return err;
}

static esp_err_t execute_draft(const char *input_json,
                               const claw_cap_call_context_t *ctx,
                               char *output,
                               size_t output_size)
{
    cJSON *root = cJSON_Parse(input_json);

    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    const char *instruction = cJSON_GetStringValue(
                                  cJSON_GetObjectItem(root, "instruction"));
    cJSON *delivery = cJSON_GetObjectItem(root, "delivery");

    if (cJSON_IsObject(delivery) && ctx && ctx->chat_id && ctx->chat_id[0]) {
        cJSON *chat = cJSON_GetObjectItem(delivery, "chat_id");

        if (!cJSON_IsString(chat) || !chat->valuestring[0]) {
            cJSON *value = cJSON_CreateString(ctx->chat_id);
            if (!value) {
                cJSON_Delete(root);
                return ESP_ERR_NO_MEM;
            }
            bool added = chat ?
                         cJSON_ReplaceItemInObject(delivery, "chat_id", value) :
                         cJSON_AddItemToObject(delivery, "chat_id", value);
            if (!added) {
                cJSON_Delete(value);
                cJSON_Delete(root);
                return ESP_ERR_NO_MEM;
            }
        }
    }
    char *def_json = cJSON_PrintUnformatted(root);
    char draft_id[CLAW_AUTOMATION_DRAFT_LEN] = {0};
    char *summary = calloc(1, CLAW_AUTOMATION_DRAFT_PREVIEW_MAX);

    if (!def_json || !summary) {
        free(def_json);
        free(summary);
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    const char *owner = "web";

    if (ctx && ctx->channel && strcmp(ctx->channel, "telegram") == 0) {
        owner = ctx->chat_id ? ctx->chat_id : "";
    } else if (ctx && ctx->session_id && ctx->session_id[0]) {
        /* Scope Web Chat drafts to the session that produced them. Older
         * drafts without a session keep the legacy "web" owner. */
        owner = ctx->session_id;
    }
    esp_err_t err = claw_automation_create_draft(def_json,
                                                 instruction ? instruction : "",
                                                 owner,
                                                 draft_id, sizeof(draft_id),
                                                 summary,
                                                 CLAW_AUTOMATION_DRAFT_PREVIEW_MAX);

    /* instruction points into the input tree. Keep it alive until saved. */
    cJSON_Delete(root);
    free(def_json);
    if (err != ESP_OK) {
        snprintf(output, output_size, "{\"error\":\"%s\"}", esp_err_to_name(err));
        free(summary);
        return err;
    }
    cJSON *result = cJSON_CreateObject();

    if (!result) {
        free(summary);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(result, "draft_id", draft_id);
    cJSON_AddStringToObject(result, "summary", summary);
    cJSON_AddBoolToObject(result, "requires_confirmation", true);
    char *rendered = cJSON_PrintUnformatted(result);

    cJSON_Delete(result);
    if (!rendered) {
        free(summary);
        return ESP_ERR_NO_MEM;
    }
    err = copy_json(rendered, output, output_size);
    if (err == ESP_OK && summary[0]) {
        ESP_LOGI(TAG, "draft %s prepared", draft_id);
    }
    free(summary);
    return err;
}

static esp_err_t execute_confirm(const char *input_json,
                                 const claw_cap_call_context_t *ctx,
                                 char *output,
                                 size_t output_size)
{
    (void)ctx;
    cJSON *root = cJSON_Parse(input_json);

    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    const char *draft_id = cJSON_GetStringValue(
                               cJSON_GetObjectItem(root, "draft_id"));
    char id[CLAW_AUTOMATION_ID_LEN] = {0};
    const char *owner = ctx && ctx->chat_id ? ctx->chat_id : "";
    esp_err_t err = draft_id ? claw_automation_confirm_draft(draft_id, owner, id,
                                                          sizeof(id)) :
                      ESP_ERR_INVALID_ARG;

    cJSON_Delete(root);
    if (err != ESP_OK) {
        snprintf(output, output_size, "{\"error\":\"%s\"}", esp_err_to_name(err));
        return err;
    }
    snprintf(output, output_size, "{\"id\":\"%s\",\"enabled\":true}", id);
    return ESP_OK;
}

static const claw_cap_descriptor_t s_automation_descriptors[] = {
    {
        .id = "automation_list",
        .name = "automation_list",
        .family = "automation",
        .description = "List autonomous automations (tasks) with schedule, state and delivery.",
        .kind = CLAW_CAP_KIND_HYBRID,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"offset\":{\"type\":\"integer\"},\"limit\":{\"type\":\"integer\"},\"query\":{\"type\":\"string\"}}}",
        .execute = execute_list,
    },
    {
        .id = "automation_get",
        .name = "automation_get",
        .family = "automation",
        .description = "Get one automation definition, optionally with its instruction.",
        .kind = CLAW_CAP_KIND_HYBRID,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"id\":{\"type\":\"string\"},\"with_instruction\":{\"type\":\"boolean\"}},\"required\":[\"id\"]}",
        .execute = execute_get,
    },
    {
        .id = "automation_create",
        .name = "automation_create",
        .family = "automation",
        .description = "Create an autonomous automation (reminder/agent_task/monitoring/capability_task).",
        .kind = CLAW_CAP_KIND_HYBRID,
        .cap_flags = 0,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"definition\":{\"type\":\"object\"},\"instruction\":{\"type\":\"string\"}},\"required\":[\"definition\"]}",
        .execute = execute_create,
    },
    {
        .id = "automation_update",
        .name = "automation_update",
        .family = "automation",
        .description = "Update an automation definition; use revision for conflict detection.",
        .kind = CLAW_CAP_KIND_HYBRID,
        .cap_flags = 0,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"id\":{\"type\":\"string\"},\"definition\":{\"type\":\"object\"},\"instruction\":{\"type\":\"string\"},\"revision\":{\"type\":\"integer\"}},\"required\":[\"id\",\"definition\"]}",
        .execute = execute_update,
    },
    {
        .id = "automation_delete",
        .name = "automation_delete",
        .family = "automation",
        .description = "Delete an automation and its scheduler entry.",
        .kind = CLAW_CAP_KIND_HYBRID,
        .cap_flags = 0,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"id\":{\"type\":\"string\"}},\"required\":[\"id\"]}",
        .execute = execute_delete,
    },
    {
        .id = "automation_run_now",
        .name = "automation_run_now",
        .family = "automation",
        .description = "Queue an immediate execution and return its execution id.",
        .kind = CLAW_CAP_KIND_HYBRID,
        .cap_flags = 0,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"id\":{\"type\":\"string\"}},\"required\":[\"id\"]}",
        .execute = execute_run,
    },
    {
        .id = "automation_cancel",
        .name = "automation_cancel",
        .family = "automation",
        .description = "Cancel a queued or running automation execution.",
        .kind = CLAW_CAP_KIND_HYBRID,
        .cap_flags = 0,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"execution_id\":{\"type\":\"string\"}},\"required\":[\"execution_id\"]}",
        .execute = execute_cancel,
    },
    {
        .id = "automation_history",
        .name = "automation_history",
        .family = "automation",
        .description = "List execution history, newest first.",
        .kind = CLAW_CAP_KIND_HYBRID,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"id\":{\"type\":\"string\"},\"offset\":{\"type\":\"integer\"},\"limit\":{\"type\":\"integer\"}}}",
        .execute = execute_history,
    },
    {
        .id = "automation_preview",
        .name = "automation_preview",
        .family = "automation",
        .description = "Preview the next run times for a definition (same logic as the scheduler).",
        .kind = CLAW_CAP_KIND_HYBRID,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"definition\":{\"type\":\"object\"},\"id\":{\"type\":\"string\"},\"count\":{\"type\":\"integer\"}}}",
        .execute = execute_preview,
    },
    {
        .id = "automation_draft",
        .name = "automation_draft",
        .family = "automation",
        .description = "Prepare an automation draft from natural language; the user must confirm it before activation.",
        .kind = CLAW_CAP_KIND_HYBRID,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"},\"description\":{\"type\":\"string\"},\"type\":{\"type\":\"string\",\"enum\":[\"reminder\",\"agent_task\",\"monitoring\",\"capability_task\"]},\"instruction\":{\"type\":\"string\"},\"schedule\":{\"type\":\"object\",\"properties\":{\"kind\":{\"type\":\"string\",\"enum\":[\"once\",\"daily\",\"weekly\",\"interval\",\"cron\"]},\"time\":{\"type\":\"string\"},\"weekdays\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},\"interval_ms\":{\"type\":\"integer\"},\"cron\":{\"type\":\"string\"},\"at_ms\":{\"type\":\"integer\"}}},\"capability\":{\"type\":\"string\"},\"input\":{\"type\":\"object\"},\"delivery\":{\"type\":\"object\",\"properties\":{\"channel\":{\"type\":\"string\",\"enum\":[\"telegram\",\"web\",\"none\"]},\"chat_id\":{\"type\":\"string\"},\"policy\":{\"type\":\"string\",\"enum\":[\"always\",\"on_change\",\"on_error\",\"never\"]}}},\"limits\":{\"type\":\"object\"}},\"required\":[\"name\",\"type\",\"schedule\"]}",
        .execute = execute_draft,
    },
    {
        .id = "automation_confirm",
        .name = "automation_confirm",
        .family = "automation",
        .description = "Activate a previously prepared automation draft after user confirmation.",
        .kind = CLAW_CAP_KIND_HYBRID,
        .cap_flags = 0,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"draft_id\":{\"type\":\"string\"}},\"required\":[\"draft_id\"]}",
        .execute = execute_confirm,
    },
    {
        .id = "automation_dispatch",
        .name = "automation_dispatch",
        .family = "automation",
        .description = "Internal: queue an execution for a fired scheduler event.",
        .kind = CLAW_CAP_KIND_HYBRID,
        .cap_flags = 0,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"automation_id\":{\"type\":\"string\"},\"event_id\":{\"type\":\"string\"}},\"required\":[\"automation_id\"]}",
        .execute = execute_dispatch,
    },
};

static const claw_cap_group_t s_automation_group = {
    .group_id = "cap_automation",
    .descriptors = s_automation_descriptors,
    .descriptor_count = sizeof(s_automation_descriptors) /
                        sizeof(s_automation_descriptors[0]),
};

esp_err_t claw_automation_register_group(void)
{
    if (claw_cap_group_exists(s_automation_group.group_id)) {
        return ESP_OK;
    }
    return claw_cap_register_group(&s_automation_group);
}
