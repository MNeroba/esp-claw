/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Automation API for the Web UI. All handlers require an authenticated
 * administrator session. Long operations (Run Now) only enqueue work and
 * return the execution id.
 */
#include "http_server_priv.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cap_scheduler.h"
#include "claw_automation.h"
#include "claw_session_mgr.h"
#include "esp_log.h"

static const char *TAG = "http_automation_api";

#define AUTOMATION_BODY_MAX (24 * 1024)

static esp_err_t automation_send_json(httpd_req_t *req, cJSON *root)
{
    return http_server_send_json_response(req, root);
}

/* Web Chat drafts are owned by the core session id. The public catalog id is
 * what the browser knows, so resolve it before listing or acting on a draft. */
static void automation_draft_owner(const char *session, char *out, size_t out_size)
{
    if (!out || out_size == 0) return;
    strlcpy(out, "web", out_size);
    if (!session || !session[0]) return;
    claw_session_info_t *info = calloc(1, sizeof(*info));
    if (info && claw_session_mgr_catalog_get(session, info) == ESP_OK &&
            info->session_id[0]) {
        strlcpy(out, info->session_id, out_size);
    } else {
        strlcpy(out, session, out_size);
    }
    free(info);
}

static esp_err_t automation_error(httpd_req_t *req, httpd_err_code_t code, const char *message)
{
    return httpd_resp_send_err(req, code, message);
}

static esp_err_t automation_read_body(httpd_req_t *req, cJSON **out)
{
    *out = NULL;
    if (req->content_len <= 0 || req->content_len > AUTOMATION_BODY_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    char *body = calloc(1, (size_t)req->content_len + 1);

    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    int received = 0;
    while (received < req->content_len) {
        int ret = httpd_req_recv(req, body + received, req->content_len - received);

        if (ret <= 0) {
            free(body);
            return ret == HTTPD_SOCK_ERR_TIMEOUT ? ESP_ERR_TIMEOUT : ESP_FAIL;
        }
        received += ret;
    }
    cJSON *root = NULL;
    /* Every automation mutation body is an object; the parser rejects a
     * non-object root before any state is touched. */
    http_server_json_body_result_t parse_result =
        http_server_json_body_parse(body, (size_t)received,
                                    HTTP_SERVER_JSON_ROOT_OBJECT, &root);

    free(body);
    if (parse_result != HTTP_SERVER_JSON_BODY_OK) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_RESPONSE;
    }
    *out = root;
    return ESP_OK;
}

static esp_err_t automation_query_u32(httpd_req_t *req, const char *key, uint32_t fallback,
                                      uint32_t *out)
{
    char value[24];

    *out = fallback;
    if (http_server_query_get(req, key, value, sizeof(value)) == ESP_OK) {
        char *end = NULL;
        unsigned long parsed = strtoul(value, &end, 10);

        if (end && *end == '\0') {
            *out = (uint32_t)parsed;
        }
    }
    return ESP_OK;
}

static int scheduler_status_number(cap_scheduler_status_t status)
{
    return (int)status;
}

/* Add next fire time, scheduler status and the compact last execution. */
static void automation_enrich_list(cJSON *array)
{
    cJSON *item = NULL;

    cJSON_ArrayForEach(item, array) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(item, "id"));

        if (!id) {
            continue;
        }
        char sched_id[CAP_SCHEDULER_ID_LEN];
        cap_scheduler_snapshot_t snapshot;

        snprintf(sched_id, sizeof(sched_id), "auto_%s", id);
        if (cap_scheduler_get_snapshot(sched_id, &snapshot) == ESP_OK) {
            cJSON_AddNumberToObject(item, "next_ms", (double)snapshot.next_fire_ms);
            cJSON_AddNumberToObject(item, "last_fire_ms", (double)snapshot.last_fire_ms);
            cJSON_AddNumberToObject(item, "run_count", snapshot.run_count);
            cJSON_AddNumberToObject(item, "missed_count", snapshot.missed_count);
            cJSON_AddNumberToObject(item, "scheduler_status",
                                    scheduler_status_number(snapshot.status));
        } else {
            cJSON_AddNumberToObject(item, "next_ms", 0);
            cJSON_AddNumberToObject(item, "scheduler_status", -1);
        }
        char *last_json = NULL;

        if (claw_automation_last_execution_json(id, &last_json) == ESP_OK && last_json) {
            cJSON *last = cJSON_Parse(last_json);

            if (cJSON_IsObject(last)) {
                cJSON_AddItemToObject(item, "last_execution", last);
            } else {
                cJSON_Delete(last);
            }
        }
        free(last_json);
    }
}

