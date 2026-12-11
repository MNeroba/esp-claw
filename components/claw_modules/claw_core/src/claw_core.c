/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_core_internal.h"
#include "claw_task.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

static void free_context_provider_storage(claw_core_state_t *core)
{
    size_t i;

    if (!core) {
        return;
    }

    for (i = 0; i < core->context_provider_count; i++) {
        free((char *)core->context_providers[i].name);
        core->context_providers[i].name = NULL;
    }
    free(core->context_providers);
    core->context_providers = NULL;
    core->context_provider_count = 0;
    core->context_provider_capacity = 0;
}

/* Every queued request item owns exactly one pending-run node and unlinks it in
 * claw_core_free_request_item. After the request queue is drained, the list
 * must therefore be empty; this final sweep releases any node whose owner was
 * lost during a partial initialisation or an interrupted ingress path so the
 * list can never be orphaned by destroy. Caller must hold inflight_lock. */
static void free_pending_runs_locked(claw_core_state_t *core)
{
    claw_core_pending_run_t *run = core->pending_runs;

    core->pending_runs = NULL;
    while (run) {
        claw_core_pending_run_t *next = run->next;

        free(run);
        run = next;
    }
}

static void claw_core_free_response_store(claw_core_state_t *core)
{
    size_t i;
    bool locked = false;

    if (!core) {
        return;
    }
    /* The owner contract requires readers to be quiescent before destroy;
     * the lock only keeps a late reader from observing a half-freed store. */
    if (core->response_lock &&
            xSemaphoreTake(core->response_lock, portMAX_DELAY) == pdTRUE) {
        locked = true;
    }
    if (core->response_items) {
        for (i = 0; i < core->response_count; i++) {
            claw_core_free_response_item(&core->response_items[i]);
        }
    }
    core->response_count = 0;
    if (locked) {
        xSemaphoreGive(core->response_lock);
    }
    free(core->response_items);
    core->response_items = NULL;
    core->response_capacity = 0;
    if (core->response_ready) {
        vEventGroupDelete(core->response_ready);
        core->response_ready = NULL;
    }
    if (core->response_space) {
        vSemaphoreDelete(core->response_space);
        core->response_space = NULL;
    }
    if (core->response_lock) {
        vSemaphoreDelete(core->response_lock);
        core->response_lock = NULL;
    }
}

