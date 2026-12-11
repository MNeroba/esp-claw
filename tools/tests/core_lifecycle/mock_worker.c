/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* Contract-faithful worker mock for the core lifecycle regression.
 *
 * It is not a reimplementation of the agent loop: it implements only the
 * ownership boundary that claw_core_stop / claw_core_destroy rely on. A
 * dequeued request item (owned strings, pending-run node, attachment pins) is
 * owned by the worker until the request completes; only then does the worker
 * publish started=false and self-delete. The test can hold the worker before
 * the loop or while it owns a request to force a cooperative-stop timeout. */
#define _POSIX_C_SOURCE 200809L

#include "mock_worker.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>

#include "claw_core.h"
#include "claw_core_internal.h"
#include "claw_task.h"
#include "claw_utils_string.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "host_freertos.h"

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_cond = PTHREAD_COND_INITIALIZER;

static bool s_running;
static bool s_entry_hold;
static bool s_entry_released;
static bool s_inflight_hold;
static bool s_inflight_released;
static claw_core_handle_t s_inflight_target;
static bool s_push_responses = true;

static size_t s_started;
static size_t s_exited;
static size_t s_dequeued;
static size_t s_completed;
static size_t s_inflight;

static bool predicate_locked(bool (*predicate)(void))
{
    bool result;

    pthread_mutex_lock(&s_lock);
    result = predicate();
    pthread_mutex_unlock(&s_lock);
    return result;
}

static bool started_predicate(void)
{
    return s_started > 0;
}

static bool inflight_predicate(void)
{
    return s_inflight > 0;
}

static bool exited_predicate(void)
{
    return s_exited > 0;
}

bool mock_worker_wait_started(unsigned timeout_ms)
{
    uint64_t deadline = host_monotonic_ms() + timeout_ms;

    do {
        if (predicate_locked(started_predicate)) {
            return true;
        }
        vTaskDelay(2);
    } while (host_monotonic_ms() <= deadline);
    return false;
}

bool mock_worker_wait_inflight(unsigned timeout_ms)
{
    uint64_t deadline = host_monotonic_ms() + timeout_ms;

    do {
        if (predicate_locked(inflight_predicate)) {
            return true;
        }
        vTaskDelay(2);
    } while (host_monotonic_ms() <= deadline);
    return false;
}

bool mock_worker_wait_exited(unsigned timeout_ms)
{
    uint64_t deadline = host_monotonic_ms() + timeout_ms;

    do {
        if (predicate_locked(exited_predicate)) {
            return true;
        }
        vTaskDelay(2);
    } while (host_monotonic_ms() <= deadline);
    return false;
}

size_t mock_worker_started_count(void)
{
    size_t value;

    pthread_mutex_lock(&s_lock);
    value = s_started;
    pthread_mutex_unlock(&s_lock);
    return value;
}

size_t mock_worker_exited_count(void)
{
    size_t value;

    pthread_mutex_lock(&s_lock);
    value = s_exited;
    pthread_mutex_unlock(&s_lock);
    return value;
}

size_t mock_worker_dequeued_count(void)
{
    size_t value;

    pthread_mutex_lock(&s_lock);
    value = s_dequeued;
    pthread_mutex_unlock(&s_lock);
    return value;
}

size_t mock_worker_completed_count(void)
{
    size_t value;

    pthread_mutex_lock(&s_lock);
    value = s_completed;
    pthread_mutex_unlock(&s_lock);
    return value;
}

size_t mock_worker_inflight_count(void)
{
    size_t value;

    pthread_mutex_lock(&s_lock);
    value = s_inflight;
    pthread_mutex_unlock(&s_lock);
    return value;
}

void mock_worker_reset(void)
{
    pthread_mutex_lock(&s_lock);
    if (s_running) {
        pthread_mutex_unlock(&s_lock);
        return;
    }
    s_entry_hold = false;
    s_entry_released = false;
    s_inflight_hold = false;
    s_inflight_released = false;
    s_inflight_target = NULL;
    s_push_responses = true;
    s_started = 0;
    s_exited = 0;
    s_dequeued = 0;
    s_completed = 0;
    s_inflight = 0;
    pthread_mutex_unlock(&s_lock);
}

void mock_worker_arm_entry_hold(bool hold)
{
    pthread_mutex_lock(&s_lock);
    s_entry_hold = hold;
    s_entry_released = !hold;
    pthread_cond_broadcast(&s_cond);
    pthread_mutex_unlock(&s_lock);
}

void mock_worker_release_entry(void)
{
    pthread_mutex_lock(&s_lock);
    s_entry_released = true;
    pthread_cond_broadcast(&s_cond);
    pthread_mutex_unlock(&s_lock);
}

void mock_worker_arm_inflight_hold(bool hold)
{
    pthread_mutex_lock(&s_lock);
    s_inflight_target = NULL;
    s_inflight_hold = hold;
    s_inflight_released = !hold;
    pthread_cond_broadcast(&s_cond);
    pthread_mutex_unlock(&s_lock);
}