/* Attach the live worker snapshot. `running` in the summary must describe the
 * actual Agent Core execution, not the scheduler publication moment. */
static cJSON *automation_runtime_object(void)
{
    char *json = NULL;

    if (claw_automation_runtime_json(&json) != ESP_OK || !json) {
        free(json);
        return NULL;
    }
    cJSON *runtime = cJSON_Parse(json);

    free(json);
    if (!cJSON_IsObject(runtime)) {
        cJSON_Delete(runtime);
        return NULL;
    }
    return runtime;
}

static esp_err_t automation_list_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    char id[CLAW_AUTOMATION_ID_LEN];

    if (http_server_query_get(req, "id", id, sizeof(id)) == ESP_OK && id[0]) {
        char *json = NULL;
        esp_err_t err = claw_automation_get_json(id, true, &json);

        if (err != ESP_OK) {
            return automation_error(req, err == ESP_ERR_NOT_FOUND ? HTTPD_404_NOT_FOUND :
                                    HTTPD_500_INTERNAL_SERVER_ERROR,
                                    err == ESP_ERR_NOT_FOUND ? "Automation not found" :
                                    "Could not read automation");
        }
        cJSON *root = cJSON_Parse(json);

        free(json);
        return automation_send_json(req, root);
    }

    uint32_t offset = 0;
    uint32_t limit = 50;
    char query[64] = {0};

    (void)automation_query_u32(req, "offset", 0, &offset);
    (void)automation_query_u32(req, "limit", 50, &limit);
    if (limit == 0 || limit > 100) {
        limit = 100;
    }
    (void)http_server_query_get(req, "query", query, sizeof(query));

    char *json = NULL;
    esp_err_t err = claw_automation_list_json(offset, limit, query[0] ? query : NULL, &json);

    if (err != ESP_OK) {
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not list automations");
    }
    cJSON *array = cJSON_Parse(json);

    free(json);
    if (!cJSON_IsArray(array)) {
        cJSON_Delete(array);
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Invalid automation list");
    }
    automation_enrich_list(array);
    cJSON *root = cJSON_CreateObject();

    if (!root) {
        cJSON_Delete(array);
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    cJSON_AddItemToObject(root, "items", array);
    cJSON_AddNumberToObject(root, "offset", offset);
    cJSON_AddNumberToObject(root, "limit", limit);
    cJSON *runtime = automation_runtime_object();

    if (runtime) {
        cJSON_AddItemToObject(root, "runtime", runtime);
    }
    return automation_send_json(req, root);
}

