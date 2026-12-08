/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Automation Manager runtime: bounded queue, one worker, execution lifecycle,
 * notification policies and draft confirmation.
 */
#include "claw_automation_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "claw_agent_mgr.h"
#include "claw_cap.h"
#include "claw_core.h"
#include "claw_event_router.h"
#include "claw_paths.h"
#include "claw_session_mgr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

static const char *TAG = "claw_automation";

/* Autonomous runs may only use read-only capabilities by default. Side-effect
 * tools stay unavailable until a per-automation permission model exists. */
static bool automation_cap_authorizer(const char *group_id,
                                      const claw_cap_descriptor_t *descriptor,
                                      const claw_cap_call_context_t *ctx,
                                      void *user_ctx)
{
    (void)group_id;
    (void)user_ctx;

    if (!ctx || !ctx->channel || strcmp(ctx->channel, "automation") != 0) {
        return true;
    }
    if (!descriptor || !descriptor->id) {
        return false;
    }
    static const char *const allowed[] = {
        "web_search",
        "memory_list",
        "get_system_info",
        "time_now",
        "inspect_image",
    };

    for (size_t i = 0; i < sizeof(allowed) / sizeof(allowed[0]); i++) {
        if (strcmp(descriptor->id, allowed[i]) == 0) {
            return true;
        }
    }
    ESP_LOGW(TAG, "capability '%s' denied for an autonomous run", descriptor->id);
    return false;
}

#define AUTOMATION_TASK_NAME        "automation"
#define AUTOMATION_QUEUE_WAIT_MS    100
#define AUTOMATION_INTERACTIVE_WAIT_MS 30000
#define AUTOMATION_RESULT_BUF       4096

typedef struct {
    char automation_id[CLAW_AUTOMATION_ID_LEN];
    char exec_id[CLAW_AUTOMATION_EXEC_ID_LEN];
    char event_id[64];
    int64_t scheduled_ms;
    uint8_t attempt;
    bool manual;
} automation_queue_item_t;

static struct {
    bool initialized;
    bool started;
    SemaphoreHandle_t lock;
    SemaphoreHandle_t wake;
    TaskHandle_t task;
    automation_queue_item_t queue[CLAW_AUTOMATION_QUEUE_LEN];
    size_t head;
    size_t count;
    char active_exec_id[CLAW_AUTOMATION_EXEC_ID_LEN];
    char active_automation_id[CLAW_AUTOMATION_ID_LEN];
    uint32_t active_request_id;
    volatile bool cancel_requested;
    uint32_t next_exec_seq;
} s_run;

static void automation_lock(void)
{
    if (s_run.lock) {
        xSemaphoreTakeRecursive(s_run.lock, portMAX_DELAY);
    }
}

static void automation_unlock(void)
{
    if (s_run.lock) {
        xSemaphoreGiveRecursive(s_run.lock);
    }
}

static int64_t automation_now_ms(void)
{
    time_t now = time(NULL);

    return now > 1735689600 ? (int64_t)now * 1000LL :
           (int64_t)(esp_timer_get_time() / 1000LL);
}

static void make_exec_id(char *out, size_t size)
{
    uint32_t seq;

    automation_lock();
    seq = s_run.next_exec_seq++ % 1000U;
    automation_unlock();
    snprintf(out, size, "exe_%013" PRId64 "_%03" PRIu32, automation_now_ms(), seq);
}

static void make_automation_id(char *out, size_t size)
{
    uint32_t seq;

    automation_lock();
    seq = s_run.next_exec_seq++ % 1000U;
    automation_unlock();
    snprintf(out, size, "at_%013" PRId64 "_%03" PRIu32, automation_now_ms(), seq);
}

static bool queue_push(const automation_queue_item_t *item)
{
    bool ok = false;

    automation_lock();
    if (s_run.count < CLAW_AUTOMATION_QUEUE_LEN) {
        size_t tail = (s_run.head + s_run.count) % CLAW_AUTOMATION_QUEUE_LEN;

        s_run.queue[tail] = *item;
        s_run.count++;
        ok = true;
    }
    automation_unlock();
    if (ok && s_run.wake) {
        xSemaphoreGive(s_run.wake);
    }
    return ok;
}

static bool queue_pop(automation_queue_item_t *out)
{
    bool ok = false;

    automation_lock();
    if (s_run.count > 0) {
        *out = s_run.queue[s_run.head];
        s_run.head = (s_run.head + 1) % CLAW_AUTOMATION_QUEUE_LEN;
        s_run.count--;
        ok = true;
    }
    automation_unlock();
    return ok;
}

static bool queue_remove(const char *exec_id)
{
    bool removed = false;
    size_t kept = 0;

    automation_lock();
    for (size_t i = 0; i < s_run.count; i++) {
        size_t index = (s_run.head + i) % CLAW_AUTOMATION_QUEUE_LEN;

        if (strcmp(s_run.queue[index].exec_id, exec_id) == 0) {
            removed = true;
            continue;
        }
        if (kept != i) {
            size_t target = (s_run.head + kept) % CLAW_AUTOMATION_QUEUE_LEN;

            s_run.queue[target] = s_run.queue[index];
        }
        kept++;
    }
    s_run.count = kept;
    automation_unlock();
    return removed;
}

/* ---------------------------------------------------------------------- */
/* Execution helpers                                                      */
/* ---------------------------------------------------------------------- */

static void build_sha_prefix(const char *text, char *out, size_t size)
{
    uint32_t hash = 2166136261u;

    for (const unsigned char *p = (const unsigned char *)(text ? text : ""); *p; p++) {
        hash ^= *p;
        hash *= 16777619u;
    }
    snprintf(out, size, "%08" PRIx32, hash);
}