void mock_worker_arm_inflight_hold_for(claw_core_handle_t core, bool hold)
{
    pthread_mutex_lock(&s_lock);
    s_inflight_target = core;
    s_inflight_hold = hold;
    s_inflight_released = !hold;
    pthread_cond_broadcast(&s_cond);
    pthread_mutex_unlock(&s_lock);
}

void mock_worker_release_inflight(void)
{
    pthread_mutex_lock(&s_lock);
    s_inflight_released = true;
    pthread_cond_broadcast(&s_cond);
    pthread_mutex_unlock(&s_lock);
}

void mock_worker_set_push_responses(bool enabled)
{
    pthread_mutex_lock(&s_lock);
    s_push_responses = enabled;
    pthread_mutex_unlock(&s_lock);
}

static void worker_gate(bool *hold, bool *released)
{
    pthread_mutex_lock(&s_lock);
    while (*hold && !*released) {
        pthread_cond_wait(&s_cond, &s_lock);
    }
    pthread_mutex_unlock(&s_lock);
}

/* In-flight hold scoped to one core so a test can wedge one handle while a
 * second, independent handle completes and is destroyed normally. */
static void worker_gate_for_core(claw_core_state_t *core,
                                 bool *hold, bool *released)
{
    pthread_mutex_lock(&s_lock);
    while (*hold && !*released &&
            (s_inflight_target == NULL || s_inflight_target == core)) {
        pthread_cond_wait(&s_cond, &s_lock);
    }
    pthread_mutex_unlock(&s_lock);
}

static void worker_mark_inflight(claw_core_state_t *core,
                                 const claw_core_request_item_t *request,
                                 bool active)
{
    if (!core->inflight_lock ||
            xSemaphoreTake(core->inflight_lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    if (active) {
        core->inflight_request_id = request->view.request_id;
        core->agent_loop_phase = CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP;
        snprintf(core->inflight_session_id, sizeof(core->inflight_session_id), "%s",
                 request->view.session_id ? request->view.session_id : "");
    } else {
        core->inflight_request_id = 0;
        core->inflight_session_id[0] = '\0';
        core->agent_loop_phase = CLAW_CORE_AGENT_LOOP_PHASE_IDLE;
    }
    xSemaphoreGive(core->inflight_lock);
}

static void worker_publish_response(claw_core_state_t *core,
                                    const claw_core_request_item_t *request)
{
    claw_core_response_item_t response = {0};
    bool push_responses;

    pthread_mutex_lock(&s_lock);
    push_responses = s_push_responses;
    pthread_mutex_unlock(&s_lock);
    if (!push_responses || request->view.request_id == 0 ||
            (request->view.flags & CLAW_CORE_REQUEST_FLAG_SKIP_RESPONSE_QUEUE)) {
        return;
    }
    response.view.request_id = request->view.request_id;
    response.view.status = CLAW_CORE_RESPONSE_STATUS_OK;
    response.view.completion_type = CLAW_CORE_COMPLETION_DONE;
    response.view.text = claw_utils_string_dup("mock-final");
    if (claw_core_response_push(core, &response) != ESP_OK) {
        claw_core_free_response_item(&response);
    }
}

void claw_core_agent_loop_task(void *arg)
{
    claw_core_state_t *core = (claw_core_state_t *)arg;

    pthread_mutex_lock(&s_lock);
    s_started++;
    s_running = true;
    pthread_cond_broadcast(&s_cond);
    pthread_mutex_unlock(&s_lock);

    worker_gate(&s_entry_hold, &s_entry_released);

    while (!core->stop_requested) {
        claw_core_request_item_t request = {0};

        if (xQueueReceive(core->request_queue, &request, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (core->stop_requested) {
            claw_core_release_image_pins(request.owned_image_input_json);
            claw_core_free_request_item(&request);
            break;
        }

        pthread_mutex_lock(&s_lock);
        s_dequeued++;
        s_inflight++;
        pthread_cond_broadcast(&s_cond);
        pthread_mutex_unlock(&s_lock);

        /* Mirror the production run ownership: the in-flight id/session are
         * visible to diagnostics and session-state queries only while the
         * worker owns the request. */
        worker_mark_inflight(core, &request, true);
        worker_gate_for_core(core, &s_inflight_hold, &s_inflight_released);

        worker_publish_response(core, &request);
        worker_mark_inflight(core, &request, false);
        claw_core_release_image_pins(request.owned_image_input_json);
        claw_core_free_request_item(&request);

        pthread_mutex_lock(&s_lock);
        s_inflight--;
        s_completed++;
        pthread_cond_broadcast(&s_cond);
        pthread_mutex_unlock(&s_lock);
    }

    core->task_handle = NULL;
    core->started = false;
    pthread_mutex_lock(&s_lock);
    s_exited++;
    s_running = false;
    pthread_cond_broadcast(&s_cond);
    pthread_mutex_unlock(&s_lock);
    claw_task_delete(NULL);
}