static esp_err_t automation_create_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    cJSON *root = NULL;

    if (automation_read_body(req, &root) != ESP_OK) {
        return automation_error(req, HTTPD_400_BAD_REQUEST, "Invalid JSON body");
    }
    cJSON *def_json = cJSON_GetObjectItem(root, "definition");

    if (!cJSON_IsObject(def_json)) {
        def_json = root;
    }
    claw_automation_def_t *def = calloc(1, sizeof(*def));
    esp_err_t err = def ? claw_automation_def_from_json(def_json, def) : ESP_ERR_NO_MEM;
    const char *instruction = cJSON_GetStringValue(
                                  cJSON_GetObjectItem(root, "instruction"));
    char id[CLAW_AUTOMATION_ID_LEN] = {0};

    if (err == ESP_OK) {
        err = claw_automation_create(def, instruction ? instruction : "", id, sizeof(id));
    }
    free(def);
    cJSON_Delete(root);
    if (err != ESP_OK) {
        cJSON *error = cJSON_CreateObject();

        if (!error) {
            return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        }
        cJSON_AddBoolToObject(error, "ok", false);
        cJSON_AddStringToObject(error, "error", esp_err_to_name(err));
        httpd_resp_set_status(req, err == ESP_ERR_INVALID_STATE ? "409 Conflict" :
                              "400 Bad Request");
        return automation_send_json(req, error);
    }
    cJSON *response = cJSON_CreateObject();

    if (!response) {
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    cJSON_AddBoolToObject(response, "ok", true);
    cJSON_AddStringToObject(response, "id", id);
    return automation_send_json(req, response);
}

static esp_err_t automation_update_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    cJSON *root = NULL;

    if (automation_read_body(req, &root) != ESP_OK) {
        return automation_error(req, HTTPD_400_BAD_REQUEST, "Invalid JSON body");
    }
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "id"));
    cJSON *def_json = cJSON_GetObjectItem(root, "definition");

    if (!cJSON_IsObject(def_json)) {
        def_json = root;
    }
    claw_automation_def_t *def = calloc(1, sizeof(*def));
    esp_err_t err = def ? claw_automation_def_from_json(def_json, def) : ESP_ERR_NO_MEM;
    const char *instruction = cJSON_GetStringValue(
                                  cJSON_GetObjectItem(root, "instruction"));
    uint32_t revision = 0;
    cJSON *rev = cJSON_GetObjectItem(root, "revision");
    char id_copy[CLAW_AUTOMATION_ID_LEN] = {0};

    if (cJSON_IsNumber(rev)) {
        revision = (uint32_t)rev->valuedouble;
    }
    if (err == ESP_OK) {
        err = id ? claw_automation_update(id, def, instruction ? instruction : "", revision) :
              ESP_ERR_INVALID_ARG;
        if (err == ESP_OK) {
            /* id is borrowed from root; keep the successful response id alive
             * after the request document is released. */
            strlcpy(id_copy, id, sizeof(id_copy));
        }
    }
    free(def);
    cJSON_Delete(root);
    cJSON *response = cJSON_CreateObject();

    if (!response) {
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    if (err != ESP_OK) {
        cJSON_AddBoolToObject(response, "ok", false);
        cJSON_AddStringToObject(response, "error", esp_err_to_name(err));
        httpd_resp_set_status(req, err == ESP_ERR_INVALID_STATE ? "409 Conflict" :
                              err == ESP_ERR_NOT_FOUND ? "404 Not Found" :
                              "400 Bad Request");
        return automation_send_json(req, response);
    }
    cJSON_AddBoolToObject(response, "ok", true);
    cJSON_AddStringToObject(response, "id", id_copy);
    return automation_send_json(req, response);
}

static esp_err_t automation_delete_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    char id[CLAW_AUTOMATION_ID_LEN];

    if (http_server_query_get(req, "id", id, sizeof(id)) != ESP_OK || !id[0]) {
        return automation_error(req, HTTPD_400_BAD_REQUEST, "id is required");
    }
    esp_err_t err = claw_automation_remove(id);
    cJSON *response = cJSON_CreateObject();

    if (!response) {
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    cJSON_AddBoolToObject(response, "ok", err == ESP_OK);
    if (err != ESP_OK) {
        cJSON_AddStringToObject(response, "error", esp_err_to_name(err));
    }
    return automation_send_json(req, response);
}