static esp_err_t claw_core_free_runtime(claw_core_state_t *core)
{
    if (!core) {
        return ESP_OK;
    }

    /* Wake any receiver and require it to leave before deleting its event
     * group/lock. Receivers wait on private notification bits, so the whole
     * registered mask must be signalled, not just the shared teardown bit. */
    core->stop_requested = true;
    if (core->response_ready) {
        xEventGroupSetBits(core->response_ready,
                           CLAW_CORE_RESPONSE_READY_BIT |
                           core->response_waiter_bits);
    }
    if (core->response_space) {
        (void)xSemaphoreGive(core->response_space);
    }
    for (int i = 0; i < 100 &&
            __atomic_load_n(&core->response_waiters, __ATOMIC_ACQUIRE) != 0; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (__atomic_load_n(&core->response_waiters, __ATOMIC_ACQUIRE) != 0) {
        ESP_LOGE(core->log_tag, "Destroy deferred: response receiver still active");
        return ESP_ERR_TIMEOUT;
    }

    free_context_provider_storage(core);
    free(core->system_prompt);
    claw_core_llm_config_free(&core->llm_config);
    claw_llm_runtime_deinit(core->llm_runtime);
    if (core->llm_lock) {
        vSemaphoreDelete(core->llm_lock);
    }
    if (core->request_queue) {
        /* Drain without depending on a heap allocation during teardown. */
        claw_core_request_item_t item;
        while (xQueueReceive(core->request_queue, &item, 0) == pdTRUE) {
            claw_core_release_image_pins(item.owned_image_input_json);
            claw_core_free_request_item(&item);
        }
        vQueueDelete(core->request_queue);
        core->request_queue = NULL;
    }
    claw_core_free_response_store(core);
    if (core->inflight_lock) {
        if (xSemaphoreTake(core->inflight_lock, portMAX_DELAY) == pdTRUE) {
            claw_core_ingress_clear_run_inbox_locked(core);
            /* The request drain above released every node owned by a queued
             * request item. Release any residual node here so the pending list
             * is freed exactly once even on a partial or interrupted init. */
            free_pending_runs_locked(core);
            xSemaphoreGive(core->inflight_lock);
        }
        vSemaphoreDelete(core->inflight_lock);
    }
    memset(core, 0, sizeof(*core));
    free(core);
    return ESP_OK;
}

/* Copy the non-secret parts of the active LLM configuration into the state
 * snapshot used by diagnostics and progress UIs. Callers must not hold
 * inflight_lock here. */
static void claw_core_cache_llm_identity(claw_core_state_t *core)
{
    if (!core) {
        return;
    }
    if (core->inflight_lock) {
        xSemaphoreTake(core->inflight_lock, portMAX_DELAY);
    }
    strlcpy(core->diagnostics_model,
            core->llm_config.model ? core->llm_config.model : "",
            sizeof(core->diagnostics_model));
    core->diagnostics_supports_vision = core->llm_config.supports_vision;
    if (core->inflight_lock) {
        xSemaphoreGive(core->inflight_lock);
    }
}

esp_err_t claw_core_create(const claw_core_config_t *config, claw_core_handle_t *out_core)
{
    claw_core_state_t *core = NULL;
    claw_core_llm_config_t llm_config = {0};
    esp_err_t err;
    uint32_t request_queue_len;
    uint32_t response_queue_len;

    if (out_core) {
        *out_core = NULL;
    }
    if (!config || !config->system_prompt || !out_core) {
        return ESP_ERR_INVALID_ARG;
    }

    core = calloc(1, sizeof(*core));
    if (!core) {
        return ESP_ERR_NO_MEM;
    }
    claw_core_check_timezone();

    core->instance_id = config->instance_id;
    core->context_target_tokens = config->context_target_tokens;
    snprintf(core->log_tag, sizeof(core->log_tag), "claw_core_agent_%" PRIu32, core->instance_id);
    core->system_prompt = claw_utils_string_dup(config->system_prompt);
    if (!core->system_prompt) {
        (void)claw_core_free_runtime(core);
        return ESP_ERR_NO_MEM;
    }
    core->persist_context = config->persist_context;
    core->persist_context_user_ctx = config->persist_context_user_ctx;
    core->request_gate = config->request_gate;
    core->request_gate_user_ctx = config->request_gate_user_ctx;
    core->on_request_start = config->on_request_start;
    core->on_request_start_user_ctx = config->on_request_start_user_ctx;
    core->collect_stage_note = config->collect_stage_note;
    core->collect_stage_note_user_ctx = config->collect_stage_note_user_ctx;
    core->call_cap = config->call_cap;
    core->cap_user_ctx = config->cap_user_ctx;

    request_queue_len = config->request_queue_len ? config->request_queue_len : CLAW_CORE_DEFAULT_REQUEST_Q;
    response_queue_len = config->response_queue_len ? config->response_queue_len : CLAW_CORE_DEFAULT_RESPONSE_Q;
    core->task_stack_size = config->task_stack_size ? config->task_stack_size : CLAW_CORE_DEFAULT_STACK_SIZE;
    core->task_priority = config->task_priority ? config->task_priority : CLAW_CORE_DEFAULT_PRIORITY;
    core->task_core = config->task_core;
    core->max_tool_iterations = config->max_tool_iterations ?
                                  config->max_tool_iterations : CLAW_CORE_DEFAULT_TOOL_ITERATIONS;
    core->context_provider_capacity = config->max_context_providers;

    if (core->context_provider_capacity > 0) {
        core->context_providers = calloc(core->context_provider_capacity,
                                         sizeof(claw_core_context_provider_t));
        if (!core->context_providers) {
            claw_core_free_runtime(core);
            return ESP_ERR_NO_MEM;
        }
    }

    if ((size_t)response_queue_len > SIZE_MAX / sizeof(claw_core_response_item_t)) {
        (void)claw_core_free_runtime(core);
        return ESP_ERR_NO_MEM;
    }
    core->response_capacity = response_queue_len;
    core->response_items = calloc(core->response_capacity,
                                  sizeof(*core->response_items));
    core->request_queue = xQueueCreate(request_queue_len, sizeof(claw_core_request_item_t));
    core->response_lock = xSemaphoreCreateMutex();
    core->response_ready = xEventGroupCreate();
    core->response_space = xSemaphoreCreateCounting(response_queue_len,
                                                    response_queue_len);
    core->inflight_lock = xSemaphoreCreateMutex();
    core->llm_lock = xSemaphoreCreateMutex();
    if (!core->request_queue || !core->response_items ||
            !core->response_lock || !core->response_ready ||
            !core->response_space || !core->inflight_lock || !core->llm_lock) {
        (void)claw_core_free_runtime(core);
        return ESP_ERR_NO_MEM;
    }

    llm_config.api_key = config->api_key;
    llm_config.backend_type = config->backend_type;
    llm_config.endpoint_provider = config->endpoint_provider;
    llm_config.model = config->model;
    llm_config.base_url = config->base_url;
    llm_config.auth_type = config->auth_type;
    llm_config.max_tokens_field = config->max_tokens_field;
    llm_config.reasoning_effort = config->reasoning_effort;
    llm_config.timeout_ms = config->timeout_ms;
    llm_config.max_tokens = config->max_tokens;
    llm_config.image_max_bytes = config->image_max_bytes;
    llm_config.supports_tools = config->supports_tools;
    llm_config.supports_vision = config->supports_vision;
    llm_config.image_remote_url_only = config->image_remote_url_only;
    err = claw_core_llm_config_copy(&core->llm_config, &llm_config);
    if (err == ESP_OK) {
        claw_core_cache_llm_identity(core);
    }
    if (err != ESP_OK) {
        (void)claw_core_free_runtime(core);
        return err;
    }

    core->initialized = true;
    *out_core = core;
    ESP_LOGI(core->log_tag, "Initialized");
    return ESP_OK;
}

esp_err_t claw_core_update_llm_config(claw_core_handle_t core,
                                      const claw_core_config_t *config)
{
    claw_core_llm_config_t next = {0};
    claw_core_llm_config_t copied = {0};
    esp_err_t err;

    if (!core || !core->initialized || !config) {
        return ESP_ERR_INVALID_ARG;
    }

    next.api_key = config->api_key;
    next.backend_type = config->backend_type;
    next.endpoint_provider = config->endpoint_provider;
    next.model = config->model;
    next.base_url = config->base_url;
    next.auth_type = config->auth_type;
    next.max_tokens_field = config->max_tokens_field;
    next.reasoning_effort = config->reasoning_effort;
    next.timeout_ms = config->timeout_ms;
    next.max_tokens = config->max_tokens;
    next.image_max_bytes = config->image_max_bytes;
    next.supports_tools = config->supports_tools;
    next.supports_vision = config->supports_vision;
    next.image_remote_url_only = config->image_remote_url_only;

    err = claw_core_llm_config_copy(&copied, &next);
    if (err != ESP_OK) {
        return err;
    }

    if (core->llm_lock) {
        xSemaphoreTake(core->llm_lock, portMAX_DELAY);
    }
    claw_llm_runtime_deinit(core->llm_runtime);
    core->llm_runtime = NULL;
    claw_core_llm_config_free(&core->llm_config);
    core->llm_config = copied;
    core->context_target_tokens = config->context_target_tokens;
    if (core->llm_lock) {
        xSemaphoreGive(core->llm_lock);
    }
    claw_core_cache_llm_identity(core);

    ESP_LOGI(core->log_tag,
             "LLM config updated backend=%s base_url=%s model=%s token=%s",
             core->llm_config.backend_type && core->llm_config.backend_type[0] ?
             core->llm_config.backend_type : "(empty)",
             core->llm_config.base_url && core->llm_config.base_url[0] ?
             core->llm_config.base_url : "(empty)",
             core->llm_config.model && core->llm_config.model[0] ?
             core->llm_config.model : "(empty)",
             core->llm_config.api_key && core->llm_config.api_key[0] ?
             "configured" : "missing");
    return ESP_OK;
}

esp_err_t claw_core_start(claw_core_handle_t core)
{
    BaseType_t task_result;

    if (!core || !core->initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Stop is terminal for a handle. Creating a worker after a stop request
     * would spawn a task that exits immediately, possibly after start already
     * published started=true: the handle would then look started with no task
     * and every later stop/destroy would time out, leaking the core. */
    if (core->stop_requested) {
        ESP_LOGE(core->log_tag,
                 "Start rejected: core was stopped and cannot be restarted");
        return ESP_ERR_INVALID_STATE;
    }
    if (core->started) {
        return ESP_OK;
    }

    task_result = claw_task_create(&(claw_task_config_t){
                                        .name = core->log_tag,
                                        .stack_size = core->task_stack_size,
                                        .priority = core->task_priority,
                                        .core_id = core->task_core,
                                        .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM,
                                    },
                                    claw_core_agent_loop_task,
                                    core,
                                    &core->task_handle);

    if (task_result != pdPASS) {
        return ESP_FAIL;
    }

    core->started = true;
    ESP_LOGI(core->log_tag, "Started worker task");
    return ESP_OK;
}

esp_err_t claw_core_stop(claw_core_handle_t core, uint32_t timeout_ms)
{
    claw_core_request_item_t wake = {0};
    TickType_t deadline;

    if (!core || !core->initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!core->started) {
        return ESP_OK;
    }

    core->stop_requested = true;
    (void)claw_core_cancel_request(core, 0);
    if (xQueueSend(core->request_queue, &wake, 0) != pdTRUE) {
        ESP_LOGW(core->log_tag, "Failed to enqueue stop wake item");
    }

    deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms ? timeout_ms : 5000);
    while (core->started && xTaskGetTickCount() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (core->started) {
        ESP_LOGE(core->log_tag, "Stop timed out");
        return ESP_ERR_TIMEOUT;
    }

    return ESP_OK;
}

esp_err_t claw_core_destroy(claw_core_handle_t core)
{
    if (!core || !core->initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (core->started) {
        esp_err_t err = claw_core_stop(core, 5000);

        if (err != ESP_OK) {
            ESP_LOGE(core->log_tag, "Destroy rejected: stop failed: %s", esp_err_to_name(err));
            return err;
        }
    }

    return claw_core_free_runtime(core);
}

esp_err_t claw_core_add_context_provider(claw_core_handle_t core,
                                         const claw_core_context_provider_t *provider)
{
    claw_core_context_provider_t *slot = NULL;

    if (!core || !core->initialized || core->started) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!provider || !provider->name || !provider->collect) {
        return ESP_ERR_INVALID_ARG;
    }
    if (core->context_provider_count >= core->context_provider_capacity) {
        return ESP_ERR_NO_MEM;
    }

    slot = &core->context_providers[core->context_provider_count];
    slot->name = claw_utils_string_dup(provider->name);
    if (!slot->name) {
        return ESP_ERR_NO_MEM;
    }
    slot->collect = provider->collect;
    slot->user_ctx = provider->user_ctx;
    slot->flags = provider->flags;
    core->context_provider_count++;
    return ESP_OK;
}

esp_err_t claw_core_add_completion_observer(claw_core_handle_t core,
                                            claw_core_completion_observer_fn observer,
                                            void *user_ctx)
{
    if (!core || !core->initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!observer) {
        return ESP_ERR_INVALID_ARG;
    }
    if (core->completion_observer_count >= CLAW_CORE_MAX_COMPLETION_OBSERVERS) {
        return ESP_ERR_NO_MEM;
    }
    core->completion_observers[core->completion_observer_count].fn = observer;
    core->completion_observers[core->completion_observer_count].user_ctx = user_ctx;
    core->completion_observer_count++;
    return ESP_OK;
}

esp_err_t claw_core_cancel_request(claw_core_handle_t core, uint32_t request_id)
{
    return claw_core_control_cancel_request(core, request_id);
}

esp_err_t claw_core_cancel_session(claw_core_handle_t core, const char *session_id)
{
    return claw_core_control_cancel_session(core, session_id);
}

claw_core_agent_loop_phase_t claw_core_get_agent_loop_phase(claw_core_handle_t core)
{
    return claw_core_control_get_phase(core);
}

esp_err_t claw_core_get_diagnostics(claw_core_handle_t core, claw_core_diagnostics_t *out_snapshot)
{
    if (!core || !out_snapshot || !core->inflight_lock) return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(core->inflight_lock, pdMS_TO_TICKS(20)) != pdTRUE) return ESP_ERR_TIMEOUT;

    memset(out_snapshot, 0, sizeof(*out_snapshot));
    out_snapshot->phase = core->agent_loop_phase;
    out_snapshot->queue_depth = core->request_queue ? uxQueueMessagesWaiting(core->request_queue) : 0;
    out_snapshot->messages_received = core->diagnostics_messages_received;
    out_snapshot->tool_calls = core->diagnostics_tool_calls;
    out_snapshot->successful_runs = core->diagnostics_successful_runs;
    out_snapshot->failed_runs = core->diagnostics_failed_runs;
    out_snapshot->last_run_failed = core->diagnostics_last_run_failed;
    out_snapshot->active_request_id = core->inflight_request_id;
    strlcpy(out_snapshot->active_session_id,
            core->inflight_session_id,
            sizeof(out_snapshot->active_session_id));
    strlcpy(out_snapshot->current_tool,
            core->diagnostics_current_tool,
            sizeof(out_snapshot->current_tool));
    strlcpy(out_snapshot->model,
            core->diagnostics_model,
            sizeof(out_snapshot->model));
    out_snapshot->supports_vision = core->diagnostics_supports_vision;
    out_snapshot->active_iterations = core->diagnostics_active_iterations;
    out_snapshot->active_tool_calls = core->diagnostics_active_tool_calls;
    for (claw_core_pending_run_t *run = core->pending_runs; run; run = run->next) {
        bool seen = false;
        if (run->session_id && run->session_id[0]) {
            for (claw_core_pending_run_t *prior = core->pending_runs; prior != run; prior = prior->next) {
                if (prior->session_id && strcmp(prior->session_id, run->session_id) == 0) {
                    seen = true;
                    break;
                }
            }
        }
        if (!seen && out_snapshot->active_sessions < UINT32_MAX) out_snapshot->active_sessions++;
    }
    xSemaphoreGive(core->inflight_lock);
    return ESP_OK;
}

esp_err_t claw_core_start_run(claw_core_handle_t core,
                              const claw_core_request_t *request,
                              uint32_t timeout_ms)
{
    return claw_core_ingress_start_run(core, request, timeout_ms);
}

esp_err_t claw_core_post_message(claw_core_handle_t core,
                                 const claw_core_request_t *request,
                                 uint32_t timeout_ms,
                                 claw_core_message_receipt_t *out_receipt)
{
    return claw_core_ingress_post_message(core, request, timeout_ms,
                                          out_receipt);
}

esp_err_t claw_core_receive(claw_core_handle_t core,
                            claw_core_response_t *response,
                            uint32_t timeout_ms)
{
    return claw_core_receive_for(core, 0, response, timeout_ms);
}

esp_err_t claw_core_receive_for(claw_core_handle_t core,
                                uint32_t request_id,
                                claw_core_response_t *response,
                                uint32_t timeout_ms)
{
    return claw_core_response_receive_for(core, request_id, response, timeout_ms);
}
