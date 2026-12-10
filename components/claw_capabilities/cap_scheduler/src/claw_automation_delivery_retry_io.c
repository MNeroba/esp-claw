/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Production adapter for the explicit AUTO-05 delivery retry.
 *
 * It never touches the Agent Core or the execution lifecycle: it loads one
 * terminal execution journal, lets the pure policy decide, persists a new
 * pre-send `sending` provenance marker, reuses the stored notification text
 * and destination, and persists the transport outcome.
 */
#include "claw_automation_internal.h"

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

static const char *TAG = "claw_automation_retry";

typedef struct {
    const char *automation_id;
} delivery_retry_ctx_t;

static void copy_json_string(cJSON *root, const char *key, char *dst, size_t size)
{
    const char *value = cJSON_GetStringValue(
                            cJSON_GetObjectItemCaseSensitive(root, key));

    dst[0] = '\0';
    if (value && value[0]) {
        strlcpy(dst, value, size);
    }
}

static void set_json_string(cJSON *root, const char *key, const char *value)
{
    cJSON_DeleteItemFromObjectCaseSensitive(root, key);
    cJSON_AddStringToObject(root, key, value);
}

static void set_json_bool(cJSON *root, const char *key, bool value)
{
    cJSON_DeleteItemFromObjectCaseSensitive(root, key);
    cJSON_AddBoolToObject(root, key, value);
}

static void set_json_number(cJSON *root, const char *key, double value)
{
    cJSON_DeleteItemFromObjectCaseSensitive(root, key);
    cJSON_AddNumberToObject(root, key, value);
}

static bool retry_transport_available(void)
{
    return s_automation.delivery_ex_fn || s_automation.delivery_fn;
}

static void record_from_json(cJSON *root,
                             claw_automation_delivery_retry_record_t *out)
{
    cJSON *attempted = cJSON_GetObjectItemCaseSensitive(root, "delivery_attempted");
    cJSON *retries = cJSON_GetObjectItemCaseSensitive(root, "delivery_retries");

    memset(out, 0, sizeof(*out));
    copy_json_string(root, "id", out->execution_id, sizeof(out->execution_id));
    copy_json_string(root, "automation_id", out->automation_id,
                     sizeof(out->automation_id));
    copy_json_string(root, "state", out->state, sizeof(out->state));
    out->terminal = claw_automation_delivery_retry_execution_terminal(out->state);
    copy_json_string(root, "delivery", out->delivery, sizeof(out->delivery));
    copy_json_string(root, "delivery_text", out->text, sizeof(out->text));
    copy_json_string(root, "delivery_channel", out->channel, sizeof(out->channel));
    copy_json_string(root, "delivery_chat_id", out->chat_id, sizeof(out->chat_id));
    out->provenance_present = cJSON_IsBool(attempted);
    out->delivery_attempted = cJSON_IsTrue(attempted);
    out->retries_done = cJSON_IsNumber(retries) && retries->valuedouble >= 0 ?
                        (retries->valuedouble > UINT8_MAX ?
                         UINT8_MAX : (uint8_t)retries->valuedouble) : 0;
    out->notified = cJSON_IsTrue(
                        cJSON_GetObjectItemCaseSensitive(root, "notified"));
    out->transport_available = retry_transport_available();
}

static bool retry_load_latest(void *ctx,
                              claw_automation_delivery_retry_record_t *out)
{
    delivery_retry_ctx_t *retry_ctx = ctx;
    char *json = NULL;
    cJSON *root;

    if (!retry_ctx || !retry_ctx->automation_id ||
            claw_automation_store_latest_terminal_execution_json(
                retry_ctx->automation_id, &json) != ESP_OK || !json) {
        free(json);
        return false;
    }
    root = cJSON_Parse(json);
    free(json);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }
    record_from_json(root, out);
    cJSON_Delete(root);
    if (strcmp(out->automation_id, retry_ctx->automation_id) != 0) {
        ESP_LOGW(TAG, "execution %s is filed under a different automation",
                 out->execution_id);
        return false;
    }
    return out->execution_id[0] != '\0';
}