static esp_err_t automation_action_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    cJSON *root = NULL;

    if (automation_read_body(req, &root) != ESP_OK) {
        return automation_error(req, HTTPD_400_BAD_REQUEST, "Invalid JSON body");
    }
    const char *action = cJSON_GetStringValue(cJSON_GetObjectItem(root, "action"));
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "id"));
    const char *exec_id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "execution_id"));
    esp_err_t err = ESP_ERR_INVALID_ARG;
    char new_exec[CLAW_AUTOMATION_EXEC_ID_LEN] = {0};

    if (!action) {
        cJSON_Delete(root);
        return automation_error(req, HTTPD_400_BAD_REQUEST, "action is required");
    }
    if (strcmp(action, "enable") == 0) {
        err = id ? claw_automation_set_enabled(id, true) : ESP_ERR_INVALID_ARG;
    } else if (strcmp(action, "disable") == 0) {
        err = id ? claw_automation_set_enabled(id, false) : ESP_ERR_INVALID_ARG;
    } else if (strcmp(action, "pause") == 0) {
        err = id ? claw_automation_pause(id) : ESP_ERR_INVALID_ARG;
    } else if (strcmp(action, "resume") == 0) {
        err = id ? claw_automation_resume(id) : ESP_ERR_INVALID_ARG;
    } else if (strcmp(action, "run") == 0) {
        err = id ? claw_automation_run_now(id, new_exec, sizeof(new_exec)) :
              ESP_ERR_INVALID_ARG;
    } else if (strcmp(action, "cancel") == 0) {
        err = exec_id ? claw_automation_cancel(exec_id) : ESP_ERR_INVALID_ARG;
    } else {
        cJSON_Delete(root);
        return automation_error(req, HTTPD_400_BAD_REQUEST, "Unknown action");
    }
    cJSON_Delete(root);
    cJSON *response = cJSON_CreateObject();

    if (!response) {
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    cJSON_AddBoolToObject(response, "ok", err == ESP_OK);
    if (err != ESP_OK) {
        cJSON_AddStringToObject(response, "error", esp_err_to_name(err));
        httpd_resp_set_status(req, err == ESP_ERR_NOT_FOUND ? "404 Not Found" :
                              err == ESP_ERR_INVALID_STATE ? "409 Conflict" :
                              "400 Bad Request");
    }
    if (new_exec[0]) {
        cJSON_AddStringToObject(response, "execution_id", new_exec);
    }
    return automation_send_json(req, response);
}

static esp_err_t automation_delivery_retry_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    cJSON *root = NULL;

    if (automation_read_body(req, &root) != ESP_OK) {
        return automation_error(req, HTTPD_400_BAD_REQUEST, "Invalid JSON body");
    }
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "id"));
    const char *execution_id = cJSON_GetStringValue(
                                   cJSON_GetObjectItem(root, "execution_id"));
    bool confirmed = cJSON_IsTrue(cJSON_GetObjectItem(root, "confirm"));

    if (!id || !id[0]) {
        cJSON_Delete(root);
        return automation_error(req, HTTPD_400_BAD_REQUEST, "id is required");
    }
    if (!confirmed) {
        cJSON_Delete(root);
        return automation_error(req, HTTPD_400_BAD_REQUEST, "confirm is required");
    }
    claw_automation_delivery_retry_result_t result;
    esp_err_t err = claw_automation_retry_latest_delivery(id, execution_id, true,
                                                          &result);

    cJSON_Delete(root);
    if (err != ESP_OK) {
        return automation_error(req, err == ESP_ERR_INVALID_ARG ?
                                HTTPD_400_BAD_REQUEST :
                                HTTPD_500_INTERNAL_SERVER_ERROR,
                                err == ESP_ERR_INVALID_ARG ? "Invalid automation id" :
                                "Could not retry the delivery");
    }
    cJSON *response = cJSON_CreateObject();

    if (!response) {
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    bool accepted = result.outcome == CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_ACCEPTED;

    cJSON_AddBoolToObject(response, "ok", accepted);
    cJSON_AddStringToObject(response, "outcome",
                            claw_automation_delivery_retry_outcome_name(result.outcome));
    cJSON_AddStringToObject(response, "reason",
                            claw_automation_delivery_retry_reason_name(result.reason));
    cJSON_AddStringToObject(response, "delivery",
                            claw_automation_delivery_state_name(result.delivery));
    cJSON_AddStringToObject(response, "execution_id", result.execution_id);
    cJSON_AddNumberToObject(response, "retries_used", result.retries_used);
    cJSON_AddNumberToObject(response, "retries_remaining", result.retries_remaining);
    cJSON_AddBoolToObject(response, "journal_updated", result.journal_updated);
    if (!accepted) {
        /* The structured outcome is authoritative; this text is for logs and
         * older clients that only render `error`. */
        cJSON_AddStringToObject(response, "error",
                                claw_automation_delivery_retry_reason_name(
                                    result.reason));
    }
    return automation_send_json(req, response);
}

