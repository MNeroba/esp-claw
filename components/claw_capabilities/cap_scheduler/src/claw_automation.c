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
#include "claw_cap_policy.h"
#include "claw_core.h"
#include "claw_event_router.h"
#include "claw_paths.h"
#include "claw_session_mgr.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

static const char *TAG = "claw_automation";

/* Autonomous runs use the shared deny-by-default capability policy. The policy
 * table is the single immutable source of truth for read-only exceptions and
 * side-effect classes; there is no prefix matching and no fallback to the
 * default allowlist when the automation definition cannot be identified. */
static bool automation_cap_authorizer(const char *group_id,
                                      const claw_cap_descriptor_t *descriptor,
                                      const claw_cap_call_context_t *ctx,
                                      void *user_ctx)
{
    (void)user_ctx;

    if (!ctx || !ctx->channel || strcmp(ctx->channel, "automation") != 0) {
        /* Trusted/legacy callers keep the existing registry flags, visibility
         * and group rules; this authorizer only narrows autonomous runs. */
        return true;
    }
    if (!descriptor || !descriptor->id) {
        return false;
    }

    const char *session = ctx->session_id ? ctx->session_id : "";
    const char *prefix = "auto_";
    size_t prefix_len = strlen(prefix);
    bool identity_known = strncmp(session, prefix, prefix_len) == 0 &&
                          session[prefix_len] != '\0';
    claw_automation_def_t *def = NULL;
    char *instruction = NULL;
    claw_cap_autonomous_request_t request = {
        .autonomous = true,
        .identity_known = identity_known,
        .capability_id = descriptor->id,
        .group_id = group_id,
        .definition = CLAW_CAP_DEFINITION_MISSING,
    };
    claw_cap_auth_decision_t decision;

    if (identity_known) {
        def = calloc(1, sizeof(*def));
        if (!def) {
            ESP_LOGW(TAG, "cannot allocate automation definition for session %s",
                     session);
            return false;
        }
        esp_err_t err = claw_automation_store_load_def_checked(
            session + prefix_len, def, &instruction);
        if (err == ESP_OK) {
            request.definition = CLAW_CAP_DEFINITION_LOADED;
            request.tools_csv = def->tools_csv[0] ? def->tools_csv : NULL;
        } else if (err == ESP_ERR_NOT_FOUND) {
            request.definition = CLAW_CAP_DEFINITION_MISSING;
            ESP_LOGW(TAG, "automation definition for session %s is missing",
                     session);
        } else {
            request.definition = CLAW_CAP_DEFINITION_INVALID;
            ESP_LOGW(TAG, "automation definition for session %s is invalid: %s",
                     session, esp_err_to_name(err));
        }
    }

    decision = claw_cap_policy_authorize_autonomous(&request);
    if (!claw_cap_policy_is_allowed(decision)) {
        const claw_cap_policy_entry_t *entry =
            claw_cap_policy_lookup(descriptor->id);

        if (entry) {
            ESP_LOGW(TAG, "capability '%s' (%s) denied for automation session %s: %s",
                     descriptor->id, claw_cap_effect_name(entry->effect), session,
                     claw_cap_auth_decision_name(decision));
        } else {
            ESP_LOGW(TAG, "capability '%s' denied for automation session %s: %s",
                     descriptor->id, session,
                     claw_cap_auth_decision_name(decision));
        }
    }
    free(instruction);
    free(def);
    return claw_cap_policy_is_allowed(decision);
}

#define AUTOMATION_TASK_NAME        "automation"
#define AUTOMATION_INTERACTIVE_WAIT_MS 30000
#define AUTOMATION_RESULT_BUF       4096
#define AUTOMATION_DELIVERY_MESSAGE_MAX 1024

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
    bool misfire_checked;
    bool misfire_running;
    volatile bool txn_checked;
    volatile bool txn_dirty;
    bool slot_blocked;
    uint32_t next_exec_seq;
    /* Bounded AUTO-02 reconciliation report (no history, no permanent task). */
    unsigned link_checked;
    unsigned link_repaired;
    unsigned link_diverged;
    unsigned link_orphans;
    unsigned link_unreadable;
    char link_last_id[CLAW_AUTOMATION_ID_LEN];
    /* Deferred AUTO-01 outcomes: the router task owns its lock while it calls
     * automation_dispatch, so the scheduler journal is updated by the worker
     * instead of taking the scheduler lock under the router lock. */
    struct {
        char event_id[64];
        esp_err_t result;
    } scheduler_notes[CLAW_AUTOMATION_QUEUE_LEN];
    size_t scheduler_note_count;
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

/* Narrow internal accessors for the explicit delivery-retry adapter. The
 * adapter must serialize journal reads/writes with execution publication
 * without exposing the manager lock in a public header. */
void claw_automation_manager_lock(void)
{
    automation_lock();
}

void claw_automation_manager_unlock(void)
{
    automation_unlock();
}

static bool automation_storage_available(void);
static void automation_handle_misfire(void);
static void automation_reconcile_transactions(void);
static bool automation_reconcile_links_locked(void);
static void automation_mark_txn_dirty(void);
static bool queue_remove(const char *exec_id);

static int64_t automation_wall_ms(void)
{
    return (int64_t)time(NULL) * 1000LL;
}

static int64_t automation_monotonic_ms(void)
{
    return (int64_t)(esp_timer_get_time() / 1000LL);
}

static int64_t automation_now_ms(void)
{
    time_t now = time(NULL);

    return now > 1735689600 ? (int64_t)now * 1000LL :
           automation_monotonic_ms();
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
    if (!s_run.slot_blocked && s_run.count > 0) {
        *out = s_run.queue[s_run.head];
        s_run.head = (s_run.head + 1) % CLAW_AUTOMATION_QUEUE_LEN;
        s_run.count--;
        strlcpy(s_run.active_exec_id, out->exec_id, sizeof(s_run.active_exec_id));
        strlcpy(s_run.active_automation_id, out->automation_id,
                sizeof(s_run.active_automation_id));
        s_run.cancel_requested = false;
        ok = true;
    }
    automation_unlock();
    return ok;
}

static bool queue_reserve_locked(const automation_queue_item_t *item)
{
    if (s_run.active_automation_id[0] &&
            strcmp(s_run.active_automation_id, item->automation_id) == 0) {
        return false;
    }
    for (size_t i = 0; i < s_run.count; i++) {
        size_t index = (s_run.head + i) % CLAW_AUTOMATION_QUEUE_LEN;

        if (strcmp(s_run.queue[index].automation_id, item->automation_id) == 0) {
            return false;
        }
    }
    if (s_run.count < CLAW_AUTOMATION_QUEUE_LEN) {
        size_t tail = (s_run.head + s_run.count) % CLAW_AUTOMATION_QUEUE_LEN;

        s_run.queue[tail] = *item;
        s_run.count++;
        return true;
    }
    return false;
}

static bool queue_has_automation_locked(const char *automation_id)
{
    if (!automation_id || !automation_id[0]) {
        return false;
    }
    if (s_run.active_automation_id[0] &&
            strcmp(s_run.active_automation_id, automation_id) == 0) {
        return true;
    }
    for (size_t i = 0; i < s_run.count; i++) {
        size_t index = (s_run.head + i) % CLAW_AUTOMATION_QUEUE_LEN;

        if (strcmp(s_run.queue[index].automation_id, automation_id) == 0) {
            return true;
        }
    }
    return false;
}

/**
 * Reserve one queue slot and persist the QUEUED execution record before the
 * worker can observe the item. AUTO-01: the manager acknowledges a run only
 * after this durable record exists; boot recovery (mark_interrupted) then
 * reports a queued-but-not-started run as interrupted instead of losing it.
 *
 * The automation mutex is held across the record write so the worker cannot
 * pop a slot whose execution record is not durable yet. The bounded write is
 * the same one the previous "running" record needed.
 */