static claw_automation_delivery_retry_persist_t retry_begin_attempt(
    void *ctx,
    const claw_automation_delivery_retry_record_t *record)
{
    delivery_retry_ctx_t *retry_ctx = ctx;
    claw_automation_delivery_retry_persist_t result =
        CLAW_AUTOMATION_DELIVERY_RETRY_PERSIST_FAILED;
    char *json = NULL;
    cJSON *root = NULL;

    if (!retry_ctx || !retry_ctx->automation_id || !record) {
        return result;
    }
    claw_automation_manager_lock();
    if (claw_automation_store_latest_terminal_execution_json(
            retry_ctx->automation_id, &json) != ESP_OK || !json) {
        goto done;
    }
    root = cJSON_Parse(json);
    if (!cJSON_IsObject(root)) {
        goto done;
    }
    claw_automation_delivery_retry_record_t current = {0};

    record_from_json(root, &current);
    if (strcmp(current.automation_id, retry_ctx->automation_id) != 0 ||
            strcmp(current.execution_id, record->execution_id) != 0) {
        result = CLAW_AUTOMATION_DELIVERY_RETRY_PERSIST_SUPERSEDED;
        goto done;
    }
    if (current.retries_done >= CLAW_AUTOMATION_DELIVERY_RETRY_MAX_ATTEMPTS) {
        result = CLAW_AUTOMATION_DELIVERY_RETRY_PERSIST_EXHAUSTED;
        goto done;
    }
    /* Re-evaluate the exact persisted record under the manager lock: the
     * delivery state or retry budget may have changed since the read. */
    claw_automation_delivery_retry_decision_t decision =
        claw_automation_delivery_retry_decide(
            CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, &current,
            record->execution_id);

    if (decision == CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_DENIED_ATTEMPTS) {
        result = CLAW_AUTOMATION_DELIVERY_RETRY_PERSIST_EXHAUSTED;
        goto done;
    }
    if (decision != CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_ALLOWED) {
        goto done;
    }
    uint32_t next = (uint32_t)current.retries_done + 1u;

    set_json_string(root, "delivery",
                    claw_automation_delivery_state_name(
                        CLAW_AUTOMATION_DELIVERY_STATE_SENDING));
    set_json_bool(root, "delivery_attempted", true);
    set_json_number(root, "delivery_retries", (double)next);
    set_json_bool(root, "delivery_retry_safe", false);
    set_json_bool(root, "delivery_retryable", false);
    set_json_bool(root, "notified", false);
    set_json_bool(root, "delivery_missed", false);
    if (claw_automation_store_update_execution_json(retry_ctx->automation_id,
                                                    record->execution_id,
                                                    root) == ESP_OK) {
        result = CLAW_AUTOMATION_DELIVERY_RETRY_PERSIST_OK;
    }

done:
    cJSON_Delete(root);
    free(json);
    claw_automation_manager_unlock();
    if (result != CLAW_AUTOMATION_DELIVERY_RETRY_PERSIST_OK) {
        ESP_LOGW(TAG, "retry %s was not started (%d)", record->execution_id,
                 (int)result);
    }
    return result;
}

static claw_automation_delivery_transport_t retry_send(
    void *ctx,
    const claw_automation_delivery_retry_record_t *record)
{
    (void)ctx;
    if (!record) {
        return CLAW_AUTOMATION_DELIVERY_TRANSPORT_UNATTEMPTED;
    }
    if (s_automation.delivery_ex_fn) {
        return s_automation.delivery_ex_fn(record->channel, record->chat_id,
                                           record->text,
                                           s_automation.delivery_user_ctx);
    }
    if (!s_automation.delivery_fn) {
        return CLAW_AUTOMATION_DELIVERY_TRANSPORT_UNATTEMPTED;
    }
    /* The legacy callback cannot prove a pre-send rejection, so a non-OK
     * result is treated as ambiguous and stored as `unknown`. */
    esp_err_t err = s_automation.delivery_fn(record->channel, record->chat_id,
                                             record->text,
                                             s_automation.delivery_user_ctx);

    return err == ESP_OK ? CLAW_AUTOMATION_DELIVERY_TRANSPORT_ACCEPTED :
           CLAW_AUTOMATION_DELIVERY_TRANSPORT_AMBIGUOUS;
}

static bool retry_settle(void *ctx,
                         const claw_automation_delivery_retry_record_t *record,
                         claw_automation_delivery_state_t state)
{
    (void)ctx;
    if (!record) {
        return false;
    }
    claw_automation_manager_lock();
    esp_err_t err = claw_automation_store_settle_delivery_retry(
        record->automation_id, record->execution_id, state, true,
        (uint32_t)record->retries_done + 1u);

    claw_automation_manager_unlock();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "retry outcome for %s was not persisted: %s",
                 record->execution_id, esp_err_to_name(err));
    }
    return err == ESP_OK;
}

esp_err_t claw_automation_retry_latest_delivery(
    const char *automation_id,
    const char *expected_exec_id,
    bool confirmed,
    claw_automation_delivery_retry_result_t *out_result)
{
    if (!out_result) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_result, 0, sizeof(*out_result));
    out_result->outcome = CLAW_AUTOMATION_DELIVERY_RETRY_OUTCOME_REFUSED;
    out_result->reason = CLAW_AUTOMATION_DELIVERY_RETRY_REASON_INVALID_REQUEST;
    out_result->delivery = CLAW_AUTOMATION_DELIVERY_STATE_NONE;
    out_result->retries_remaining = CLAW_AUTOMATION_DELIVERY_RETRY_MAX_ATTEMPTS;
    if (!automation_id || !automation_id[0] ||
            strnlen(automation_id, CLAW_AUTOMATION_ID_LEN) >= CLAW_AUTOMATION_ID_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    delivery_retry_ctx_t ctx = { .automation_id = automation_id };
    const claw_automation_delivery_retry_ops_t ops = {
        .load_latest = retry_load_latest,
        .begin_attempt = retry_begin_attempt,
        .send = retry_send,
        .settle = retry_settle,
    };

    *out_result = claw_automation_delivery_retry_execute(
        CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, confirmed, automation_id,
        expected_exec_id, &ops, &ctx);
    return ESP_OK;
}