static esp_err_t automation_history_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    char id[CLAW_AUTOMATION_ID_LEN] = {0};
    uint32_t offset = 0;
    uint32_t limit = 20;

    (void)http_server_query_get(req, "id", id, sizeof(id));
    (void)automation_query_u32(req, "offset", 0, &offset);
    (void)automation_query_u32(req, "limit", 20, &limit);
    if (limit == 0 || limit > 50) {
        limit = 50;
    }
    char *json = NULL;
    esp_err_t err = claw_automation_history_json(id[0] ? id : NULL, offset, limit, &json);

    if (err != ESP_OK) {
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                "Could not read execution history");
    }
    cJSON *array = cJSON_Parse(json);

    free(json);
    if (!cJSON_IsArray(array)) {
        cJSON_Delete(array);
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Invalid history");
    }
    cJSON *root = cJSON_CreateObject();

    if (!root) {
        cJSON_Delete(array);
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    cJSON_AddItemToObject(root, "items", array);
    cJSON_AddNumberToObject(root, "offset", offset);
    cJSON_AddNumberToObject(root, "limit", limit);
    return automation_send_json(req, root);
}

static esp_err_t automation_execution_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    char id[CLAW_AUTOMATION_EXEC_ID_LEN];

    if (http_server_query_get(req, "id", id, sizeof(id)) != ESP_OK || !id[0]) {
        return automation_error(req, HTTPD_400_BAD_REQUEST, "id is required");
    }
    char *json = NULL;
    esp_err_t err = claw_automation_execution_json(id, &json);

    if (err != ESP_OK) {
        return automation_error(req, err == ESP_ERR_NOT_FOUND ? HTTPD_404_NOT_FOUND :
                                HTTPD_500_INTERNAL_SERVER_ERROR,
                                err == ESP_ERR_NOT_FOUND ? "Execution not found" :
                                "Could not read execution");
    }
    cJSON *root = cJSON_Parse(json);

    free(json);
    return automation_send_json(req, root);
}

static esp_err_t automation_preview_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    cJSON *root = NULL;

    if (automation_read_body(req, &root) != ESP_OK) {
        return automation_error(req, HTTPD_400_BAD_REQUEST, "Invalid JSON body");
    }
    cJSON *def_json = cJSON_GetObjectItem(root, "definition");
    claw_automation_def_t *def = calloc(1, sizeof(*def));
    esp_err_t err;

    if (!def) {
        cJSON_Delete(root);
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    if (cJSON_IsObject(def_json)) {
        err = claw_automation_def_from_json(def_json, def);
    } else {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "id"));
        char *json = NULL;

        err = id ? claw_automation_get_json(id, false, &json) : ESP_ERR_INVALID_ARG;
        if (err == ESP_OK) {
            cJSON *parsed = cJSON_Parse(json);

            err = cJSON_IsObject(parsed) ? claw_automation_def_from_json(parsed, def) :
                  ESP_ERR_INVALID_ARG;
            cJSON_Delete(parsed);
        }
        free(json);
    }
    uint32_t count = 5;
    cJSON *count_json = cJSON_GetObjectItem(root, "count");

    if (cJSON_IsNumber(count_json) && count_json->valuedouble > 0) {
        count = (uint32_t)count_json->valuedouble;
    }
    cJSON_Delete(root);
    if (err != ESP_OK) {
        free(def);
        return automation_error(req, HTTPD_400_BAD_REQUEST, "Invalid definition");
    }
    char *json = NULL;

    err = claw_automation_preview_json(def, count, &json);
    free(def);
    if (err != ESP_OK) {
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                "Could not compute the schedule preview");
    }
    cJSON *response = cJSON_Parse(json);

    free(json);
    return automation_send_json(req, response);
}