static esp_err_t queue_reserve_durable(const automation_queue_item_t *item,
                                       const claw_automation_def_t *def)
{
    claw_automation_execution_t exec = {0};
    esp_err_t err;

    if (!item || !item->automation_id[0] || !item->exec_id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    automation_lock();
    if (!queue_reserve_locked(item)) {
        automation_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    strlcpy(exec.id, item->exec_id, sizeof(exec.id));
    strlcpy(exec.automation_id, item->automation_id, sizeof(exec.automation_id));
    strlcpy(exec.event_id, item->event_id, sizeof(exec.event_id));
    if (def) {
        strlcpy(exec.automation_name, def->name, sizeof(exec.automation_name));
    }
    exec.scheduled_ms = item->scheduled_ms;
    exec.state = CLAW_AUTOMATION_STATE_QUEUED;
    err = claw_automation_store_write_running(&exec);
    if (err != ESP_OK) {
        (void)queue_remove(item->exec_id);
        automation_unlock();
        ESP_LOGE(TAG, "could not persist queued execution %s: %s",
                 item->exec_id, esp_err_to_name(err));
        return err;
    }
    automation_unlock();
    if (s_run.wake) {
        xSemaphoreGive(s_run.wake);
    }
    return ESP_OK;
}

static void automation_note_scheduler_dispatch(const char *event_id, esp_err_t result)
{
    if (!event_id || !event_id[0]) {
        return;
    }
    automation_lock();
    if (s_run.scheduler_note_count < CLAW_AUTOMATION_QUEUE_LEN) {
        size_t slot = s_run.scheduler_note_count++;

        strlcpy(s_run.scheduler_notes[slot].event_id, event_id,
                sizeof(s_run.scheduler_notes[slot].event_id));
        s_run.scheduler_notes[slot].result = result;
    } else {
        ESP_LOGW(TAG, "scheduler outcome queue full; %s remains accepted-pending",
                 event_id);
    }
    automation_unlock();
}

/* Runs without the automation mutex: cap_scheduler_note_dispatch takes the
 * scheduler mutex, and the scheduler task must never be asked for it while the
 * event-router task holds its own lock. */
static void automation_flush_scheduler_notes(void)
{
    struct {
        char event_id[64];
        esp_err_t result;
    } pending[CLAW_AUTOMATION_QUEUE_LEN];
    size_t count;

    automation_lock();
    count = s_run.scheduler_note_count;
    memcpy(pending, s_run.scheduler_notes, count * sizeof(pending[0]));
    s_run.scheduler_note_count = 0;
    automation_unlock();
    for (size_t i = 0; i < count; i++) {
        esp_err_t note = cap_scheduler_note_dispatch(pending[i].event_id,
                                                     pending[i].result);

        if (note != ESP_OK && note != ESP_ERR_NOT_FOUND) {
            ESP_LOGW(TAG, "could not record scheduler dispatch outcome for %s: %s",
                     pending[i].event_id, esp_err_to_name(note));
        }
    }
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

static claw_automation_delivery_source_t delivery_source_for(
    const claw_automation_def_t *def)
{
    switch (def->channel) {
    case CLAW_AUTOMATION_DELIVERY_NONE:
        return CLAW_AUTOMATION_DELIVERY_SOURCE_NONE;
    case CLAW_AUTOMATION_DELIVERY_WEB:
        return CLAW_AUTOMATION_DELIVERY_SOURCE_WEB;
    case CLAW_AUTOMATION_DELIVERY_TELEGRAM:
    default:
        return CLAW_AUTOMATION_DELIVERY_SOURCE_EXTERNAL;
    }
}

static const char *delivery_channel_name(claw_automation_delivery_channel_t channel)
{
    switch (channel) {
    case CLAW_AUTOMATION_DELIVERY_WEB:
        return "web";
    case CLAW_AUTOMATION_DELIVERY_NONE:
        return "none";
    case CLAW_AUTOMATION_DELIVERY_TELEGRAM:
    default:
        return "telegram";
    }
}

static bool delivery_transport_available(void)
{
    return s_automation.delivery_ex_fn || s_automation.delivery_fn;
}

static claw_automation_delivery_transport_t invoke_delivery(
    const claw_automation_def_t *def,
    const char *text)
{
    if (!text) {
        return CLAW_AUTOMATION_DELIVERY_TRANSPORT_UNATTEMPTED;
    }
    if (s_automation.delivery_ex_fn) {
        return s_automation.delivery_ex_fn("telegram", def->chat_id, text,
                                           s_automation.delivery_user_ctx);
    }
    if (!s_automation.delivery_fn) {
        return CLAW_AUTOMATION_DELIVERY_TRANSPORT_UNATTEMPTED;
    }
    /* The legacy callback only reports esp_err_t. A non-OK result cannot
     * prove that the transport did not accept the message, so it is treated
     * as ambiguous and is never retried at this boundary. */
    esp_err_t err = s_automation.delivery_fn("telegram", def->chat_id, text,
                                             s_automation.delivery_user_ctx);

    return err == ESP_OK ? CLAW_AUTOMATION_DELIVERY_TRANSPORT_ACCEPTED :
           CLAW_AUTOMATION_DELIVERY_TRANSPORT_AMBIGUOUS;
}

static void set_delivery_state(claw_automation_execution_t *exec,
                               claw_automation_delivery_state_t state,
                               bool attempted)
{
    strlcpy(exec->delivery, claw_automation_delivery_state_name(state),
            sizeof(exec->delivery));
    exec->delivery_attempted = attempted;
    exec->notified = state == CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED;
}

/*
 * Persist the terminal result, then settle its notification. Returns false
 * when the result itself could not be persisted: in that case no delivery was
 * attempted and the caller must not advance the comparison baseline.
 *
 * The journal is written three times for an external notification:
 *   1. `pending` together with the result (no send started);
 *   2. `sending` immediately before the transport call, so a crash during the
 *      call is provably ambiguous on boot;
 *   3. the terminal outcome after the call.
 * If step 2 cannot be written, the transport is not called at all.
 */
static bool persist_delivery_result(const claw_automation_def_t *def,
                                    claw_automation_execution_t *exec,
                                    const char *result,
                                    bool notify,
                                    claw_automation_delivery_state_t *out_state)
{
    claw_automation_delivery_source_t source = delivery_source_for(def);
    claw_automation_delivery_plan_t plan = claw_automation_delivery_plan(
        notify, source, delivery_transport_available());
    char *message = NULL;
    esp_err_t save_err;

    /* Persist the exact prepared notification and its original destination
     * with the result, even when the transport is currently unavailable. The
     * explicit user retry later reuses these stored bytes and never rebuilds
     * the text from a newer definition. */
    if (notify && source == CLAW_AUTOMATION_DELIVERY_SOURCE_EXTERNAL) {
        message = calloc(1, AUTOMATION_DELIVERY_MESSAGE_MAX);
        if (message) {
            snprintf(message, AUTOMATION_DELIVERY_MESSAGE_MAX, "[%s]\n%s",
                     def->name, exec->summary[0] ? exec->summary : "");
            strlcpy(exec->delivery_text, message, sizeof(exec->delivery_text));
            strlcpy(exec->delivery_channel, delivery_channel_name(def->channel),
                    sizeof(exec->delivery_channel));
            strlcpy(exec->delivery_chat_id, def->chat_id,
                    sizeof(exec->delivery_chat_id));
        }
    }
    if (plan == CLAW_AUTOMATION_DELIVERY_PLAN_SEND && !message) {
        plan = CLAW_AUTOMATION_DELIVERY_PLAN_NOT_SENT;
    }
    set_delivery_state(exec,
                       claw_automation_delivery_initial_state(plan), false);
    save_err = claw_automation_store_write_execution(exec, result);
    if (save_err != ESP_OK) {
        ESP_LOGE(TAG, "execution %s save failed: %s; retrying once",
                 exec->id, esp_err_to_name(save_err));
        vTaskDelay(pdMS_TO_TICKS(200));
        save_err = claw_automation_store_write_execution(exec, result);
    }
    if (save_err != ESP_OK) {
        claw_automation_delivery_plan_t failed_plan =
            (plan == CLAW_AUTOMATION_DELIVERY_PLAN_SEND ||
             plan == CLAW_AUTOMATION_DELIVERY_PLAN_STORE) ?
            CLAW_AUTOMATION_DELIVERY_PLAN_NOT_SENT : plan;

        ESP_LOGE(TAG, "execution %s is not persisted; delivery suppressed", exec->id);
        *out_state = claw_automation_delivery_settle(
            failed_plan, CLAW_AUTOMATION_DELIVERY_TRANSPORT_UNATTEMPTED);
        set_delivery_state(exec, *out_state, false);
        (void)claw_automation_store_write_execution(exec, result);
        (void)claw_automation_store_record_last_execution(exec);
        free(message);
        return false;
    }

    bool provenance_ok = true;

    if (plan == CLAW_AUTOMATION_DELIVERY_PLAN_SEND) {
        set_delivery_state(exec, CLAW_AUTOMATION_DELIVERY_STATE_SENDING, true);
        provenance_ok = claw_automation_store_write_execution(exec, result) == ESP_OK;
        if (!provenance_ok) {
            ESP_LOGE(TAG, "execution %s send provenance was not persisted; "
                     "not sending", exec->id);
        }
    }
    bool attempted = claw_automation_delivery_attempt_allowed(plan, provenance_ok);
    claw_automation_delivery_transport_t transport =
        CLAW_AUTOMATION_DELIVERY_TRANSPORT_UNATTEMPTED;

    if (attempted) {
        transport = invoke_delivery(def, message);
    }
    *out_state = claw_automation_delivery_settle(plan, transport);
    set_delivery_state(exec, *out_state, attempted);
    free(message);
    return true;
}

static bool update_baseline(const claw_automation_def_t *def,
                            const claw_automation_execution_t *exec,
                            const char *result,
                            int threshold_state)
{
    cJSON *state = NULL;

    ESP_LOGI(TAG, "baseline update for %s (state=%s)", def->id,
             claw_automation_state_name(exec->state));
    if (claw_automation_store_load_state(def->id, &state) != ESP_OK ||
            !cJSON_IsObject(state)) {
        cJSON_Delete(state);
        state = cJSON_CreateObject();
    }
    if (!state) {
        return false;
    }
    /* Keep unrelated keys (notably misfire_seen) across baseline updates. */
    static const char *const replaced[] = {
        "hash", "summary", "changed", "last_run_ms", "last_execution_id",
        "above", "last_result", "dedup_key", "data",
    };

    for (size_t i = 0; i < sizeof(replaced) / sizeof(replaced[0]); i++) {
        cJSON_DeleteItemFromObjectCaseSensitive(state, replaced[i]);
    }
    cJSON_AddStringToObject(state, "hash", exec->hash);
    cJSON_AddStringToObject(state, "summary", exec->summary);
    cJSON_AddBoolToObject(state, "changed", exec->changed);
    cJSON_AddNumberToObject(state, "last_run_ms", (double)exec->finished_ms);
    cJSON_AddStringToObject(state, "last_execution_id", exec->id);
    if (threshold_state >= 0) {
        cJSON_AddBoolToObject(state, "above", threshold_state != 0);
    }
    if (result) {
        char truncated[513];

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
            char *rendered = cJSON_PrintUnformatted(data);

            if (rendered && strlen(rendered) <= 1024) {
                cJSON_AddItemToObject(state, "data", cJSON_Duplicate(data, true));
            }
            free(rendered);
        }
        cJSON_Delete(structured);
    }
    esp_err_t err = claw_automation_store_save_state(def->id, state);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "state save error for %s: %s", def->id, esp_err_to_name(err));
    }
    cJSON_Delete(state);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "baseline save failed for %s: %s", def->id, esp_err_to_name(err));
        return false;
    }
    return true;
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