static cJSON *extract_structured_result(const char *text)
{
    if (!text) {
        return NULL;
    }
    const char *start = strchr(text, '{');
    const char *end = strrchr(text, '}');

    if (!start || !end || end <= start) {
        return NULL;
    }
    char *slice = calloc(1, (size_t)(end - start) + 1);

    if (!slice) {
        return NULL;
    }
    memcpy(slice, start, (size_t)(end - start) + 1);
    cJSON *root = cJSON_Parse(slice);

    free(slice);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

static bool json_path_number(cJSON *root, const char *path, double *out)
{
    cJSON *node = root;

    if (!root || !path || !out) {
        return false;
    }
    char buffer[128];

    strlcpy(buffer, path, sizeof(buffer));
    char *save = NULL;

    for (char *part = strtok_r(buffer, ".", &save); part;
            part = strtok_r(NULL, ".", &save)) {
        if (cJSON_IsObject(node)) {
            node = cJSON_GetObjectItem(node, part);
        } else if (cJSON_IsArray(node)) {
            char *endptr = NULL;
            long index = strtol(part, &endptr, 10);

            if (!endptr || *endptr || index < 0) {
                return false;
            }
            node = cJSON_GetArrayItem(node, (int)index);
        } else {
            return false;
        }
        if (!node) {
            return false;
        }
    }
    if (!cJSON_IsNumber(node)) {
        return false;
    }
    *out = node->valuedouble;
    return true;
}

static bool compare_threshold(const claw_automation_def_t *def, cJSON *result, bool *out_changed)
{
    double value = 0;

    *out_changed = true;
    if (!def->compare_op[0]) {
        return false;
    }
    if (!json_path_number(result, def->compare_path[0] ? def->compare_path : "value", &value)) {
        return false;
    }
    if (strcmp(def->compare_op, "gt") == 0) {
        *out_changed = value > def->compare_threshold;
    } else if (strcmp(def->compare_op, "lt") == 0) {
        *out_changed = value < def->compare_threshold;
    } else if (strcmp(def->compare_op, "ge") == 0) {
        *out_changed = value >= def->compare_threshold;
    } else if (strcmp(def->compare_op, "le") == 0) {
        *out_changed = value <= def->compare_threshold;
    } else if (strcmp(def->compare_op, "eq") == 0) {
        *out_changed = value == def->compare_threshold;
    } else if (strcmp(def->compare_op, "ne") == 0) {
        *out_changed = value != def->compare_threshold;
    }
    return true;
}

static bool policy_allows_delivery(const claw_automation_def_t *def,
                                   bool changed,
                                   bool failed,
                                   bool dedup_duplicate)
{
    switch (def->policy) {
    case CLAW_AUTOMATION_POLICY_NEVER:
        return false;
    case CLAW_AUTOMATION_POLICY_ON_ERROR:
        return failed;
    case CLAW_AUTOMATION_POLICY_ON_CHANGE:
        return changed && !dedup_duplicate;
    case CLAW_AUTOMATION_POLICY_ALWAYS:
    default:
        return true;
    }
}

static esp_err_t deliver_result(const claw_automation_def_t *def,
                                const char *text,
                                char *delivery_state,
                                size_t delivery_state_size)
{
    if (def->channel == CLAW_AUTOMATION_DELIVERY_NONE) {
        strlcpy(delivery_state, "skipped", delivery_state_size);
        return ESP_OK;
    }
    if (def->channel == CLAW_AUTOMATION_DELIVERY_WEB) {
        strlcpy(delivery_state, "stored", delivery_state_size);
        return ESP_OK;
    }
    if (!s_automation.delivery_fn) {
        strlcpy(delivery_state, "unavailable", delivery_state_size);
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t err = s_automation.delivery_fn("telegram", def->chat_id, text,
                                             s_automation.delivery_user_ctx);

    strlcpy(delivery_state, err == ESP_OK ? "delivered" : "failed", delivery_state_size);
    return err;
}

static void update_baseline(const claw_automation_def_t *def,
                            const claw_automation_execution_t *exec,
                            const char *result)
{
    cJSON *state = cJSON_CreateObject();

    if (!state) {
        return;
    }
    cJSON_AddStringToObject(state, "hash", exec->hash);
    cJSON_AddStringToObject(state, "summary", exec->summary);
    cJSON_AddBoolToObject(state, "changed", exec->changed);
    cJSON_AddNumberToObject(state, "last_run_ms", (double)exec->finished_ms);
    cJSON_AddStringToObject(state, "last_execution_id", exec->id);
    if (result) {
        char truncated[CLAW_AUTOMATION_RESULT_MAX + 1];

        strlcpy(truncated, result, sizeof(truncated));
        cJSON_AddStringToObject(state, "last_result", truncated);
    }
    cJSON *structured = extract_structured_result(result);

    if (structured) {
        cJSON *dedup = cJSON_GetObjectItem(structured, "deduplication_key");

        if (cJSON_IsString(dedup)) {
            cJSON_AddStringToObject(state, "dedup_key", dedup->valuestring);
        }
        cJSON *data = cJSON_GetObjectItem(structured, "data");

        if (data) {
            cJSON_AddItemToObject(state, "data", cJSON_Duplicate(data, true));
        }
        cJSON_Delete(structured);
    }
    (void)claw_automation_store_save_state(def->id, state);
    cJSON_Delete(state);
}

static void load_baseline(const char *id, cJSON **out_state)
{
    *out_state = NULL;
    if (claw_automation_store_load_state(id, out_state) != ESP_OK) {
        *out_state = NULL;
    }
}

/* ---------------------------------------------------------------------- */
/* Wait for interactive work to drain                                     */
/* ---------------------------------------------------------------------- */

static void wait_for_interactive(void)
{
    claw_core_handle_t core = claw_agent_mgr_get_root_core();
    int64_t deadline = automation_now_ms() + AUTOMATION_INTERACTIVE_WAIT_MS;

    while (core && automation_now_ms() < deadline) {
        claw_core_diagnostics_t diag = {0};

        if (claw_core_get_diagnostics(core, &diag) == ESP_OK &&
                diag.active_sessions == 0 && diag.queue_depth == 0) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
}

/* ---------------------------------------------------------------------- */
/* Execution                                                              */
/* ---------------------------------------------------------------------- */

static void run_reminder(const claw_automation_def_t *def,
                         const char *instruction,
                         claw_automation_execution_t *exec,
                         char **out_result)
{
    (void)def;
    *out_result = strdup(instruction && instruction[0] ? instruction : def->name);
    exec->state = (*out_result && (*out_result)[0]) ? CLAW_AUTOMATION_STATE_SUCCESS :
                  CLAW_AUTOMATION_STATE_FAILED;
    if (exec->state == CLAW_AUTOMATION_STATE_FAILED) {
        strlcpy(exec->error, "empty reminder text", sizeof(exec->error));
    }
}

static void run_capability(const claw_automation_def_t *def,
                           claw_automation_execution_t *exec,
                           char **out_result)
{
    char *output = calloc(1, AUTOMATION_RESULT_BUF);
    claw_cap_call_context_t ctx = {
        .caller = CLAW_CAP_CALLER_SYSTEM,
        .channel = "automation",
        .chat_id = def->id,
        .source_cap = "automation",
    };

    if (!output) {
        exec->state = CLAW_AUTOMATION_STATE_FAILED;
        strlcpy(exec->error, "no memory", sizeof(exec->error));
        return;
    }
    esp_err_t err = claw_cap_call(def->capability,
                                  def->cap_input[0] ? def->cap_input : "{}",
                                  &ctx, output, AUTOMATION_RESULT_BUF);
    if (err != ESP_OK) {
        exec->state = CLAW_AUTOMATION_STATE_FAILED;
        snprintf(exec->error, sizeof(exec->error), "%s: %s",
                 esp_err_to_name(err), output);
        free(output);
        return;
    }
    exec->state = CLAW_AUTOMATION_STATE_SUCCESS;
    *out_result = output;
}

static void run_agent(const claw_automation_def_t *def,
                      const char *instruction,
                      claw_automation_execution_t *exec,
                      char **out_result)
{
    char session_id[CLAW_SESSION_MGR_ID_SIZE];

    snprintf(session_id, sizeof(session_id), "auto_%s", def->id);
    claw_agent_mgr_root_input_t input = {0};
    claw_core_message_receipt_t receipt = {0};

    input.session_id = session_id;
    input.user_text = instruction;
    input.source_cap = "automation";
    input.event_type = "automation_run";
    input.source_channel = "automation";
    input.source_chat_id = def->id;
    input.target_channel = "automation";
    input.target_chat_id = def->id;
    input.token_budget = def->token_budget;

    esp_err_t err = claw_agent_mgr_post_root_message(&input, 5000, &receipt);

    if (err != ESP_OK) {
        exec->state = CLAW_AUTOMATION_STATE_FAILED;
        snprintf(exec->error, sizeof(exec->error), "submit: %s", esp_err_to_name(err));
        return;
    }
    if (receipt.disposition != CLAW_CORE_MESSAGE_QUEUED_NEW_RUN) {
        exec->state = CLAW_AUTOMATION_STATE_SKIPPED;
        strlcpy(exec->error, "automation session is busy", sizeof(exec->error));
        return;
    }
    exec->request_id = receipt.run_id;
    automation_lock();
    s_run.active_request_id = receipt.run_id;
    s_run.cancel_requested = false;
    automation_unlock();

    claw_core_response_t response = {0};
    uint32_t timeout_ms = def->timeout_ms ? def->timeout_ms :
                          CLAW_AUTOMATION_DEFAULT_TIMEOUT_MS;

    err = claw_agent_mgr_receive_root_for(receipt.run_id, &response, timeout_ms);
    if (err == ESP_ERR_TIMEOUT) {
        (void)claw_agent_mgr_cancel_root_request(receipt.run_id);
        claw_core_response_t drained = {0};

        (void)claw_agent_mgr_receive_root_for(receipt.run_id, &drained, 2000);
        free(drained.text);
        free(drained.error_message);
        free(drained.target_channel);
        free(drained.target_chat_id);
        exec->state = CLAW_AUTOMATION_STATE_TIMEOUT;
        strlcpy(exec->error, "execution timeout", sizeof(exec->error));
        goto done;
    }
    if (err != ESP_OK) {
        exec->state = CLAW_AUTOMATION_STATE_FAILED;
        snprintf(exec->error, sizeof(exec->error), "receive: %s", esp_err_to_name(err));
        goto done;
    }
    exec->iterations = response.iterations;
    exec->tool_calls = response.tool_calls;
    exec->prompt_tokens = response.prompt_tokens;
    exec->completion_tokens = response.completion_tokens;
    if (response.status == CLAW_CORE_RESPONSE_STATUS_OK && response.text) {
        *out_result = strdup(response.text);
        exec->state = *out_result ? CLAW_AUTOMATION_STATE_SUCCESS :
                      CLAW_AUTOMATION_STATE_FAILED;
    } else {
        exec->state = CLAW_AUTOMATION_STATE_FAILED;
        strlcpy(exec->error, response.error_message ? response.error_message :
                "agent run failed", sizeof(exec->error));
    }

done:
    automation_lock();
    if (s_run.cancel_requested) {
        exec->state = CLAW_AUTOMATION_STATE_CANCELLED;
        strlcpy(exec->error, "cancelled", sizeof(exec->error));
    }
    s_run.active_request_id = 0;
    s_run.cancel_requested = false;
    automation_unlock();
    free(response.text);
    free(response.error_message);
    free(response.target_channel);
    free(response.target_chat_id);
}

static void finish_execution(const claw_automation_def_t *def,
                             const char *instruction,
                             claw_automation_execution_t *exec,
                             char *result)
{
    (void)instruction;
    bool failed = exec->state == CLAW_AUTOMATION_STATE_FAILED ||
                  exec->state == CLAW_AUTOMATION_STATE_TIMEOUT;
    cJSON *structured = extract_structured_result(result);
    bool changed = true;
    bool should_notify = true;
    bool dedup_duplicate = false;
    cJSON *baseline = NULL;

    load_baseline(def->id, &baseline);
    if (result && result[0]) {
        build_sha_prefix(result, exec->hash, sizeof(exec->hash));
    } else {
        build_sha_prefix("", exec->hash, sizeof(exec->hash));
    }

    if (structured) {
        cJSON *summary = cJSON_GetObjectItem(structured, "summary");

        if (cJSON_IsString(summary)) {
            strlcpy(exec->summary, summary->valuestring, sizeof(exec->summary));
        }
        cJSON *changed_json = cJSON_GetObjectItem(structured, "changed");

        if (cJSON_IsBool(changed_json) && def->type == CLAW_AUTOMATION_TYPE_AGENT_TASK) {
            changed = cJSON_IsTrue(changed_json);
        }
        cJSON *notify_json = cJSON_GetObjectItem(structured, "should_notify");

        if (cJSON_IsBool(notify_json)) {
            should_notify = cJSON_IsTrue(notify_json);
        }
        cJSON *dedup = cJSON_GetObjectItem(structured, "deduplication_key");

        if (cJSON_IsString(dedup) && baseline) {
            const char *previous = cJSON_GetStringValue(
                                       cJSON_GetObjectItem(baseline, "dedup_key"));

            if (previous && strcmp(previous, dedup->valuestring) == 0) {
                dedup_duplicate = true;
            }
        }
    } else if (result && result[0]) {
        strlcpy(exec->summary, result, sizeof(exec->summary));
    }
    if (!exec->summary[0] && result && result[0]) {
        strlcpy(exec->summary, result, sizeof(exec->summary));
    }
    if (!exec->summary[0] && exec->error[0]) {
        strlcpy(exec->summary, exec->error, sizeof(exec->summary));
    }

    /* Deterministic monitoring uses the configured comparison, not wording;
     * without a threshold it compares normalized result hashes. */
    if (def->type == CLAW_AUTOMATION_TYPE_MONITORING) {
        bool threshold_changed = true;

        if (compare_threshold(def, structured, &threshold_changed)) {
            changed = threshold_changed;
        } else if (baseline && result) {
            const char *previous_hash = cJSON_GetStringValue(
                                            cJSON_GetObjectItem(baseline, "hash"));

            changed = !previous_hash || strcmp(previous_hash, exec->hash) != 0;
        }
    } else if (def->type != CLAW_AUTOMATION_TYPE_AGENT_TASK && baseline && result) {
        const char *previous_hash = cJSON_GetStringValue(
                                        cJSON_GetObjectItem(baseline, "hash"));

        changed = !previous_hash || strcmp(previous_hash, exec->hash) != 0;
    }
    exec->changed = changed;

    bool notify = should_notify && policy_allows_delivery(def, changed, failed,
                                                          dedup_duplicate);

    if (notify) {
        char *message = calloc(1, 1024);
        char delivery[16] = {0};

        if (message) {
            snprintf(message, sizeof(char) * 1024, "[%s]\n%s",
                     def->name, exec->summary[0] ? exec->summary : "");
        }
        esp_err_t err = message ? deliver_result(def, message, delivery, sizeof(delivery)) :
                          ESP_ERR_NO_MEM;

        free(message);
        exec->notified = true;
        strlcpy(exec->delivery, delivery, sizeof(exec->delivery));
        if (err != ESP_OK && exec->state == CLAW_AUTOMATION_STATE_SUCCESS) {
            exec->state = CLAW_AUTOMATION_STATE_DELIVERY_FAILED;
        }
    } else {
        exec->notified = false;
        strlcpy(exec->delivery, "skipped", sizeof(exec->delivery));
    }

    /* Persist the result first; a delivery failure never reruns the agent. */
    (void)claw_automation_store_write_execution(exec, result);
    if (exec->state == CLAW_AUTOMATION_STATE_SUCCESS ||
            exec->state == CLAW_AUTOMATION_STATE_NO_CHANGES) {
        update_baseline(def, exec, result);
    }
    cJSON_Delete(structured);
    cJSON_Delete(baseline);
}

static void execute_item(const automation_queue_item_t *item)
{
    claw_automation_def_t def;
    char *instruction = NULL;
    claw_automation_execution_t exec = {0};
    char *result = NULL;

    strlcpy(exec.id, item->exec_id, sizeof(exec.id));
    strlcpy(exec.automation_id, item->automation_id, sizeof(exec.automation_id));
    strlcpy(exec.event_id, item->event_id, sizeof(exec.event_id));
    exec.scheduled_ms = item->scheduled_ms;
    exec.started_ms = automation_now_ms();
    exec.state = CLAW_AUTOMATION_STATE_RUNNING;

    esp_err_t err = claw_automation_store_load_def(item->automation_id, &def, &instruction);

    if (err != ESP_OK) {
        exec.state = CLAW_AUTOMATION_STATE_SKIPPED;
        strlcpy(exec.error, "automation definition missing", sizeof(exec.error));
        exec.finished_ms = automation_now_ms();
        exec.duration_ms = (uint32_t)(exec.finished_ms - exec.started_ms);
        (void)claw_automation_store_write_execution(&exec, NULL);
        free(instruction);
        return;
    }
    strlcpy(exec.automation_name, def.name, sizeof(exec.automation_name));
    if (!item->manual && (!def.enabled || def.paused)) {
        exec.state = CLAW_AUTOMATION_STATE_SKIPPED;
        strlcpy(exec.error, "automation is disabled or paused", sizeof(exec.error));
        exec.finished_ms = automation_now_ms();
        exec.duration_ms = (uint32_t)(exec.finished_ms - exec.started_ms);
        (void)claw_automation_store_write_execution(&exec, NULL);
        free(instruction);
        return;
    }

    automation_lock();
    strlcpy(s_run.active_exec_id, exec.id, sizeof(s_run.active_exec_id));
    strlcpy(s_run.active_automation_id, def.id, sizeof(s_run.active_automation_id));
    automation_unlock();

    ESP_LOGI(TAG, "execution %s start automation=%s type=%d", exec.id, def.id, (int)def.type);
    (void)claw_automation_store_write_running(&exec);
    wait_for_interactive();
    ESP_LOGI(TAG, "execution %s interactive wait done (%.1fs)",
             exec.id, (double)(automation_now_ms() - exec.started_ms) / 1000.0);

    switch (def.type) {
    case CLAW_AUTOMATION_TYPE_REMINDER:
        run_reminder(&def, instruction, &exec, &result);
        break;
    case CLAW_AUTOMATION_TYPE_AGENT_TASK:
        run_agent(&def, instruction, &exec, &result);
        break;
    case CLAW_AUTOMATION_TYPE_MONITORING:
    case CLAW_AUTOMATION_TYPE_CAPABILITY_TASK:
    default:
        run_capability(&def, &exec, &result);
        break;
    }

    exec.finished_ms = automation_now_ms();
    exec.duration_ms = exec.finished_ms > exec.started_ms ?
                       (uint32_t)(exec.finished_ms - exec.started_ms) : 0;
    if (def.max_iterations > 0 && exec.iterations > def.max_iterations) {
        exec.state = CLAW_AUTOMATION_STATE_FAILED;
        snprintf(exec.error, sizeof(exec.error), "iteration limit exceeded (%u > %u)",
                 (unsigned)exec.iterations, (unsigned)def.max_iterations);
    }
    if (def.max_tool_calls > 0 && exec.tool_calls > def.max_tool_calls) {
        exec.state = CLAW_AUTOMATION_STATE_FAILED;
        snprintf(exec.error, sizeof(exec.error), "tool call limit exceeded (%u > %u)",
                 (unsigned)exec.tool_calls, (unsigned)def.max_tool_calls);
    }
    ESP_LOGI(TAG, "execution %s executing done, finishing", exec.id);
    finish_execution(&def, instruction, &exec, result);
    ESP_LOGI(TAG, "execution %s persisted state=%s", exec.id,
             claw_automation_state_name(exec.state));

    automation_lock();
    s_run.active_exec_id[0] = '\0';
    s_run.active_automation_id[0] = '\0';
    automation_unlock();
    free(result);
    free(instruction);
    ESP_LOGI(TAG, "execution %s finished: %s", exec.id,
             claw_automation_state_name(exec.state));
}

static void automation_worker(void *arg)
{
    (void)arg;

    for (;;) {
        automation_queue_item_t item;

        if (xSemaphoreTake(s_run.wake, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        while (queue_pop(&item)) {
            execute_item(&item);
        }
    }
}

/* ---------------------------------------------------------------------- */
/* CRUD                                                                   */
/* ---------------------------------------------------------------------- */

static esp_err_t load_or_default(const char *id, claw_automation_def_t *def)
{
    char *instruction = NULL;
    esp_err_t err = claw_automation_store_load_def(id, def, &instruction);

    free(instruction);
    return err;
}

static bool automation_storage_available(void)
{
    uint64_t total = 0;
    uint64_t free_bytes = 0;

    if (claw_paths_get_space(CLAW_PATH_DATA, &total, &free_bytes) != ESP_OK) {
        return true; /* Do not block when the provider is unavailable. */
    }
    if (free_bytes < 8192) {
        ESP_LOGE(TAG, "automation storage is full (free=%u of %u)",
                 (unsigned int)free_bytes, (unsigned int)total);
        return false;
    }
    return true;
}

esp_err_t claw_automation_create(const claw_automation_def_t *def,
                                 const char *instruction,
                                 char *out_id,
                                 size_t out_id_size)
{
    char err[160];

    if (!def || !out_id || out_id_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!automation_storage_available()) {
        return ESP_ERR_NO_MEM;
    }
    claw_automation_def_t *copy = calloc(1, sizeof(*copy));
    claw_automation_def_t *existing = calloc(1, sizeof(*existing));

    if (!copy || !existing) {
        free(copy);
        free(existing);
        return ESP_ERR_NO_MEM;
    }
    *copy = *def;
    if (!copy->id[0]) {
        char id[CLAW_AUTOMATION_ID_LEN];

        make_automation_id(id, sizeof(id));
        strlcpy(copy->id, id, sizeof(copy->id));
    }
    if (copy->revision == 0) {
        copy->revision = 1;
    }
    esp_err_t err_code = claw_automation_validate_def(copy, instruction, err, sizeof(err));

    if (err_code != ESP_OK) {
        ESP_LOGW(TAG, "create rejected: %s", err);
        free(copy);
        free(existing);
        return err_code;
    }
    if (load_or_default(copy->id, existing) == ESP_OK) {
        free(copy);
        free(existing);
        return ESP_ERR_INVALID_STATE;
    }
    free(existing);
    err_code = claw_automation_store_save_def(copy, instruction ? instruction : "");
    if (err_code != ESP_OK) {
        free(copy);
        return err_code;
    }
    err_code = claw_automation_sync_scheduler(copy);
    if (err_code != ESP_OK) {
        ESP_LOGW(TAG, "scheduler sync failed: %s", esp_err_to_name(err_code));
    }
    strlcpy(out_id, copy->id, out_id_size);
    free(copy);
    return ESP_OK;
}

esp_err_t claw_automation_update(const char *id,
                                 const claw_automation_def_t *def,
                                 const char *instruction,
                                 uint32_t expected_revision)
{
    char *current_instruction = NULL;
    char err[160];

    if (!id || !def) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!automation_storage_available()) {
        return ESP_ERR_NO_MEM;
    }
    claw_automation_def_t *current = calloc(1, sizeof(*current));
    claw_automation_def_t *copy = calloc(1, sizeof(*copy));

    if (!current || !copy) {
        free(current);
        free(copy);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err_code = claw_automation_store_load_def(id, current, &current_instruction);

    free(current_instruction);
    if (err_code != ESP_OK) {
        free(current);
        free(copy);
        return err_code;
    }
    if (expected_revision != 0 && current->revision != expected_revision) {
        free(current);
        free(copy);
        return ESP_ERR_INVALID_STATE;
    }
    *copy = *def;
    strlcpy(copy->id, id, sizeof(copy->id));
    copy->revision = current->revision + 1;
    free(current);
    err_code = claw_automation_validate_def(copy, instruction, err, sizeof(err));
    if (err_code != ESP_OK) {
        ESP_LOGW(TAG, "update rejected: %s", err);
        free(copy);
        return err_code;
    }
    err_code = claw_automation_store_save_def(copy, instruction ? instruction : "");
    if (err_code == ESP_OK) {
        (void)claw_automation_sync_scheduler(copy);
    }
    free(copy);
    return err_code;
}

esp_err_t claw_automation_remove(const char *id)
{
    if (!id || !id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    (void)claw_automation_remove_scheduler(id);
    return claw_automation_store_delete_def(id);
}

esp_err_t claw_automation_set_enabled(const char *id, bool enabled)
{
    claw_automation_def_t def;
    char *instruction = NULL;
    esp_err_t err = claw_automation_store_load_def(id, &def, &instruction);

    if (err != ESP_OK) {
        free(instruction);
        return err;
    }
    def.enabled = enabled;
    def.revision++;
    err = claw_automation_store_save_def(&def, instruction ? instruction : "");
    if (err == ESP_OK) {
        (void)claw_automation_sync_scheduler(&def);
    }
    free(instruction);
    return err;
}

esp_err_t claw_automation_pause(const char *id)
{
    claw_automation_def_t def;
    char *instruction = NULL;
    esp_err_t err = claw_automation_store_load_def(id, &def, &instruction);

    if (err != ESP_OK) {
        free(instruction);
        return err;
    }
    def.paused = true;
    def.revision++;
    err = claw_automation_store_save_def(&def, instruction ? instruction : "");
    if (err == ESP_OK) {
        char sched_id[CAP_SCHEDULER_ID_LEN];

        snprintf(sched_id, sizeof(sched_id), "auto_%s", id);
        (void)cap_scheduler_pause(sched_id);
    }
    free(instruction);
    return err;
}

esp_err_t claw_automation_resume(const char *id)
{
    claw_automation_def_t def;
    char *instruction = NULL;
    esp_err_t err = claw_automation_store_load_def(id, &def, &instruction);

    if (err != ESP_OK) {
        free(instruction);
        return err;
    }
    def.paused = false;
    def.enabled = true;
    def.revision++;
    err = claw_automation_store_save_def(&def, instruction ? instruction : "");
    if (err == ESP_OK) {
        (void)claw_automation_sync_scheduler(&def);
    }
    free(instruction);
    return err;
}

/* ---------------------------------------------------------------------- */
/* Queue entry points                                                     */
/* ---------------------------------------------------------------------- */

esp_err_t claw_automation_dispatch(const char *automation_id, const char *event_id)
{
    automation_queue_item_t item = {0};
    claw_automation_def_t def;

    if (!automation_id || !automation_id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    if (load_or_default(automation_id, &def) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    if (!def.enabled || def.paused) {
        return ESP_ERR_INVALID_STATE;
    }
    strlcpy(item.automation_id, automation_id, sizeof(item.automation_id));
    strlcpy(item.event_id, event_id ? event_id : "", sizeof(item.event_id));
    item.scheduled_ms = automation_now_ms();
    make_exec_id(item.exec_id, sizeof(item.exec_id));
    if (!queue_push(&item)) {
        ESP_LOGW(TAG, "execution queue is full; dropping %s", automation_id);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t claw_automation_run_now(const char *id, char *out_exec_id, size_t out_size)
{
    automation_queue_item_t item = {0};
    claw_automation_def_t def;

    if (!id || !id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    if (load_or_default(id, &def) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    strlcpy(item.automation_id, id, sizeof(item.automation_id));
    item.scheduled_ms = automation_now_ms();
    item.manual = true;
    make_exec_id(item.exec_id, sizeof(item.exec_id));
    /* Reject a second concurrent run of the same automation. */
    automation_lock();
    bool busy = s_run.active_automation_id[0] &&
                strcmp(s_run.active_automation_id, id) == 0;

    for (size_t i = 0; i < s_run.count && !busy; i++) {
        size_t index = (s_run.head + i) % CLAW_AUTOMATION_QUEUE_LEN;

        if (strcmp(s_run.queue[index].automation_id, id) == 0) {
            busy = true;
        }
    }
    automation_unlock();
    if (busy) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!queue_push(&item)) {
        return ESP_ERR_NO_MEM;
    }
    if (out_exec_id && out_size > 0) {
        strlcpy(out_exec_id, item.exec_id, out_size);
    }
    return ESP_OK;
}

esp_err_t claw_automation_cancel(const char *exec_id)
{
    if (!exec_id || !exec_id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    if (queue_remove(exec_id)) {
        claw_automation_execution_t exec = {0};

        strlcpy(exec.id, exec_id, sizeof(exec.id));
        exec.state = CLAW_AUTOMATION_STATE_CANCELLED;
        exec.started_ms = automation_now_ms();
        exec.finished_ms = exec.started_ms;
        (void)claw_automation_store_write_execution(&exec, NULL);
        return ESP_OK;
    }
    automation_lock();
    bool active = strcmp(s_run.active_exec_id, exec_id) == 0;

    if (active) {
        s_run.cancel_requested = true;
        if (s_run.active_request_id != 0) {
            (void)claw_agent_mgr_cancel_root_request(s_run.active_request_id);
        }
    }
    automation_unlock();
    return active ? ESP_OK : ESP_ERR_NOT_FOUND;
}

/* ---------------------------------------------------------------------- */
/* Drafts                                                                 */
/* ---------------------------------------------------------------------- */

static void draft_summary(const claw_automation_def_t *def, char *out, size_t size)
{
    char schedule[96];

    switch (def->schedule_kind) {
    case CLAW_AUTOMATION_SCHEDULE_ONCE:
        snprintf(schedule, sizeof(schedule), "once");
        break;
    case CLAW_AUTOMATION_SCHEDULE_DAILY:
        snprintf(schedule, sizeof(schedule), "daily %s", def->time);
        break;
    case CLAW_AUTOMATION_SCHEDULE_WEEKLY:
        snprintf(schedule, sizeof(schedule), "weekly %s (mask 0x%02x)",
                 def->time, def->weekdays);
        break;
    case CLAW_AUTOMATION_SCHEDULE_INTERVAL:
        snprintf(schedule, sizeof(schedule), "every %lld ms",
                 (long long)def->interval_ms);
        break;
    case CLAW_AUTOMATION_SCHEDULE_CRON:
    default:
        snprintf(schedule, sizeof(schedule), "cron %s", def->cron);
        break;
    }
    snprintf(out, size, "%s\n• %s\n• %s\n• delivery: %s/%s\n• limits: %us, %u tokens",
             def->name, schedule, def->description,
             def->channel == CLAW_AUTOMATION_DELIVERY_TELEGRAM ? "telegram" :
             def->channel == CLAW_AUTOMATION_DELIVERY_NONE ? "none" : "web",
             def->policy == CLAW_AUTOMATION_POLICY_ALWAYS ? "always" :
             def->policy == CLAW_AUTOMATION_POLICY_ON_CHANGE ? "on_change" :
             def->policy == CLAW_AUTOMATION_POLICY_ON_ERROR ? "on_error" : "never",
             (unsigned)(def->timeout_ms / 1000), (unsigned)def->token_budget);
}

esp_err_t claw_automation_create_draft(const char *draft_json,
                                       const char *instruction,
                                       const char *chat_id,
                                       char *out_draft_id,
                                       size_t out_draft_id_size,
                                       char *out_summary,
                                       size_t out_summary_size)
{
    if (!draft_json || !out_draft_id) {
        return ESP_ERR_INVALID_ARG;
    }
    cJSON *root = cJSON_Parse(draft_json);

    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    claw_automation_def_t def;

    esp_err_t err = claw_automation_def_from_json(root, &def);

    cJSON_Delete(root);
    if (err != ESP_OK) {
        return err;
    }
    def.enabled = false;
    char err_text[160];

    err = claw_automation_validate_def(&def, instruction, err_text, sizeof(err_text));
    if (err != ESP_OK) {
        return err;
    }
    char draft_id[CLAW_AUTOMATION_DRAFT_LEN];

    snprintf(draft_id, sizeof(draft_id), "dr_%013" PRId64, automation_now_ms());
    cJSON *def_json = claw_automation_def_to_json(&def);
    char *rendered = def_json ? cJSON_PrintUnformatted(def_json) : NULL;

    cJSON_Delete(def_json);
    if (!rendered) {
        return ESP_ERR_NO_MEM;
    }
    err = claw_automation_store_save_draft(draft_id, rendered, instruction, chat_id);
    free(rendered);
    if (err != ESP_OK) {
        return err;
    }
    if (out_draft_id && out_draft_id_size > 0) {
        strlcpy(out_draft_id, draft_id, out_draft_id_size);
    }
    if (out_summary && out_summary_size > 0) {
        draft_summary(&def, out_summary, out_summary_size);
    }
    if (s_automation.draft_ui_fn && chat_id && chat_id[0]) {
        (void)s_automation.draft_ui_fn(chat_id, draft_id, out_summary,
                                       s_automation.draft_ui_user_ctx);
    }
    return ESP_OK;
}

esp_err_t claw_automation_confirm_draft(const char *draft_id,
                                        char *out_id,
                                        size_t out_id_size)
{
    char *json = NULL;
    esp_err_t err = claw_automation_store_load_draft(draft_id, &json);

    if (err != ESP_OK) {
        return err;
    }
    cJSON *root = cJSON_Parse(json);

    free(json);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_RESPONSE;
    }
    cJSON *def_json = cJSON_GetObjectItem(root, "def");
    const char *instruction = cJSON_GetStringValue(
                                  cJSON_GetObjectItem(root, "instruction"));
    claw_automation_def_t def;

    err = cJSON_IsObject(def_json) ? claw_automation_def_from_json(def_json, &def) :
          ESP_ERR_INVALID_ARG;
    cJSON_Delete(root);
    if (err != ESP_OK) {
        return err;
    }
    def.enabled = true;
    char id[CLAW_AUTOMATION_ID_LEN] = {0};

    err = claw_automation_create(&def, instruction ? instruction : "", id, sizeof(id));
    if (err == ESP_OK) {
        (void)claw_automation_store_delete_draft(draft_id);
        if (out_id && out_id_size > 0) {
            strlcpy(out_id, id, out_id_size);
        }
    }
    return err;
}

esp_err_t claw_automation_discard_draft(const char *draft_id)
{
    return claw_automation_store_delete_draft(draft_id);
}

esp_err_t claw_automation_get_draft(const char *draft_id, char **out_json)
{
    return claw_automation_store_load_draft(draft_id, out_json);
}

/* ---------------------------------------------------------------------- */
/* Public read APIs                                                       */
/* ---------------------------------------------------------------------- */

esp_err_t claw_automation_list_json(size_t offset, size_t limit, const char *query,
                                    char **out_json)
{
    return claw_automation_store_list_json(offset, limit, query, out_json);
}

esp_err_t claw_automation_get_json(const char *id, bool with_instruction, char **out_json)
{
    return claw_automation_store_get_json(id, with_instruction, out_json);
}

esp_err_t claw_automation_history_json(const char *automation_id,
                                       size_t offset,
                                       size_t limit,
                                       char **out_json)
{
    return claw_automation_store_history_json(automation_id, offset, limit, out_json);
}

esp_err_t claw_automation_execution_json(const char *exec_id, char **out_json)
{
    return claw_automation_store_execution_json(exec_id, out_json);
}

esp_err_t claw_automation_summary_json(char **out_json)
{
    return claw_automation_store_summary_json(out_json);
}

size_t claw_automation_queue_depth(void)
{
    size_t depth;

    automation_lock();
    depth = s_run.count;
    automation_unlock();
    return depth;
}

esp_err_t claw_automation_preview_json(const claw_automation_def_t *def,
                                       size_t count,
                                       char **out_json)
{
    int64_t times[8];
    size_t found = 0;

    if (count > sizeof(times) / sizeof(times[0])) {
        count = sizeof(times) / sizeof(times[0]);
    }
    esp_err_t err = claw_automation_preview_ms(def, count, times, &found);

    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        return err;
    }
    cJSON *root = cJSON_CreateObject();
    cJSON *array = cJSON_CreateArray();

    if (!root || !array) {
        cJSON_Delete(root);
        cJSON_Delete(array);
        return ESP_ERR_NO_MEM;
    }
    for (size_t i = 0; i < found; i++) {
        cJSON_AddItemToArray(array, cJSON_CreateNumber((double)times[i]));
    }
    cJSON_AddItemToObject(root, "next", array);
    *out_json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return *out_json ? ESP_OK : ESP_ERR_NO_MEM;
}

/* ---------------------------------------------------------------------- */
/* Init                                                                   */
/* ---------------------------------------------------------------------- */

void claw_automation_set_delivery_fn(claw_automation_delivery_fn fn, void *user_ctx)
{
    s_automation.delivery_fn = fn;
    s_automation.delivery_user_ctx = user_ctx;
}

void claw_automation_set_draft_ui_fn(claw_automation_draft_ui_fn fn, void *user_ctx)
{
    s_automation.draft_ui_fn = fn;
    s_automation.draft_ui_user_ctx = user_ctx;
}

esp_err_t claw_automation_start(void)
{
    if (!s_automation.initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_run.started) {
        return ESP_OK;
    }
    if (!s_run.lock) {
        s_run.lock = xSemaphoreCreateRecursiveMutex();
    }
    if (!s_run.wake) {
        s_run.wake = xSemaphoreCreateBinary();
    }
    if (!s_run.lock || !s_run.wake) {
        return ESP_ERR_NO_MEM;
    }
    if (!s_run.task) {
        BaseType_t rc = xTaskCreateWithCaps(automation_worker, AUTOMATION_TASK_NAME,
                                            16384, NULL, 4, &s_run.task,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

        if (rc != pdPASS) {
            rc = xTaskCreate(automation_worker, AUTOMATION_TASK_NAME,
                             12288, NULL, 4, &s_run.task);
        }
        if (rc != pdPASS) {
            s_run.task = NULL;
            return ESP_ERR_NO_MEM;
        }
    }
    (void)claw_automation_store_mark_interrupted();
    s_run.started = true;
    ESP_LOGI(TAG, "started (queue=%d, history/automation=%d, history total=%d KiB)",
             CLAW_AUTOMATION_QUEUE_LEN, CLAW_AUTOMATION_HISTORY_PER_TASK,
             CLAW_AUTOMATION_HISTORY_TOTAL_BYTES / 1024);
    return ESP_OK;
}

esp_err_t claw_automation_stop(void)
{
    if (s_run.task) {
        vTaskDeleteWithCaps(s_run.task);
        s_run.task = NULL;
    }
    s_run.started = false;
    return ESP_OK;
}

esp_err_t claw_automation_init(const claw_automation_config_t *config)
{
    if (!config || !config->root_dir) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_automation.initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = claw_automation_store_init(config->root_dir);

    if (err != ESP_OK) {
        return err;
    }
    s_automation.delivery_fn = config->delivery_fn;
    s_automation.delivery_user_ctx = config->delivery_user_ctx;
    s_automation.draft_ui_fn = config->draft_ui_fn;
    s_automation.draft_ui_user_ctx = config->draft_ui_user_ctx;
    (void)claw_cap_set_llm_authorizer(automation_cap_authorizer, NULL);
    claw_event_router_rule_t existing = {0};
    esp_err_t rule_err = claw_event_router_get_rule("automation_dispatch", &existing);

    claw_event_router_free_rule(&existing);
    if (rule_err != ESP_OK) {
        static const char rule_json[] =
            "{\"id\":\"automation_dispatch\","
            "\"description\":\"Queue executions for scheduler-fired automations.\","
            "\"enabled\":true,\"consume_on_match\":true,"
            "\"match\":{\"event_type\":\"automation_run\"},"
            "\"actions\":[{\"type\":\"call_cap\",\"cap\":\"automation_dispatch\","
            "\"input\":{\"automation_id\":\"{{event.event_key}}\","
            "\"event_id\":\"{{event.event_id}}\"}}]}";

        rule_err = claw_event_router_add_rule_json(rule_json);
        if (rule_err == ESP_OK) {
            ESP_LOGI(TAG, "registered automation_dispatch router rule");
        } else {
            ESP_LOGW(TAG, "could not register automation_dispatch rule: %s",
                     esp_err_to_name(rule_err));
        }
    }
    s_automation.initialized = true;
    return ESP_OK;
}