static esp_err_t automation_drafts_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    char *json = NULL;
    char session[80] = {0};
    char owner[160];

    (void)http_server_query_get(req, "session", session, sizeof(session));
    automation_draft_owner(session, owner, sizeof(owner));
    esp_err_t err = claw_automation_list_drafts_json(owner, &json);

    if (err != ESP_OK) {
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                "Could not list drafts");
    }
    cJSON *array = cJSON_Parse(json);

    free(json);
    if (!cJSON_IsArray(array)) {
        cJSON_Delete(array);
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Invalid drafts");
    }
    cJSON *root = cJSON_CreateObject();

    if (!root) {
        cJSON_Delete(array);
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    cJSON_AddItemToObject(root, "items", array);
    return automation_send_json(req, root);
}

static esp_err_t automation_draft_create_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    cJSON *root = NULL;

    if (automation_read_body(req, &root) != ESP_OK) {
        return automation_error(req, HTTPD_400_BAD_REQUEST, "Invalid JSON body");
    }
    cJSON *def_json = cJSON_GetObjectItem(root, "definition");

    if (!cJSON_IsObject(def_json)) {
        def_json = root;
    }
    char *def_text = cJSON_PrintUnformatted(def_json);
    const char *instruction = cJSON_GetStringValue(
                                  cJSON_GetObjectItem(root, "instruction"));
    char draft_id[32] = {0};
    char *summary = calloc(1, CLAW_AUTOMATION_DRAFT_PREVIEW_MAX);
    esp_err_t err = def_text && summary ?
                    claw_automation_create_draft(def_text,
                                                 instruction ? instruction : "",
                                                 "web", draft_id,
                                                 sizeof(draft_id),
                                                 summary,
                                                 CLAW_AUTOMATION_DRAFT_PREVIEW_MAX) :
                    ESP_ERR_NO_MEM;

    free(def_text);
    cJSON_Delete(root);
    cJSON *response = cJSON_CreateObject();

    if (!response) {
        free(summary);
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    cJSON_AddBoolToObject(response, "ok", err == ESP_OK);
    if (err == ESP_OK) {
        cJSON_AddStringToObject(response, "draft_id", draft_id);
        cJSON_AddStringToObject(response, "summary", summary);
    } else {
        cJSON_AddStringToObject(response, "error", esp_err_to_name(err));
        httpd_resp_set_status(req, "400 Bad Request");
    }
    free(summary);
    return automation_send_json(req, response);
}

static esp_err_t automation_draft_action_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    cJSON *root = NULL;

    if (automation_read_body(req, &root) != ESP_OK) {
        return automation_error(req, HTTPD_400_BAD_REQUEST, "Invalid JSON body");
    }
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "id"));
    const char *action = cJSON_GetStringValue(cJSON_GetObjectItem(root, "action"));
    esp_err_t err = ESP_ERR_INVALID_ARG;
    char created[CLAW_AUTOMATION_ID_LEN] = {0};

    const char *session = cJSON_GetStringValue(cJSON_GetObjectItem(root, "session"));
    char owner[160];

    automation_draft_owner(session, owner, sizeof(owner));
    if (id && action && strcmp(action, "confirm") == 0) {
        err = claw_automation_confirm_draft(id, owner, created, sizeof(created));
    } else if (id && action && strcmp(action, "cancel") == 0) {
        err = claw_automation_discard_draft(id, owner);
    }
    cJSON_Delete(root);
    cJSON *response = cJSON_CreateObject();

    if (!response) {
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    cJSON_AddBoolToObject(response, "ok", err == ESP_OK);
    if (err != ESP_OK) {
        cJSON_AddStringToObject(response, "error", esp_err_to_name(err));
        httpd_resp_set_status(req, err == ESP_ERR_NOT_FOUND ? "404 Not Found" :
                              err == ESP_ERR_INVALID_STATE ? "409 Conflict" :
                              "400 Bad Request");
    }
    if (created[0]) {
        cJSON_AddStringToObject(response, "id", created);
    }
    return automation_send_json(req, response);
}