static bool wait_for_interactive(void)
{
    claw_core_handle_t core = claw_agent_mgr_get_root_core();
    int64_t deadline = automation_monotonic_ms() + AUTOMATION_INTERACTIVE_WAIT_MS;

    while (core && automation_monotonic_ms() < deadline) {
        claw_core_diagnostics_t diag = {0};

        automation_lock();
        bool cancelled = s_run.cancel_requested;
        automation_unlock();
        if (cancelled) {
            return false;
        }
        if (claw_core_get_diagnostics(core, &diag) == ESP_OK &&
                diag.active_sessions == 0 && diag.queue_depth == 0) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    return true;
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
    if (!claw_cap_policy_default_read_only(def->capability)) {
        exec->state = CLAW_AUTOMATION_STATE_FAILED;
        strlcpy(exec->error, "capability is not allowed at execution time",
                sizeof(exec->error));
        free(output);
        return;
    }
    automation_lock();
    bool cancelled = s_run.cancel_requested;
    automation_unlock();
    if (cancelled) {
        exec->state = CLAW_AUTOMATION_STATE_CANCELLED;
        strlcpy(exec->error, "cancelled", sizeof(exec->error));
        free(output);
        return;
    }
    int64_t started = automation_monotonic_ms();
    esp_err_t err = claw_cap_call(def->capability,
                                  def->cap_input[0] ? def->cap_input : "{}",
                                  &ctx, output, AUTOMATION_RESULT_BUF);
    uint32_t timeout_ms = def->timeout_ms ? def->timeout_ms :
                          CLAW_AUTOMATION_DEFAULT_TIMEOUT_MS;

    if ((int64_t)timeout_ms > 0 &&
            automation_monotonic_ms() - started > (int64_t)timeout_ms) {
        exec->state = CLAW_AUTOMATION_STATE_TIMEOUT;
        snprintf(exec->error, sizeof(exec->error),
                 "capability exceeded timeout (%u ms)", (unsigned)timeout_ms);
        free(output);
        return;
    }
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

/* Merge one confirmed Agent Core response into the attempt accounting. Only a
 * confirmed response proves whether a capability was dispatched, so a missing
 * response leaves `response_received` false and the retry/outcome policy fails
 * closed. A request normally has one response; the merge stays truthful if a
 * drain ever yields more than one. */
static void record_core_outcome(claw_automation_execution_t *exec,
                                const claw_core_response_t *response)
{
    if (!response) {
        return;
    }
    if (!exec->core_outcome.response_received) {
        exec->core_outcome.response_received = true;
        exec->core_outcome.tool_calls_dispatched = response->tool_calls_dispatched;
        exec->core_outcome.tool_effects_uncertain = response->tool_effects_uncertain;
        exec->core_outcome.context_persisted = response->context_persisted;
    } else {
        if (UINT32_MAX - exec->core_outcome.tool_calls_dispatched <
                response->tool_calls_dispatched) {
            exec->core_outcome.tool_calls_dispatched = UINT32_MAX;
        } else {
            exec->core_outcome.tool_calls_dispatched += response->tool_calls_dispatched;
        }
        exec->core_outcome.tool_effects_uncertain =
            exec->core_outcome.tool_effects_uncertain || response->tool_effects_uncertain;
        exec->core_outcome.context_persisted =
            exec->core_outcome.context_persisted && response->context_persisted;
    }
    exec->outcome = claw_automation_attempt_outcome_classify(&exec->core_outcome);
}

static void run_agent(const claw_automation_def_t *def,
                      const char *instruction,
                      claw_automation_execution_t *exec,
                      char **out_result,
                      uint32_t timeout_ms,
                      uint32_t token_budget,
                      uint32_t max_iterations,
                      uint32_t max_tool_calls)
{
    char session_id[CLAW_SESSION_MGR_ID_SIZE];

    /* Every attempt starts with unknown core accounting. A submit/receive
     * failure must never inherit the previous attempt's clean outcome. */
    memset(&exec->core_outcome, 0, sizeof(exec->core_outcome));
    exec->outcome = CLAW_AUTOMATION_ATTEMPT_UNKNOWN;

    snprintf(session_id, sizeof(session_id), "auto_%s", def->id);
    claw_agent_mgr_root_input_t input = {0};
    claw_core_message_receipt_t receipt = {0};

    input.session_id = session_id;
    cJSON *baseline = NULL;
    char *prompt = NULL;

    load_baseline(def->id, &baseline);
    size_t prompt_size = strlen(instruction ? instruction : "") + 900;

    prompt = calloc(1, prompt_size);
    if (!prompt) {
        exec->state = CLAW_AUTOMATION_STATE_FAILED;
        strlcpy(exec->error, "no memory", sizeof(exec->error));
        cJSON_Delete(baseline);
        return;
    }
    snprintf(prompt, prompt_size, "%s", instruction ? instruction : "");
    if (baseline) {
        const char *previous = cJSON_GetStringValue(
                                   cJSON_GetObjectItem(baseline, "last_result"));
        const char *summary = cJSON_GetStringValue(
                                  cJSON_GetObjectItem(baseline, "summary"));
        const char *text = previous && previous[0] ? previous : summary;

        if (text && text[0]) {
            size_t used = strlen(prompt);

            snprintf(prompt + used, prompt_size - used,
                     "\n\nPrevious successful result (bounded, for comparison only):\n%.400s",
                     text);
        }
    }
    if (def->type == CLAW_AUTOMATION_TYPE_MONITORING ||
            (def->type == CLAW_AUTOMATION_TYPE_AGENT_TASK &&
             def->policy == CLAW_AUTOMATION_POLICY_ON_CHANGE)) {
        size_t used = strlen(prompt);

        snprintf(prompt + used, prompt_size - used,
                 "\n\nEnd with one JSON object: "
                 "{\"summary\":\"...\",\"changed\":true|false,"
                 "\"should_notify\":true|false,"
                 "\"deduplication_key\":\"...\",\"data\":{}}.");
    }
    cJSON_Delete(baseline);
    input.user_text = prompt;
    input.source_cap = "automation";
    input.event_type = "automation_run";
    input.source_channel = "automation";
    input.source_chat_id = def->id;
    input.target_channel = "automation";
    input.target_chat_id = def->id;
    input.token_budget = token_budget;
    input.max_output_tokens = def->max_output_tokens;
    input.max_iterations = max_iterations;
    input.max_tool_calls = max_tool_calls;

    esp_err_t err = claw_agent_mgr_post_root_message(&input, 5000, &receipt);

    if (err != ESP_OK) {
        free(prompt);
        exec->state = CLAW_AUTOMATION_STATE_FAILED;
        snprintf(exec->error, sizeof(exec->error), "submit: %s", esp_err_to_name(err));
        return;
    }
    free(prompt);
    if (receipt.disposition != CLAW_CORE_MESSAGE_QUEUED_NEW_RUN) {
        exec->state = CLAW_AUTOMATION_STATE_SKIPPED;
        strlcpy(exec->error, "automation session is busy", sizeof(exec->error));
        return;
    }
    claw_core_response_t response = {0};
    bool request_confirmed = false;

    exec->request_id = receipt.run_id;
    automation_lock();
    s_run.active_request_id = receipt.run_id;
    s_run.slot_blocked = false;
    bool cancelled_before_id = s_run.cancel_requested;
    automation_unlock();
    if (cancelled_before_id) {
        (void)claw_agent_mgr_cancel_root_request(receipt.run_id);
        exec->state = CLAW_AUTOMATION_STATE_CANCELLED;
        strlcpy(exec->error, "cancelled before request id", sizeof(exec->error));
        automation_lock();
        s_run.slot_blocked = true; /* drain before releasing the slot */
        automation_unlock();
        goto done;
    }

    err = claw_agent_mgr_receive_root_for(receipt.run_id, &response, timeout_ms);
    if (err == ESP_ERR_TIMEOUT) {
        (void)claw_agent_mgr_cancel_root_request(receipt.run_id);
        esp_err_t drain_err = ESP_ERR_TIMEOUT;

        for (int attempt = 0; attempt < 10 && drain_err == ESP_ERR_TIMEOUT; attempt++) {
            claw_core_response_t drained = {0};

            drain_err = claw_agent_mgr_receive_root_for(receipt.run_id, &drained, 2000);
            if (drain_err == ESP_OK) {
                /* The drained response is the only proof of what the attempt
                 * dispatched before the timeout. */
                record_core_outcome(exec, &drained);
                exec->iterations += drained.iterations;
                exec->tool_calls += drained.tool_calls;
                exec->prompt_tokens += drained.prompt_tokens;
                exec->completion_tokens += drained.completion_tokens;
                exec->usage_estimated = exec->usage_estimated || drained.usage_estimated;
            }
            claw_core_response_free(&drained);
        }
        if (drain_err != ESP_OK) {
            exec->state = CLAW_AUTOMATION_STATE_FAILED;
            snprintf(exec->error, sizeof(exec->error), "agent request did not drain: %s",
                     esp_err_to_name(drain_err));
            automation_lock();
            s_run.slot_blocked = true;
            automation_unlock();
            goto done;
        }
        request_confirmed = true;
        exec->state = CLAW_AUTOMATION_STATE_TIMEOUT;
        strlcpy(exec->error, "execution timeout", sizeof(exec->error));
        goto done;
    }
    request_confirmed = err == ESP_OK;
    if (err != ESP_OK) {
        exec->state = CLAW_AUTOMATION_STATE_FAILED;
        snprintf(exec->error, sizeof(exec->error), "receive: %s", esp_err_to_name(err));
        if (err != ESP_ERR_TIMEOUT) {
            /* A non-response error does not prove the request finished. */
            automation_lock();
            s_run.slot_blocked = true;
            automation_unlock();
        }
        goto done;
    }
    record_core_outcome(exec, &response);
    exec->iterations += response.iterations;
    exec->tool_calls += response.tool_calls;
    exec->prompt_tokens += response.prompt_tokens;
    exec->completion_tokens += response.completion_tokens;
    exec->usage_estimated = exec->usage_estimated || response.usage_estimated;
    if (response.status == CLAW_CORE_RESPONSE_STATUS_OK && response.text &&
            !response.incomplete) {
        *out_result = response.text;
        response.text = NULL;
        if (claw_automation_attempt_outcome_may_succeed(exec->outcome)) {
            exec->state = CLAW_AUTOMATION_STATE_SUCCESS;
        } else {
            /* The final text exists, but replaying this run or the next run in
             * this session could repeat an external effect: do not store a
             * clean success. Keep the result and accounting explicit. */
            exec->state = CLAW_AUTOMATION_STATE_FAILED;
            if (exec->outcome == CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNCERTAIN) {
                snprintf(exec->error, sizeof(exec->error),
                         "agent completed with uncertain tool effects "
                         "(%" PRIu32 " dispatched capability call(s)); "
                         "not replayed automatically",
                         exec->core_outcome.tool_calls_dispatched);
            } else if (exec->outcome == CLAW_AUTOMATION_ATTEMPT_EFFECTS_UNSAVED) {
                snprintf(exec->error, sizeof(exec->error),
                         "agent completed after %" PRIu32 " dispatched capability "
                         "call(s) but its context was not fully persisted",
                         exec->core_outcome.tool_calls_dispatched);
            } else {
                strlcpy(exec->error,
                        "agent completed without confirmed side-effect accounting",
                        sizeof(exec->error));
            }
            ESP_LOGW(TAG, "execution %s is not a clean success: %s",
                     exec->id, exec->error);
        }
    } else {
        exec->state = CLAW_AUTOMATION_STATE_FAILED;
        if (response.incomplete) {
            /* Keep useful partial text, but never publish a successful
             * automation completion or advance its success baseline. */
            strlcpy(exec->error, "agent output was incomplete; task not completed",
                    sizeof(exec->error));
            if (response.text) {
                *out_result = response.text;
                response.text = NULL;
            }
        } else {
            strlcpy(exec->error, response.error_message ? response.error_message :
                    "agent run failed", sizeof(exec->error));
        }
    }

done:
    automation_lock();
    if (s_run.cancel_requested) {
        exec->state = CLAW_AUTOMATION_STATE_CANCELLED;
        strlcpy(exec->error, "cancelled", sizeof(exec->error));
    }
    if (request_confirmed) {
        s_run.active_request_id = 0;
        s_run.cancel_requested = false;
    }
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
    if (!structured && def->type == CLAW_AUTOMATION_TYPE_AGENT_TASK &&
            def->policy == CLAW_AUTOMATION_POLICY_ON_CHANGE) {
        /* An unstructured answer is not evidence of a meaningful change. */
        changed = false;
    }
    if (!exec->summary[0] && result && result[0]) {
        strlcpy(exec->summary, result, sizeof(exec->summary));
    }
    if (!exec->summary[0] && exec->error[0]) {
        strlcpy(exec->summary, exec->error, sizeof(exec->summary));
    }

    int threshold_state = -1;

    /* Deterministic monitoring uses the configured comparison, not wording;
     * without a threshold it compares normalized result hashes. A threshold is
     * notified only when the crossing state changes, not on every run above it. */
    if (def->type == CLAW_AUTOMATION_TYPE_MONITORING) {
        bool threshold_changed = true;

        if (compare_threshold(def, structured, &threshold_changed)) {
            threshold_state = threshold_changed ? 1 : 0;
            cJSON *previous = baseline ? cJSON_GetObjectItem(baseline, "above") : NULL;

            if (cJSON_IsBool(previous)) {
                changed = cJSON_IsTrue(previous) != (threshold_state != 0);
            } else {
                changed = true;
            }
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

    /* The result is persisted before any external effect, then the delivery
     * journal is advanced and settled. Execution success never depends on the
     * delivery outcome. */
    claw_automation_delivery_state_t delivery_state =
        CLAW_AUTOMATION_DELIVERY_STATE_NONE;
    esp_err_t save_err;

    if (!persist_delivery_result(def, exec, result, notify, &delivery_state)) {
        cJSON_Delete(structured);
        cJSON_Delete(baseline);
        return;
    }

    /* Record the compact last-execution snapshot before the final history
     * write: a client that observes the terminal history state must never see
     * a stale `last_execution` in the list response. */
    (void)claw_automation_store_record_last_execution(exec);
    save_err = claw_automation_store_write_execution(exec, result);
    if (save_err != ESP_OK) {
        ESP_LOGE(TAG, "execution %s delivery status save failed: %s",
                 exec->id, esp_err_to_name(save_err));
    }
    (void)automation_storage_available();
    if ((exec->state == CLAW_AUTOMATION_STATE_SUCCESS ||
            exec->state == CLAW_AUTOMATION_STATE_NO_CHANGES) &&
            claw_automation_delivery_baseline_allowed(delivery_state, notify)) {
        (void)update_baseline(def, exec, result, threshold_state);
    } else if ((exec->state == CLAW_AUTOMATION_STATE_SUCCESS ||
                exec->state == CLAW_AUTOMATION_STATE_NO_CHANGES) &&
               claw_automation_delivery_state_missed(delivery_state)) {
        /* Keep the last confirmed baseline so the next run can surface the
         * missed change again, without replaying this Agent execution. */
        ESP_LOGW(TAG, "execution %s delivery %s; comparison baseline retained",
                 exec->id, claw_automation_delivery_state_name(delivery_state));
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
    exec.started_ms = automation_wall_ms();
    int64_t started_mono = automation_monotonic_ms();
    exec.state = CLAW_AUTOMATION_STATE_RUNNING;

    esp_err_t err;
    /* Hold the mutation lock across the definition+instruction read. A
     * concurrent update/enable/pause/delete then either completes before this
     * snapshot or waits for it; the execution never observes a definition and
     * instruction from different revisions, nor a link state that a still
     * running mutation is about to roll back. */
    automation_lock();
    err = claw_automation_store_load_def(item->automation_id, &def, &instruction);
    automation_unlock();

    if (err != ESP_OK) {
        exec.state = CLAW_AUTOMATION_STATE_SKIPPED;
        strlcpy(exec.error, "automation definition missing", sizeof(exec.error));
        exec.finished_ms = automation_wall_ms();
        exec.duration_ms = (uint32_t)(automation_monotonic_ms() - started_mono);
        (void)claw_automation_store_write_execution(&exec, NULL);
        (void)claw_automation_store_record_last_execution(&exec);
        automation_lock();
        s_run.active_exec_id[0] = '\0';
        s_run.active_automation_id[0] = '\0';
        automation_unlock();
        free(instruction);
        return;
    }
    strlcpy(exec.automation_name, def.name, sizeof(exec.automation_name));
    int64_t deadline_mono = started_mono +
                            (def.timeout_ms ? def.timeout_ms :
                             CLAW_AUTOMATION_DEFAULT_TIMEOUT_MS);
    if (!item->manual && (!def.enabled || def.paused)) {
        exec.state = CLAW_AUTOMATION_STATE_SKIPPED;
        strlcpy(exec.error, "automation is disabled or paused", sizeof(exec.error));
        exec.finished_ms = automation_wall_ms();
        exec.duration_ms = (uint32_t)(automation_monotonic_ms() - started_mono);
        (void)claw_automation_store_write_execution(&exec, NULL);
        (void)claw_automation_store_record_last_execution(&exec);
        automation_lock();
        s_run.active_exec_id[0] = '\0';
        s_run.active_automation_id[0] = '\0';
        automation_unlock();
        free(instruction);
        return;
    }

    ESP_LOGI(TAG, "execution %s start automation=%s type=%d", exec.id, def.id, (int)def.type);
    (void)claw_automation_store_write_running(&exec);
    bool ready = wait_for_interactive();
    automation_lock();
    bool cancelled = s_run.cancel_requested;
    automation_unlock();
    if (!ready || cancelled) {
        exec.state = CLAW_AUTOMATION_STATE_CANCELLED;
        strlcpy(exec.error, "cancelled before start", sizeof(exec.error));
        exec.finished_ms = automation_wall_ms();
        exec.duration_ms = (uint32_t)(automation_monotonic_ms() - started_mono);
        (void)claw_automation_store_write_execution(&exec, NULL);
        automation_lock();
        s_run.cancel_requested = false;
        s_run.active_exec_id[0] = '\0';
        s_run.active_automation_id[0] = '\0';
        automation_unlock();
        free(instruction);
        return;
    }

    uint32_t attempt = 0;

    for (;;) {
        automation_lock();
        bool cancelled_now = s_run.cancel_requested;
        automation_unlock();
        if (cancelled_now) {
            exec.state = CLAW_AUTOMATION_STATE_CANCELLED;
            strlcpy(exec.error, "cancelled", sizeof(exec.error));
            break;
        }
        free(result);
        result = NULL;
        exec.state = CLAW_AUTOMATION_STATE_RUNNING;
        exec.error[0] = '\0';
        switch (def.type) {
        case CLAW_AUTOMATION_TYPE_REMINDER:
            run_reminder(&def, instruction, &exec, &result);
            break;
        case CLAW_AUTOMATION_TYPE_AGENT_TASK: {
            int64_t remaining_ms = deadline_mono - automation_monotonic_ms();
            uint32_t remaining_budget = 0;

            if (def.token_budget > 0) {
                uint32_t used = exec.prompt_tokens + exec.completion_tokens;

                remaining_budget = used < def.token_budget ? def.token_budget - used : 0;
            }
            uint32_t remaining_iterations = 0;
            uint32_t remaining_tools = 0;

            if (def.max_iterations > 0) {
                if (exec.iterations >= def.max_iterations) {
                    exec.state = CLAW_AUTOMATION_STATE_FAILED;
                    strlcpy(exec.error, "execution iteration limit reached",
                            sizeof(exec.error));
                    break;
                }
                remaining_iterations = def.max_iterations - exec.iterations;
            }
            if (def.max_tool_calls > 0) {
                if (exec.tool_calls >= def.max_tool_calls) {
                    exec.state = CLAW_AUTOMATION_STATE_FAILED;
                    strlcpy(exec.error, "execution tool call limit reached",
                            sizeof(exec.error));
                    break;
                }
                remaining_tools = def.max_tool_calls - exec.tool_calls;
            }
            if (remaining_ms <= 0 || (def.token_budget > 0 && remaining_budget == 0)) {
                exec.state = CLAW_AUTOMATION_STATE_TIMEOUT;
                strlcpy(exec.error, "execution deadline or token budget exhausted",
                        sizeof(exec.error));
                break;
            }
            run_agent(&def, instruction, &exec, &result,
                      (uint32_t)remaining_ms, remaining_budget,
                      remaining_iterations, remaining_tools);
            break;
        }
        case CLAW_AUTOMATION_TYPE_MONITORING:
        case CLAW_AUTOMATION_TYPE_CAPABILITY_TASK:
        default:
            run_capability(&def, &exec, &result);
            break;
        }
        bool transient = exec.state == CLAW_AUTOMATION_STATE_TIMEOUT ||
                         strstr(exec.error, "timeout") != NULL ||
                         strstr(exec.error, "transport") != NULL;
        /* CORE-02: a retry replays the whole Agent run, so it is allowed only
         * when the previous attempt is proven pre-dispatch. Retry count,
         * transient classification and cancellation stay in the predicate;
         * deadline/token budget are checked at the top of the next iteration.
         * Because a retry requires zero dispatch, the last attempt's accounting
         * is also the whole execution's accounting. */
        claw_automation_retry_state_t retry_state = {
            .agent_task = def.type == CLAW_AUTOMATION_TYPE_AGENT_TASK,
            .transient = transient,
            .cancelled = exec.state == CLAW_AUTOMATION_STATE_CANCELLED,
            .attempts_done = attempt,
            .max_retries = def.retries,
            .core = exec.core_outcome,
        };
        claw_automation_retry_decision_t retry_decision =
            claw_automation_retry_decide(&retry_state);

        if (retry_decision != CLAW_AUTOMATION_RETRY_ALLOWED) {
            if (retry_decision == CLAW_AUTOMATION_RETRY_DENIED_DISPATCHED ||
                    retry_decision == CLAW_AUTOMATION_RETRY_DENIED_EFFECTS_UNCERTAIN ||
                    retry_decision == CLAW_AUTOMATION_RETRY_DENIED_OUTCOME_UNKNOWN) {
                ESP_LOGW(TAG,
                         "not retrying automation %s: %s "
                         "(dispatched=%" PRIu32 ", effects_uncertain=%d, "
                         "response_received=%d)",
                         def.id, claw_automation_retry_decision_name(retry_decision),
                         exec.core_outcome.tool_calls_dispatched,
                         (int)exec.core_outcome.tool_effects_uncertain,
                         (int)exec.core_outcome.response_received);
            }
            break;
        }
        attempt++;
        ESP_LOGW(TAG, "retrying automation %s after transient failure (%u/%u)",
                 def.id, (unsigned)attempt, (unsigned)def.retries);
        vTaskDelay(pdMS_TO_TICKS(1000));
        automation_lock();
        bool cancel_after_backoff = s_run.cancel_requested;
        automation_unlock();
        if (cancel_after_backoff) {
            exec.state = CLAW_AUTOMATION_STATE_CANCELLED;
            strlcpy(exec.error, "cancelled during retry backoff", sizeof(exec.error));
            break;
        }
    }

    exec.finished_ms = automation_wall_ms();
    exec.duration_ms = (uint32_t)(automation_monotonic_ms() - started_mono);
    ESP_LOGI(TAG, "execution %s executing done, finishing", exec.id);
    finish_execution(&def, instruction, &exec, result);
    ESP_LOGI(TAG, "execution %s persisted state=%s", exec.id,
             claw_automation_state_name(exec.state));

    automation_lock();
    if (!s_run.slot_blocked) {
        s_run.active_exec_id[0] = '\0';
        s_run.active_automation_id[0] = '\0';
    }
    automation_unlock();
    free(result);
    free(instruction);
    ESP_LOGI(TAG, "execution %s finished: %s", exec.id,
             claw_automation_state_name(exec.state));
}

static bool automation_service_blocked_request(void)
{
    uint32_t request_id;
    char exec_id[CLAW_AUTOMATION_EXEC_ID_LEN];

    automation_lock();
    request_id = s_run.active_request_id;
    strlcpy(exec_id, s_run.active_exec_id, sizeof(exec_id));
    automation_unlock();
    if (request_id == 0) {
        automation_lock();
        s_run.active_exec_id[0] = '\0';
        s_run.active_automation_id[0] = '\0';
        s_run.slot_blocked = false;
        s_run.cancel_requested = false;
        automation_unlock();
        return true;
    }
    claw_core_response_t response = {0};
    esp_err_t err = claw_agent_mgr_receive_root_for(request_id, &response, 1000);

    if (err == ESP_OK) {
        if (exec_id[0]) {
            esp_err_t patch = claw_automation_store_add_execution_metrics(
                                  exec_id, response.iterations, response.tool_calls,
                                  response.prompt_tokens, response.completion_tokens,
                                  response.usage_estimated);

            if (patch != ESP_OK) {
                ESP_LOGW(TAG, "could not record drained metrics for %s: %s",
                         exec_id, esp_err_to_name(patch));
            }
        }
        claw_core_response_free(&response);
        automation_lock();
        s_run.active_request_id = 0;
        s_run.active_exec_id[0] = '\0';
        s_run.active_automation_id[0] = '\0';
        s_run.slot_blocked = false;
        s_run.cancel_requested = false;
        automation_unlock();
        return true;
    }
    /* Only a real response confirms completion. Do not free the slot on an
     * arbitrary receive error or on timeout. */
    if (err != ESP_ERR_TIMEOUT) {
        ESP_LOGW(TAG, "blocked request %" PRIu32 " receive error: %s",
                 request_id, esp_err_to_name(err));
    }
    return false;
}

static void automation_worker(void *arg)
{
    (void)arg;

    for (;;) {
        automation_queue_item_t item;

        automation_flush_scheduler_notes();
        if (s_run.slot_blocked) {
            /* Wait for the exact request that could not be drained before
             * accepting anything else from the queue. */
            if (!automation_service_blocked_request()) {
                vTaskDelay(pdMS_TO_TICKS(200));
            }
            continue;
        }
        if (xSemaphoreTake(s_run.wake, pdMS_TO_TICKS(1000)) != pdTRUE) {
            automation_reconcile_transactions();
            if (!s_run.misfire_checked && esp_timer_get_time() > 8000000LL) {
                automation_handle_misfire();
            }
            continue;
        }
        while (!s_run.slot_blocked && queue_pop(&item)) {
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

/* ---- AUTO-02 coordinated mutation hooks -------------------------------- */

static esp_err_t automation_mutation_begin_txn(void *ctx,
                                               const claw_automation_def_t *def,
                                               const char *instruction)
{
    (void)ctx;
    cJSON *txn_def = claw_automation_def_to_json(def);
    esp_err_t err = txn_def ?
                    claw_automation_store_begin_txn(def->id, txn_def, instruction) :
                    ESP_ERR_NO_MEM;

    cJSON_Delete(txn_def);
    return err;
}

static esp_err_t automation_mutation_commit_txn(void *ctx, const char *id)
{
    (void)ctx;
    return claw_automation_store_commit_txn(id);
}

static esp_err_t automation_mutation_save_def(void *ctx,
                                              const claw_automation_def_t *def,
                                              const char *instruction)
{
    (void)ctx;
    return claw_automation_store_save_def(def, instruction);
}

static esp_err_t automation_mutation_delete_def(void *ctx, const char *id)
{
    (void)ctx;
    return claw_automation_store_delete_def(id);
}

static esp_err_t automation_mutation_sync_scheduler(void *ctx,
                                                    const claw_automation_def_t *def)
{
    (void)ctx;
    return claw_automation_sync_scheduler(def);
}

static esp_err_t automation_mutation_remove_scheduler(void *ctx, const char *id)
{
    (void)ctx;
    esp_err_t err = claw_automation_remove_scheduler(id);

    /* Already absent is the requested outcome; any other failure leaves the
     * definition in place so the API never claims a half-applied delete. */
    return err == ESP_ERR_NOT_FOUND ? ESP_OK : err;
}

static const claw_automation_mutation_ops_t s_automation_mutation_ops = {
    .ctx = NULL,
    .begin_txn = automation_mutation_begin_txn,
    .commit_txn = automation_mutation_commit_txn,
    .save_def = automation_mutation_save_def,
    .delete_def = automation_mutation_delete_def,
    .sync_scheduler = automation_mutation_sync_scheduler,
    .remove_scheduler = automation_mutation_remove_scheduler,
};

static esp_err_t automation_apply_mutation(claw_automation_mutation_t mutation,
                                           const char *id,
                                           const claw_automation_def_t *previous,
                                           const char *previous_instruction,
                                           const claw_automation_def_t *target,
                                           const char *instruction)
{
    claw_automation_mutation_report_t report = {0};
    esp_err_t err = claw_automation_link_mutate(&s_automation_mutation_ops, NULL,
                                                mutation, id,
                                                previous, previous_instruction,
                                                target, instruction, &report);

    if (report.journal_open) {
        /* Boot reconciliation must retry the journal, never guess the state. */
        automation_mark_txn_dirty();
    }
    if (report.rollback_failed) {
        ESP_LOGE(TAG, "mutation %d for %s could not restore the previous state; "
                 "journal retained for boot reconciliation", (int)mutation, id);
    }
    if (err != ESP_OK) {
        /* A failed mutation may have written the definition before the
         * scheduler refused the change. Schedule the complete link scan so the
         * pair is repaired or reported; the API still returns the error. */
        automation_mark_txn_dirty();
    }
    return err;
}

static bool automation_storage_available(void)
{
    uint64_t total = 0;
    uint64_t free_bytes = 0;

    if (claw_paths_get_space(CLAW_PATH_DATA, &total, &free_bytes) != ESP_OK) {
        return true; /* Do not block when the provider is unavailable. */
    }
    if (free_bytes < 256 * 1024) {
        ESP_LOGW(TAG, "automation storage is low (free=%u of %u); applying retention",
                 (unsigned int)free_bytes, (unsigned int)total);
        (void)claw_automation_store_prune_limit(128 * 1024);
        (void)claw_automation_store_prune_drafts(4, (int64_t)time(NULL) * 1000);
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
    automation_lock();
    claw_automation_def_t *copy = calloc(1, sizeof(*copy));
    claw_automation_def_t *existing = calloc(1, sizeof(*existing));

    if (!copy || !existing) {
        free(copy);
        free(existing);
        automation_unlock();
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
        automation_unlock();
        return err_code;
    }
    if (load_or_default(copy->id, existing) == ESP_OK) {
        free(copy);
        free(existing);
        automation_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    free(existing);
    err_code = automation_apply_mutation(CLAW_AUTOMATION_MUTATION_CREATE,
                                         copy->id, NULL, NULL,
                                         copy, instruction ? instruction : "");
    if (err_code == ESP_OK) {
        strlcpy(out_id, copy->id, out_id_size);
    }
    free(copy);
    automation_unlock();
    return err_code;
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
    automation_lock();
    claw_automation_def_t *current = calloc(1, sizeof(*current));
    claw_automation_def_t *copy = calloc(1, sizeof(*copy));

    if (!current || !copy) {
        free(current);
        free(copy);
        automation_unlock();
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err_code = claw_automation_store_load_def(id, current, &current_instruction);

    if (err_code != ESP_OK) {
        free(current_instruction);
        free(current);
        free(copy);
        automation_unlock();
        return err_code;
    }
    if (!claw_automation_link_revision_matches(current->revision,
                                               expected_revision)) {
        free(current_instruction);
        free(current);
        free(copy);
        automation_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    *copy = *def;
    strlcpy(copy->id, id, sizeof(copy->id));
    copy->revision = current->revision + 1;
    claw_automation_def_t old = *current;

    free(current);
    err_code = claw_automation_validate_def(copy, instruction, err, sizeof(err));
    if (err_code != ESP_OK) {
        ESP_LOGW(TAG, "update rejected: %s", err);
        free(current_instruction);
        free(copy);
        automation_unlock();
        return err_code;
    }
    err_code = automation_apply_mutation(CLAW_AUTOMATION_MUTATION_UPDATE,
                                         id, &old,
                                         current_instruction ? current_instruction : "",
                                         copy, instruction ? instruction : "");
    free(current_instruction);
    free(copy);
    automation_unlock();
    return err_code;
}

esp_err_t claw_automation_remove(const char *id)
{
    if (!id || !id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    automation_lock();
    /* Ordering inside the coordinator: scheduler entry -> journal ->
     * definition. A failure is reported and never leaves a "successful"
     * delete with a ghost schedule behind. */
    esp_err_t err = automation_apply_mutation(CLAW_AUTOMATION_MUTATION_DELETE,
                                              id, NULL, NULL, NULL, NULL);

    automation_mark_txn_dirty();
    automation_unlock();
    return err;
}

static esp_err_t automation_set_flag(const char *id,
                                     claw_automation_mutation_t mutation,
                                     bool change_enabled,
                                     bool enabled,
                                     bool change_paused,
                                     bool paused)
{
    if (!id || !id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    automation_lock();
    claw_automation_def_t def;
    char *instruction = NULL;
    esp_err_t err = claw_automation_store_load_def(id, &def, &instruction);

    if (err != ESP_OK) {
        free(instruction);
        automation_unlock();
        return err;
    }
    claw_automation_def_t old = def;

    if (change_enabled) {
        def.enabled = enabled;
    }
    if (change_paused) {
        def.paused = paused;
    }
    def.revision++;
    err = automation_apply_mutation(mutation, id, &old,
                                    instruction ? instruction : "",
                                    &def, instruction ? instruction : "");
    free(instruction);
    automation_unlock();
    return err;
}

esp_err_t claw_automation_set_enabled(const char *id, bool enabled)
{
    return automation_set_flag(id,
                               enabled ? CLAW_AUTOMATION_MUTATION_ENABLE :
                                         CLAW_AUTOMATION_MUTATION_DISABLE,
                               true, enabled, false, false);
}

esp_err_t claw_automation_pause(const char *id)
{
    return automation_set_flag(id, CLAW_AUTOMATION_MUTATION_PAUSE,
                               false, true, true, true);
}

esp_err_t claw_automation_resume(const char *id)
{
    return automation_set_flag(id, CLAW_AUTOMATION_MUTATION_RESUME,
                               true, true, true, false);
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
    if (!s_run.misfire_checked) {
        automation_handle_misfire();
    }
    automation_lock();
    if (load_or_default(automation_id, &def) != ESP_OK) {
        automation_unlock();
        /* Fail closed and make the scheduler acceptance record show that the
         * event was not executed (orphan/removed definition). */
        automation_note_scheduler_dispatch(event_id, ESP_ERR_NOT_FOUND);
        return ESP_ERR_NOT_FOUND;
    }
    claw_automation_link_state_t link_state = claw_automation_link_state_for(&def);
    bool duplicate = queue_has_automation_locked(automation_id);
    claw_automation_link_dispatch_decision_t decision =
        claw_automation_link_dispatch_decide(true, def.enabled, def.paused, false,
                                             link_state, duplicate);

    if (decision != CLAW_AUTOMATION_LINK_DISPATCH_QUEUE) {
        automation_unlock();
        ESP_LOGW(TAG,
                 "dispatch rejected for %s: link=%s enabled=%d paused=%d duplicate=%d",
                 automation_id, claw_automation_link_state_name(link_state),
                 (int)def.enabled, (int)def.paused, (int)duplicate);
        automation_note_scheduler_dispatch(event_id, ESP_ERR_INVALID_STATE);
        return ESP_ERR_INVALID_STATE;
    }
    /* Interval catch-up fallback: the scheduler may skip past slots while the
     * clock is being restored, so compare the last successful run directly. */
    if (def.misfire == CLAW_AUTOMATION_MISFIRE_RUN_ONCE &&
            def.schedule_kind == CLAW_AUTOMATION_SCHEDULE_INTERVAL &&
            def.interval_ms > 0) {
        cJSON *state = NULL;

        (void)claw_automation_store_load_state(automation_id, &state);
        cJSON *last = state ? cJSON_GetObjectItem(state, "last_run_ms") : NULL;
        cJSON *marker = state ? cJSON_GetObjectItem(state, "misfire_marker") : NULL;
        int64_t last_ms = cJSON_IsNumber(last) ? (int64_t)last->valuedouble : 0;
        int64_t marker_ms = cJSON_IsNumber(marker) ? (int64_t)marker->valuedouble : -1;
        int64_t now = automation_wall_ms();

        cJSON_Delete(state);
        if (last_ms > 0 && last_ms != marker_ms &&
                now > last_ms + (int64_t)def.interval_ms * 2) {
            automation_queue_item_t run = {0};

            strlcpy(run.automation_id, automation_id, sizeof(run.automation_id));
            run.scheduled_ms = now;
            strlcpy(run.event_id, "misfire-interval", sizeof(run.event_id));
            make_exec_id(run.exec_id, sizeof(run.exec_id));
            esp_err_t run_err = queue_reserve_durable(&run, &def);

            if (run_err == ESP_OK) {
                cJSON *st = NULL;

                if (claw_automation_store_load_state(automation_id, &st) != ESP_OK ||
                        !cJSON_IsObject(st)) {
                    cJSON_Delete(st);
                    st = cJSON_CreateObject();
                }
                if (st) {
                    cJSON_DeleteItemFromObjectCaseSensitive(st, "misfire_marker");
                    cJSON_AddNumberToObject(st, "misfire_marker", (double)last_ms);
                    (void)claw_automation_store_save_state(automation_id, st);
                    cJSON_Delete(st);
                }
                ESP_LOGW(TAG, "interval misfire catch-up queued for %s", automation_id);
                automation_unlock();
                automation_note_scheduler_dispatch(event_id, ESP_OK);
                return ESP_OK;
            }
        }
    }
    strlcpy(item.automation_id, automation_id, sizeof(item.automation_id));
    strlcpy(item.event_id, event_id ? event_id : "", sizeof(item.event_id));
    item.scheduled_ms = automation_wall_ms();
    make_exec_id(item.exec_id, sizeof(item.exec_id));
    esp_err_t err = queue_reserve_durable(&item, &def);

    automation_unlock();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "execution not accepted (queued/running or not durable): %s",
                 automation_id);
        automation_note_scheduler_dispatch(event_id, err);
        return err;
    }
    automation_note_scheduler_dispatch(event_id, ESP_OK);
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
    item.scheduled_ms = automation_wall_ms();
    item.manual = true;
    make_exec_id(item.exec_id, sizeof(item.exec_id));
    /* Run Now is also acknowledged only after the queued execution record is
     * durable; a reboot then reports it interrupted rather than losing it. */
    esp_err_t err = queue_reserve_durable(&item, &def);

    if (err != ESP_OK) {
        return err;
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
    automation_lock();
    char cancelled_automation[CLAW_AUTOMATION_ID_LEN] = {0};

    for (size_t i = 0; i < s_run.count; i++) {
        size_t index = (s_run.head + i) % CLAW_AUTOMATION_QUEUE_LEN;

        if (strcmp(s_run.queue[index].exec_id, exec_id) == 0) {
            strlcpy(cancelled_automation, s_run.queue[index].automation_id,
                    sizeof(cancelled_automation));
            break;
        }
    }
    automation_unlock();
    if (queue_remove(exec_id)) {
        claw_automation_execution_t exec = {0};

        strlcpy(exec.id, exec_id, sizeof(exec.id));
        strlcpy(exec.automation_id, cancelled_automation, sizeof(exec.automation_id));
        exec.state = CLAW_AUTOMATION_STATE_CANCELLED;
        exec.started_ms = automation_wall_ms();
        exec.finished_ms = exec.started_ms;
        exec.duration_ms = 0;
        if (cancelled_automation[0]) {
            claw_automation_def_t def;

            if (load_or_default(cancelled_automation, &def) == ESP_OK) {
                strlcpy(exec.automation_name, def.name, sizeof(exec.automation_name));
            }
        }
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

/* Load a draft and prove that the stored approval digest belongs to the exact
 * normalized definition, instruction and owner. Caller holds automation_lock.
 * The returned instruction points into *out_root and remains valid until the
 * caller releases it. */
static esp_err_t draft_load_verified(const char *draft_id,
                                     const char *owner,
                                     cJSON **out_root,
                                     cJSON **out_def,
                                     const char **out_instruction,
                                     char *out_approval,
                                     size_t out_approval_size)
{
    char *json = NULL;
    esp_err_t err;

    *out_root = NULL;
    *out_def = NULL;
    *out_instruction = NULL;
    if (out_approval && out_approval_size > 0) {
        out_approval[0] = '\0';
    }
    err = claw_automation_store_load_draft(draft_id, &json);
    if (err != ESP_OK) {
        return err;
    }
    cJSON *root = cJSON_Parse(json);

    free(json);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_RESPONSE;
    }
    const char *stored_owner = cJSON_GetStringValue(
                                   cJSON_GetObjectItem(root, "owner"));
    cJSON *def_json = cJSON_GetObjectItem(root, "def");
    const char *instruction = cJSON_GetStringValue(
                                  cJSON_GetObjectItem(root, "instruction"));
    const char *stored_approval = cJSON_GetStringValue(
                                      cJSON_GetObjectItem(root, "approval"));

    if (!stored_owner || !stored_owner[0] || !owner || !owner[0] ||
            strcmp(stored_owner, owner) != 0 || !cJSON_IsObject(def_json) ||
            !stored_approval ||
            strlen(stored_approval) != CLAW_AUTOMATION_DRAFT_APPROVAL_LEN - 1) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_STATE;
    }
    if (!instruction) {
        instruction = "";
    }
    if (strnlen(instruction, CLAW_AUTOMATION_INSTRUCTION_MAX + 1) >
            CLAW_AUTOMATION_INSTRUCTION_MAX) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_SIZE;
    }
    char *canonical = cJSON_PrintUnformatted(def_json);

    if (!canonical) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    char computed[CLAW_AUTOMATION_DRAFT_APPROVAL_LEN];

    claw_automation_draft_approval(canonical, instruction, stored_owner,
                                   computed, sizeof(computed));
    free(canonical);
    if (strcmp(stored_approval, computed) != 0) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_STATE;
    }
    if (out_approval && out_approval_size > 0) {
        strlcpy(out_approval, stored_approval, out_approval_size);
    }
    *out_root = root;
    *out_def = def_json;
    *out_instruction = instruction;
    return ESP_OK;
}

esp_err_t claw_automation_create_draft(const char *draft_json,
                                       const char *instruction,
                                       const char *owner,
                                       char *out_draft_id,
                                       size_t out_draft_id_size,
                                       char *out_summary,
                                       size_t out_summary_size)
{
    if (!draft_json || !out_draft_id || out_draft_id_size < 20 ||
            !owner || !owner[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    if (out_summary && out_summary_size < CLAW_AUTOMATION_DRAFT_PREVIEW_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    out_draft_id[0] = '\0';
    cJSON *root = cJSON_Parse(draft_json);

    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    claw_automation_def_t *def = calloc(1, sizeof(*def));

    if (!def) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = claw_automation_def_from_json(root, def);

    cJSON_Delete(root);
    if (err != ESP_OK) {
        free(def);
        return err;
    }
    def->enabled = false;
    char err_text[160];

    err = claw_automation_validate_def(def, instruction, err_text, sizeof(err_text));
    if (err != ESP_OK) {
        free(def);
        return err;
    }
    if (out_summary && out_summary_size > 0) {
        err = claw_automation_render_draft(def, instruction, 0, out_summary,
                                           out_summary_size, NULL);
        if (err != ESP_OK) {
            free(def);
            return err;
        }
    }
    char draft_id[CLAW_AUTOMATION_DRAFT_LEN];
    cJSON *def_json = claw_automation_def_to_json(def);
    char *rendered = def_json ? cJSON_PrintUnformatted(def_json) : NULL;

    cJSON_Delete(def_json);
    if (!rendered) {
        free(def);
        return ESP_ERR_NO_MEM;
    }
    /* A wall-clock second is not a unique identifier. Serialize draft
     * publication with confirm/discard, and retry only a name collision. */
    automation_lock();
    (void)claw_automation_store_prune_drafts(8, (int64_t)time(NULL) * 1000);
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
        uint32_t high = esp_random();
        uint32_t low = esp_random();
        snprintf(draft_id, sizeof(draft_id), "dr_%08" PRIx32 "%08" PRIx32, high, low);
        err = claw_automation_store_save_draft(draft_id, rendered,
                                               instruction ? instruction : "", owner);
        if (err != ESP_ERR_INVALID_STATE) break;
    }
    automation_unlock();
    free(rendered);
    if (err != ESP_OK) {
        free(def);
        return err;
    }
    if (out_draft_id && out_draft_id_size > 0) {
        strlcpy(out_draft_id, draft_id, out_draft_id_size);
    }
    if (s_automation.draft_ui_fn && owner && owner[0] &&
            strcmp(owner, "web") != 0) {
        esp_err_t ui_err = s_automation.draft_ui_fn(owner, draft_id, out_summary,
                                                    s_automation.draft_ui_user_ctx);

        if (ui_err != ESP_OK) {
            ESP_LOGW(TAG, "draft %s confirmation UI failed: %s", draft_id,
                     esp_err_to_name(ui_err));
        }
    }
    free(def);
    return ESP_OK;
}

esp_err_t claw_automation_draft_page(const char *draft_id,
                                     const char *owner,
                                     size_t instruction_offset,
                                     char *out_text,
                                     size_t out_text_size,
                                     claw_automation_draft_preview_t *out_preview)
{
    if (!draft_id || !draft_id[0] || !out_text || out_text_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (out_preview) {
        memset(out_preview, 0, sizeof(*out_preview));
    }
    automation_lock();
    cJSON *root = NULL;
    cJSON *def_json = NULL;
    const char *instruction = NULL;
    esp_err_t err = draft_load_verified(draft_id, owner, &root, &def_json,
                                        &instruction,
                                        out_preview ? out_preview->approval : NULL,
                                        out_preview ? sizeof(out_preview->approval) : 0);

    if (err != ESP_OK) {
        automation_unlock();
        return err;
    }
    cJSON *expires = cJSON_GetObjectItem(root, "expires_ms");

    if (!cJSON_IsNumber(expires)) {
        cJSON_Delete(root);
        automation_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    if ((int64_t)expires->valuedouble < (int64_t)time(NULL) * 1000) {
        cJSON_Delete(root);
        esp_err_t cleanup = claw_automation_store_delete_draft(draft_id);

        if (cleanup != ESP_OK) {
            ESP_LOGW(TAG, "could not remove expired draft %s: %s", draft_id,
                     esp_err_to_name(cleanup));
        }
        automation_unlock();
        return ESP_ERR_TIMEOUT;
    }
    claw_automation_def_t *def = calloc(1, sizeof(*def));

    if (!def) {
        cJSON_Delete(root);
        automation_unlock();
        return ESP_ERR_NO_MEM;
    }
    err = claw_automation_def_from_json(def_json, def);
    if (err == ESP_OK) {
        err = claw_automation_render_draft(def, instruction, instruction_offset,
                                           out_text, out_text_size, out_preview);
    }
    free(def);
    cJSON_Delete(root);
    automation_unlock();
    return err;
}

esp_err_t claw_automation_confirm_draft_bound(const char *draft_id,
                                              const char *owner,
                                              const char *approval,
                                              char *out_id,
                                              size_t out_id_size)
{
    if (!draft_id || !draft_id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    automation_lock();
    cJSON *root = NULL;
    cJSON *def_json = NULL;
    const char *instruction = NULL;
    char stored_approval[CLAW_AUTOMATION_DRAFT_APPROVAL_LEN];
    esp_err_t err = draft_load_verified(draft_id, owner, &root, &def_json,
                                        &instruction, stored_approval,
                                        sizeof(stored_approval));

    if (err != ESP_OK) {
        automation_unlock();
        return err;
    }
    cJSON *expires = cJSON_GetObjectItem(root, "expires_ms");

    if (!cJSON_IsNumber(expires)) {
        cJSON_Delete(root);
        automation_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    if ((int64_t)expires->valuedouble < (int64_t)time(NULL) * 1000) {
        cJSON_Delete(root);
        esp_err_t cleanup = claw_automation_store_delete_draft(draft_id);

        if (cleanup != ESP_OK) {
            ESP_LOGW(TAG, "could not remove expired draft %s: %s", draft_id,
                     esp_err_to_name(cleanup));
        }
        automation_unlock();
        return ESP_ERR_TIMEOUT;
    }
    if (approval && approval[0] && strcmp(approval, stored_approval) != 0) {
        cJSON_Delete(root);
        automation_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    size_t instruction_len = strnlen(instruction, CLAW_AUTOMATION_INSTRUCTION_MAX + 1);

    if (instruction_len > CLAW_AUTOMATION_INSTRUCTION_MAX) {
        cJSON_Delete(root);
        automation_unlock();
        return ESP_ERR_INVALID_SIZE;
    }
    /* Exact boundary: the saved 16 KiB instruction must be confirmed in full,
     * not silently shortened to 16 KiB - 1 by a strlcpy-sized buffer. */
    char *instruction_buf = calloc(1, CLAW_AUTOMATION_INSTRUCTION_MAX + 1);
    claw_automation_def_t *def = calloc(1, sizeof(*def));

    if (!instruction_buf || !def) {
        free(instruction_buf);
        free(def);
        cJSON_Delete(root);
        automation_unlock();
        return ESP_ERR_NO_MEM;
    }
    if (instruction_len > 0) {
        memcpy(instruction_buf, instruction, instruction_len);
    }
    err = claw_automation_def_from_json(def_json, def);
    cJSON_Delete(root);
    if (err != ESP_OK) {
        free(instruction_buf);
        free(def);
        automation_unlock();
        return err;
    }
    def->enabled = true;
    err = claw_automation_store_claim_draft(draft_id);
    if (err != ESP_OK) {
        free(instruction_buf);
        free(def);
        automation_unlock();
        return ESP_ERR_INVALID_STATE; /* already used or concurrent confirm */
    }
    char id[CLAW_AUTOMATION_ID_LEN] = {0};

    err = claw_automation_create(def, instruction_buf, id, sizeof(id));
    free(instruction_buf);
    free(def);
    if (err == ESP_OK) {
        esp_err_t cleanup = claw_automation_store_delete_draft(draft_id);

        if (cleanup != ESP_OK) {
            ESP_LOGW(TAG, "created %s but could not remove draft %s: %s",
                     id, draft_id, esp_err_to_name(cleanup));
        }
        if (out_id && out_id_size > 0) {
            strlcpy(out_id, id, out_id_size);
        }
    } else {
        esp_err_t release = claw_automation_store_release_draft(draft_id);

        if (release != ESP_OK) {
            ESP_LOGW(TAG, "could not release draft %s after create failure: %s",
                     draft_id, esp_err_to_name(release));
        }
    }
    automation_unlock();
    return err;
}

esp_err_t claw_automation_confirm_draft(const char *draft_id,
                                        const char *owner,
                                        char *out_id,
                                        size_t out_id_size)
{
    return claw_automation_confirm_draft_bound(draft_id, owner, NULL,
                                               out_id, out_id_size);
}

esp_err_t claw_automation_discard_draft(const char *draft_id, const char *owner)
{
    if (!draft_id || !draft_id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    automation_lock();
    char *json = NULL;
    esp_err_t err = claw_automation_store_load_draft(draft_id, &json);

    if (err != ESP_OK) {
        automation_unlock();
        return err;
    }
    cJSON *root = cJSON_Parse(json);

    free(json);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        automation_unlock();
        return ESP_ERR_INVALID_RESPONSE;
    }
    const char *stored_owner = cJSON_GetStringValue(cJSON_GetObjectItem(root, "owner"));
    cJSON *expires = cJSON_GetObjectItem(root, "expires_ms");
    bool matches = stored_owner && stored_owner[0] && owner && owner[0] &&
                   strcmp(stored_owner, owner) == 0;
    bool has_expiry = cJSON_IsNumber(expires);
    bool expired = has_expiry &&
                   (int64_t)expires->valuedouble < (int64_t)time(NULL) * 1000;

    cJSON_Delete(root);
    if (!matches) {
        automation_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    if (!has_expiry) {
        /* A draft without an expiry cannot be treated as a normal cancel. */
        automation_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    err = claw_automation_store_delete_draft(draft_id);
    automation_unlock();
    if (err != ESP_OK) {
        return err;
    }
    return expired ? ESP_ERR_TIMEOUT : ESP_OK;
}

esp_err_t claw_automation_get_draft(const char *draft_id, char **out_json)
{
    return claw_automation_store_load_draft(draft_id, out_json);
}

esp_err_t claw_automation_list_drafts_json(const char *owner, char **out_json)
{
    return claw_automation_store_list_drafts_json(owner, out_json);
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

esp_err_t claw_automation_last_execution_json(const char *id, char **out_json)
{
    if (!id || !id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    return claw_automation_store_last_execution_json(id, out_json);
}

esp_err_t claw_automation_runtime_json(char **out_json)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *active = cJSON_CreateObject();
    cJSON *queue = cJSON_CreateArray();

    *out_json = NULL;
    if (!root || !active || !queue) {
        cJSON_Delete(root);
        cJSON_Delete(active);
        cJSON_Delete(queue);
        return ESP_ERR_NO_MEM;
    }
    automation_lock();
    if (s_run.active_exec_id[0]) {
        cJSON_AddStringToObject(active, "automation_id", s_run.active_automation_id);
        cJSON_AddStringToObject(active, "exec_id", s_run.active_exec_id);
        cJSON_AddItemToObject(root, "active", active);
    } else {
        cJSON_Delete(active);
        cJSON_AddNullToObject(root, "active");
    }
    for (size_t i = 0; i < s_run.count; i++) {
        const automation_queue_item_t *item =
            &s_run.queue[(s_run.head + i) % CLAW_AUTOMATION_QUEUE_LEN];
        cJSON *entry = cJSON_CreateObject();

        if (!entry) {
            continue;
        }
        cJSON_AddStringToObject(entry, "automation_id", item->automation_id);
        cJSON_AddStringToObject(entry, "exec_id", item->exec_id);
        cJSON_AddBoolToObject(entry, "manual", item->manual);
        cJSON_AddNumberToObject(entry, "scheduled_ms", (double)item->scheduled_ms);
        cJSON_AddItemToArray(queue, entry);
    }
    cJSON_AddNumberToObject(root, "queue_depth", s_run.count);
    cJSON_AddBoolToObject(root, "slot_blocked", s_run.slot_blocked);
    cJSON_AddNumberToObject(root, "link_checked", s_run.link_checked);
    cJSON_AddNumberToObject(root, "link_repaired", s_run.link_repaired);
    cJSON_AddNumberToObject(root, "link_diverged", s_run.link_diverged);
    cJSON_AddNumberToObject(root, "link_orphans", s_run.link_orphans);
    cJSON_AddNumberToObject(root, "link_unreadable", s_run.link_unreadable);
    if (s_run.link_last_id[0]) {
        cJSON_AddStringToObject(root, "link_last_id", s_run.link_last_id);
    }
    automation_unlock();
    cJSON_AddItemToObject(root, "queue", queue);
    *out_json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return *out_json ? ESP_OK : ESP_ERR_NO_MEM;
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
    s_automation.delivery_ex_fn = NULL;
    s_automation.delivery_user_ctx = user_ctx;
}

void claw_automation_set_delivery_ex_fn(claw_automation_delivery_ex_fn fn,
                                        void *user_ctx)
{
    s_automation.delivery_ex_fn = fn;
    s_automation.delivery_fn = NULL;
    s_automation.delivery_user_ctx = user_ctx;
}

void claw_automation_set_draft_ui_fn(claw_automation_draft_ui_fn fn, void *user_ctx)
{
    s_automation.draft_ui_fn = fn;
    s_automation.draft_ui_user_ctx = user_ctx;
}

static void automation_mark_txn_dirty(void)
{
    s_run.txn_dirty = true;
}

static bool automation_scheduler_matches(const char *id,
                                         const claw_automation_def_t *def)
{
    (void)id;
    return claw_automation_link_state_for(def) == CLAW_AUTOMATION_LINK_OK;
}

static void automation_link_report(const char *id,
                                   claw_automation_link_state_t state,
                                   bool repaired)
{
    if (repaired) {
        s_run.link_repaired++;
        ESP_LOGW(TAG, "repaired scheduler link for %s (%s)",
                 id, claw_automation_link_state_name(state));
        return;
    }
    s_run.link_diverged++;
    strlcpy(s_run.link_last_id, id, sizeof(s_run.link_last_id));
    ESP_LOGW(TAG, "scheduler link for %s is %s; reported, not guessed",
             id, claw_automation_link_state_name(state));
}

typedef struct {
    char (*ids)[CAP_SCHEDULER_ID_LEN];
    size_t count;
    size_t max;
} automation_managed_ids_t;

static esp_err_t automation_collect_managed_visit(const cap_scheduler_snapshot_t *snapshot,
                                                  void *ctx)
{
    automation_managed_ids_t *collect = ctx;

    if (!snapshot || !collect || collect->count >= collect->max) {
        return ESP_OK;
    }
    const char *id = snapshot->item.event_key[0] ? snapshot->item.event_key : NULL;

    if (!id) {
        return ESP_OK; /* cannot prove linkage for an unkeyed entry */
    }
    strlcpy(collect->ids[collect->count], id, CAP_SCHEDULER_ID_LEN);
    collect->count++;
    return ESP_OK;
}

/**
 * Complete AUTO-02 reconciliation: every definition is compared with its
 * managed scheduler entry, and every managed entry is checked for a readable
 * definition. Missing/mismatched entries are repaired through the normal
 * scheduler update path (counters preserved); orphan/unreadable state is only
 * reported because a definition file may be temporarily unreadable.
 *
 * Caller holds the recursive automation mutex. Returns false when a repair
 * failed and the scan should be retried; ambiguity itself does not loop.
 */
static bool automation_reconcile_links_locked(void)
{
    bool retry = false;
    char *json = NULL;
    cJSON *array = NULL;
    cJSON *item = NULL;

    s_run.link_checked = 0;
    s_run.link_repaired = 0;
    s_run.link_diverged = 0;
    s_run.link_orphans = 0;
    s_run.link_unreadable = 0;
    s_run.link_last_id[0] = '\0';

    if (claw_automation_store_list_json(0, CLAW_AUTOMATION_LINK_SCAN_MAX, NULL,
                                        &json) != ESP_OK || !json) {
        s_run.link_unreadable++;
        return false;
    }
    array = cJSON_Parse(json);
    free(json);
    if (!cJSON_IsArray(array)) {
        cJSON_Delete(array);
        return false;
    }
    cJSON_ArrayForEach(item, array) {
        claw_automation_def_t def;
        claw_automation_def_t checked;

        if (claw_automation_def_from_json(item, &def) != ESP_OK || !def.id[0]) {
            s_run.link_unreadable++;
            continue;
        }
        /* Prove the file named by the id really describes this definition;
         * otherwise the scan would repair a link from another task's file. */
        if (claw_automation_store_load_def_checked(def.id, &checked, NULL) != ESP_OK ||
                strcmp(checked.id, def.id) != 0) {
            s_run.link_unreadable++;
            ESP_LOGW(TAG, "cannot verify definition file for %s; link reported, "
                     "not guessed", def.id);
            continue;
        }
        def = checked;
        s_run.link_checked++;
        claw_automation_link_state_t state = claw_automation_link_state_for(&def);
        claw_automation_link_action_t action = claw_automation_link_action_for(state);

        if (action == CLAW_AUTOMATION_LINK_ACTION_NONE) {
            continue;
        }
        if (action == CLAW_AUTOMATION_LINK_ACTION_REPORT) {
            if (state == CLAW_AUTOMATION_LINK_UNREADABLE) {
                s_run.link_unreadable++;
            }
            automation_link_report(def.id, state, false);
            continue;
        }
        esp_err_t err = claw_automation_sync_scheduler(&def);

        if (err != ESP_OK) {
            ESP_LOGE(TAG, "could not reconcile scheduler link for %s (%s): %s",
                     def.id, claw_automation_link_state_name(state),
                     esp_err_to_name(err));
            s_run.link_diverged++;
            strlcpy(s_run.link_last_id, def.id, sizeof(s_run.link_last_id));
            retry = true;
        } else {
            automation_link_report(def.id, state, true);
        }
    }
    cJSON_Delete(array);

    /* Orphan managed entries: a definition file may be missing or unreadable.
     * Never delete, disable or rewrite it automatically; report it. */
    automation_managed_ids_t collect = {
        .ids = calloc(CLAW_AUTOMATION_LINK_SCAN_MAX, CAP_SCHEDULER_ID_LEN),
        .count = 0,
        .max = CLAW_AUTOMATION_LINK_SCAN_MAX,
    };

    if (!collect.ids) {
        return false;
    }
    (void)cap_scheduler_for_each_managed(automation_collect_managed_visit, &collect);
    for (size_t i = 0; i < collect.count; i++) {
        claw_automation_def_t probe;

        esp_err_t err = claw_automation_store_load_def(collect.ids[i], &probe, NULL);

        if (err == ESP_ERR_NOT_FOUND) {
            s_run.link_orphans++;
            strlcpy(s_run.link_last_id, collect.ids[i], sizeof(s_run.link_last_id));
            ESP_LOGW(TAG,
                     "orphan managed scheduler entry auto_%s has no definition; "
                     "left untouched", collect.ids[i]);
        } else if (err != ESP_OK) {
            s_run.link_unreadable++;
            ESP_LOGW(TAG, "cannot prove managed scheduler entry auto_%s: %s",
                     collect.ids[i], esp_err_to_name(err));
        }
    }
    free(collect.ids);
    return !retry;
}

static void automation_reconcile_transactions(void)
{
    char *json = NULL;
    cJSON *array = NULL;
    bool retry = false;
    cJSON *item = NULL;

    /* Hold the same recursive mutex as CRUD for the whole decision and repair:
     * otherwise a concurrent delete/update can change txn_dirty or definitions
     * after the journal snapshot was read, resurrecting stale state. */
    automation_lock();
    if (s_run.txn_checked && !s_run.txn_dirty) {
        automation_unlock();
        return;
    }
    if (claw_automation_store_txn_list_json(&json) != ESP_OK || !json) {
        automation_unlock();
        return;
    }
    array = cJSON_Parse(json);
    free(json);
    if (!cJSON_IsArray(array)) {
        cJSON_Delete(array);
        automation_unlock();
        return;
    }
    cJSON_ArrayForEach(item, array) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(item, "id"));
        cJSON *def_json = cJSON_GetObjectItem(item, "def");
        const char *instruction = cJSON_GetStringValue(
                                      cJSON_GetObjectItem(item, "instruction"));
        const char *error = cJSON_GetStringValue(cJSON_GetObjectItem(item, "error"));
        claw_automation_def_t *def = calloc(1, sizeof(*def));

        if (!def || !id || !id[0] || error || !cJSON_IsObject(def_json) ||
                claw_automation_def_from_json(def_json, def) != ESP_OK) {
            /* Unreadable journals are kept for diagnostics and retried; they are
             * never reported as successfully reconciled. */
            free(def);
            retry = true;
            continue;
        }
        claw_automation_def_t current;
        char *current_instruction = NULL;
        esp_err_t load_err = claw_automation_store_load_def(id, &current,
                                                           &current_instruction);

        if (load_err == ESP_OK && current.revision > def->revision) {
            /* A newer definition already exists: the journal is stale. */
            if (claw_automation_store_commit_txn(id) != ESP_OK) {
                retry = true;
            } else {
                ESP_LOGW(TAG, "discarded stale transaction %s (rev %u < %u)",
                         id, (unsigned)def->revision, (unsigned)current.revision);
            }
            free(current_instruction);
            free(def);
            continue;
        }
        if (load_err == ESP_OK && current.revision == def->revision) {
            cJSON *current_json = claw_automation_def_to_json(&current);
            cJSON *txn_json = claw_automation_def_to_json(def);
            bool same_def = current_json && txn_json &&
                            cJSON_Compare(current_json, txn_json, true);
            bool same_instruction = strcmp(current_instruction ? current_instruction : "",
                                           instruction ? instruction : "") == 0;
            bool same_scheduler = automation_scheduler_matches(id, def);
            esp_err_t err = ESP_OK;

            cJSON_Delete(current_json);
            cJSON_Delete(txn_json);
            if (!same_def || !same_instruction) {
                err = claw_automation_store_save_def(def,
                                                     instruction ? instruction : "");
            }
            if (err == ESP_OK && !same_scheduler) {
                err = claw_automation_sync_scheduler(def);
            }
            if (err == ESP_OK) {
                if (claw_automation_store_commit_txn(id) != ESP_OK) {
                    retry = true;
                } else {
                    ESP_LOGW(TAG, "completed same-revision transaction %s", id);
                }
            } else {
                ESP_LOGE(TAG, "same-revision transaction %s failed: %s", id,
                         esp_err_to_name(err));
                retry = true;
            }
            free(current_instruction);
            free(def);
            continue;
        }
        free(current_instruction);
        esp_err_t err = claw_automation_store_save_def(def,
                                                       instruction ? instruction : "");

        if (err == ESP_OK) {
            err = claw_automation_sync_scheduler(def);
        }
        if (err == ESP_OK) {
            if (claw_automation_store_commit_txn(id) != ESP_OK) {
                retry = true;
            } else {
                ESP_LOGW(TAG, "reconciled automation transaction %s", id);
            }
        } else {
            ESP_LOGE(TAG, "transaction %s reconciliation failed: %s", id,
                     esp_err_to_name(err));
            retry = true;
        }
        free(def);
    }
    cJSON_Delete(array);
    if (!retry) {
        /* Dirty definitions are exactly the unjournaled enable/pause/delete
         * class of AUTO-02 changes; a complete link scan now proves or
         * reports every definition/scheduler pair, not only journal files. */
        retry = !automation_reconcile_links_locked();
    }
    if (!retry) {
        s_run.txn_checked = true;
        s_run.txn_dirty = false;
    }
    automation_unlock();
}

static bool automation_state_set_seen(const char *id, int seen)
{
    cJSON *state = NULL;
    esp_err_t err = claw_automation_store_load_state(id, &state);

    if (err != ESP_OK || !cJSON_IsObject(state)) {
        cJSON_Delete(state);
        state = cJSON_CreateObject();
    }
    if (!state) {
        return false;
    }
    cJSON_DeleteItemFromObjectCaseSensitive(state, "misfire_seen");
    cJSON_AddNumberToObject(state, "misfire_seen", seen);
    err = claw_automation_store_save_state(id, state);
    cJSON_Delete(state);
    return err == ESP_OK;
}

static void automation_handle_misfire(void)
{
    if (time(NULL) < 1735689600) {
        return; /* wait for a valid clock before evaluating calendar gaps */
    }
    automation_lock();
    if (s_run.misfire_checked || s_run.misfire_running) {
        automation_unlock();
        return;
    }
    s_run.misfire_running = true;
    automation_unlock();

    bool retry = false;
    char *json = NULL;

    if (claw_automation_store_list_json(0, 64, NULL, &json) != ESP_OK || !json) {
        retry = true;
        json = NULL;
        goto out;
    }
    cJSON *array = cJSON_Parse(json);

    free(json);
    if (!cJSON_IsArray(array)) {
        cJSON_Delete(array);
        retry = true;
        goto out;
    }
    cJSON *item = NULL;

    cJSON_ArrayForEach(item, array) {
        claw_automation_def_t *def = calloc(1, sizeof(*def));

        if (!def) {
            retry = true;
            break;
        }
        if (claw_automation_def_from_json(item, def) != ESP_OK ||
                def->misfire != CLAW_AUTOMATION_MISFIRE_RUN_ONCE || !def->id[0]) {
            free(def);
            continue;
        }
        char sched_id[CAP_SCHEDULER_ID_LEN];
        cap_scheduler_snapshot_t snapshot;

        snprintf(sched_id, sizeof(sched_id), "auto_%s", def->id);
        if (cap_scheduler_get_snapshot(sched_id, &snapshot) != ESP_OK) {
            retry = true; /* scheduler may not have loaded the entry yet */
            free(def);
            continue;
        }
        if (snapshot.missed_count <= 0) {
            free(def);
            continue;
        }
        cJSON *state = NULL;
        (void)claw_automation_store_load_state(def->id, &state);
        cJSON *seen_json = state ? cJSON_GetObjectItem(state, "misfire_seen") : NULL;
        int seen = cJSON_IsNumber(seen_json) ? (int)seen_json->valuedouble : 0;

        cJSON_Delete(state);
        ESP_LOGI(TAG, "misfire check %s: missed=%d seen=%d", def->id,
                 snapshot.missed_count, seen);
        if (snapshot.missed_count > seen) {
            automation_queue_item_t run = {0};

            strlcpy(run.automation_id, def->id, sizeof(run.automation_id));
            run.scheduled_ms = automation_wall_ms();
            snprintf(run.event_id, sizeof(run.event_id), "misfire-%d",
                     snapshot.missed_count);
            make_exec_id(run.exec_id, sizeof(run.exec_id));
            if (queue_reserve_durable(&run, def) != ESP_OK) {
                retry = true; /* queue full / already running / not durable */
                free(def);
                continue;
            }
            ESP_LOGW(TAG, "misfire run_once queued for %s (missed=%d)",
                     def->id, snapshot.missed_count);
        }
        if (!automation_state_set_seen(def->id, snapshot.missed_count)) {
            retry = true;
        }
        free(def);
    }
    cJSON_Delete(array);

out:
    automation_lock();
    s_run.misfire_running = false;
    if (!retry) {
        s_run.misfire_checked = true;
    }
    automation_unlock();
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
    /* Recover execution/delivery records before the worker can consume work. */
    (void)claw_automation_store_mark_interrupted();
    /* Bounded AUTO-02 scan before the scheduler starts firing: journal replay,
     * then every definition/managed-entry link (repairs preserve counters and
     * report orphan/unreadable state instead of deleting it). */
    automation_reconcile_transactions();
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
    if (!s_run.lock) {
        s_run.lock = xSemaphoreCreateRecursiveMutex();
    }
    esp_err_t err = claw_automation_store_init(config->root_dir);

    if (err != ESP_OK) {
        return err;
    }
    s_automation.delivery_fn = config->delivery_fn;
    s_automation.delivery_ex_fn = config->delivery_ex_fn;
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