static esp_err_t automation_summary_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    char *json = NULL;
    esp_err_t err = claw_automation_summary_json(&json);

    if (err != ESP_OK) {
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not build summary");
    }
    cJSON *root = cJSON_Parse(json);

    free(json);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Invalid summary");
    }
    cJSON_AddNumberToObject(root, "queue_depth", (double)claw_automation_queue_depth());
    cJSON_AddNumberToObject(root, "now_ms", (double)((int64_t)time(NULL) * 1000LL));
    cJSON *runtime = automation_runtime_object();

    if (runtime) {
        cJSON *active = cJSON_GetObjectItem(runtime, "active");
        cJSON *depth = cJSON_GetObjectItem(runtime, "queue_depth");
        int active_count = cJSON_IsObject(active) ? 1 : 0;
        int queued = cJSON_IsNumber(depth) ? depth->valueint : 0;

        cJSON_ReplaceItemInObjectCaseSensitive(root, "running",
                                               cJSON_CreateNumber(active_count));
        cJSON_ReplaceItemInObjectCaseSensitive(root, "queue_depth",
                                               cJSON_CreateNumber(queued));
        cJSON_ReplaceItemInObjectCaseSensitive(root, "queued",
                                               cJSON_CreateNumber(queued));
        cJSON_AddItemToObject(root, "runtime", runtime);
    }
    return automation_send_json(req, root);
}

static esp_err_t automation_settings_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    cJSON *root = cJSON_CreateObject();

    if (!root) {
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    time_t now = time(NULL);
    const char *tz = getenv("TZ");
    uint32_t total = 0;
    uint32_t enabled = 0;
    uint32_t used = 0;
    uint32_t max_items = 0;
    uint32_t managed = 0;
    char *summary = NULL;

    (void)cap_scheduler_get_counts(&total, &enabled);
    (void)cap_scheduler_get_capacity(&used, &max_items, &managed);
    if (claw_automation_summary_json(&summary) == ESP_OK) {
        cJSON *parsed = cJSON_Parse(summary);

        if (cJSON_IsObject(parsed)) {
            cJSON *next = cJSON_GetObjectItem(parsed, "next_ms");

            cJSON_AddNumberToObject(root, "next_ms",
                                    cJSON_IsNumber(next) ? next->valuedouble : 0);
            cJSON_AddNumberToObject(root, "history_bytes",
                                    cJSON_GetNumberValue(cJSON_GetObjectItem(parsed,
                                                        "history_bytes")));
            cJSON_AddNumberToObject(root, "defs_bytes",
                                    cJSON_GetNumberValue(cJSON_GetObjectItem(parsed,
                                                        "defs_bytes")));
        }
        cJSON_Delete(parsed);
        free(summary);
    }
    cJSON_AddBoolToObject(root, "time_valid", now > 1735689600);
    cJSON_AddNumberToObject(root, "now_ms", (double)((int64_t)now * 1000LL));
    cJSON_AddStringToObject(root, "timezone", tz ? tz : "UTC");
    cJSON_AddNumberToObject(root, "scheduler_total", total);
    cJSON_AddNumberToObject(root, "scheduler_enabled", enabled);
    cJSON_AddNumberToObject(root, "scheduler_used", used);
    cJSON_AddNumberToObject(root, "scheduler_max", max_items);
    cJSON_AddNumberToObject(root, "scheduler_managed", managed);
    cJSON_AddNumberToObject(root, "scheduler_legacy", used > managed ? used - managed : 0);
    cJSON_AddNumberToObject(root, "scheduler_free", used < max_items ? max_items - used : 0);
    cJSON_AddNumberToObject(root, "queue_depth", (double)claw_automation_queue_depth());
    cJSON_AddNumberToObject(root, "max_items", max_items);
    cJSON_AddNumberToObject(root, "history_per_task", CLAW_AUTOMATION_HISTORY_PER_TASK);
    cJSON_AddNumberToObject(root, "history_limit_bytes", CLAW_AUTOMATION_HISTORY_TOTAL_BYTES);
    return automation_send_json(req, root);
}

static esp_err_t automation_legacy_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    char buffer[8192];
    esp_err_t err = cap_scheduler_list_json(buffer, sizeof(buffer));

    if (err != ESP_OK) {
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                "Scheduler is unavailable");
    }
    cJSON *array = cJSON_Parse(buffer);

    if (!cJSON_IsArray(array)) {
        cJSON_Delete(array);
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Invalid scheduler list");
    }
    cJSON *legacy = cJSON_CreateArray();
    cJSON *item = NULL;

    if (!legacy) {
        cJSON_Delete(array);
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    cJSON_ArrayForEach(item, array) {
        const char *event_type = cJSON_GetStringValue(
                                     cJSON_GetObjectItem(item, "event_type"));

        if (event_type && strcmp(event_type, "automation_run") == 0) {
            continue;
        }
        cJSON *copy = cJSON_Duplicate(item, true);

        if (copy) {
            cJSON_AddBoolToObject(copy, "legacy", true);
            cJSON_AddItemToArray(legacy, copy);
        }
    }
    cJSON_Delete(array);
    cJSON *root = cJSON_CreateObject();

    if (!root) {
        cJSON_Delete(legacy);
        return automation_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    cJSON_AddItemToObject(root, "items", legacy);
    return automation_send_json(req, root);
}

esp_err_t http_server_register_automation_routes(httpd_handle_t server)
{
    static const httpd_uri_t routes[] = {
        { .uri = "/api/automations", .method = HTTP_GET,
          .handler = automation_list_handler },
        { .uri = "/api/automations", .method = HTTP_POST,
          .handler = automation_create_handler },
        { .uri = "/api/automations", .method = HTTP_PUT,
          .handler = automation_update_handler },
        { .uri = "/api/automations", .method = HTTP_DELETE,
          .handler = automation_delete_handler },
        { .uri = "/api/automations/action", .method = HTTP_POST,
          .handler = automation_action_handler },
        { .uri = "/api/automations/history", .method = HTTP_GET,
          .handler = automation_history_handler },
        { .uri = "/api/automations/execution", .method = HTTP_GET,
          .handler = automation_execution_handler },
        { .uri = "/api/automations/delivery-retry", .method = HTTP_POST,
          .handler = automation_delivery_retry_handler },
        { .uri = "/api/automations/preview", .method = HTTP_POST,
          .handler = automation_preview_handler },
        { .uri = "/api/automations/drafts", .method = HTTP_GET,
          .handler = automation_drafts_handler },
        { .uri = "/api/automations/drafts", .method = HTTP_POST,
          .handler = automation_draft_create_handler },
        { .uri = "/api/automations/drafts/action", .method = HTTP_POST,
          .handler = automation_draft_action_handler },
        { .uri = "/api/automations/summary", .method = HTTP_GET,
          .handler = automation_summary_handler },
        { .uri = "/api/automations/settings", .method = HTTP_GET,
          .handler = automation_settings_handler },
        { .uri = "/api/automations/legacy", .method = HTTP_GET,
          .handler = automation_legacy_handler },
    };

    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        esp_err_t err = httpd_register_uri_handler(server, &routes[i]);

        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to register %s: %s", routes[i].uri, esp_err_to_name(err));
            return err;
        }
    }
    return ESP_OK;
}
