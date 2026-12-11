/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_core_internal.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "claw_utils_file_pin.h"

static const char *TAG = "claw_core";

static bool claw_core_agent_loop_phase_is_insertable(claw_core_agent_loop_phase_t phase)
{
    return phase != CLAW_CORE_AGENT_LOOP_PHASE_IDLE &&
           phase != CLAW_CORE_AGENT_LOOP_PHASE_FINALIZING;
}

void claw_core_free_request_item(claw_core_request_item_t *item)
{
    if (!item) {
        return;
    }

    if (item->owner && item->pending) {
        xSemaphoreTake(item->owner->inflight_lock, portMAX_DELAY);
        claw_core_pending_run_t **slot = &item->owner->pending_runs;
        while (*slot && *slot != item->pending) slot = &(*slot)->next;
        if (*slot) *slot = item->pending->next;
        xSemaphoreGive(item->owner->inflight_lock);
        free(item->pending);
    }
    free(item->owned_session_id);
    free(item->owned_user_text);
    free(item->owned_source_channel);
    free(item->owned_source_chat_id);
    free(item->owned_source_sender_id);
    free(item->owned_source_message_id);
    free(item->owned_source_cap);
    free(item->owned_target_channel);
    free(item->owned_target_chat_id);
    free(item->owned_image_input_json);
    memset(item, 0, sizeof(*item));
}

void claw_core_release_image_pins(const char *image_input_json)
{
    cJSON *path;
    cJSON *root;

    if (!image_input_json || !image_input_json[0]) {
        return;
    }
    root = cJSON_Parse(image_input_json);
    if (!root) {
        /* Unknown metadata retains its pins: dropping an unknown reference
         * could unpin bytes another accepted consumer still needs. */
        return;
    }
    cJSON_ArrayForEach(path, cJSON_GetObjectItemCaseSensitive(root, "paths")) {
        const char *value = cJSON_GetStringValue(path);

        if (value && value[0]) {
            claw_utils_file_pin_release(value);
        }
    }
    cJSON_Delete(root);
}

static esp_err_t clone_request_item(const claw_core_request_t *request,
                                    claw_core_request_item_t *out_item)
{
    claw_core_request_item_t item = {0};

    if (!request || !out_item || !request->user_text || request->user_text[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    item.view.request_id = request->request_id;
    item.view.flags = request->flags;
    item.view.token_budget = request->token_budget;
    item.view.max_output_tokens = request->max_output_tokens;
    item.view.max_iterations = request->max_iterations;
    item.view.max_tool_calls = request->max_tool_calls;
    item.owned_session_id = claw_utils_string_dup(request->session_id);
    item.owned_user_text = claw_utils_string_dup(request->user_text);
    item.owned_source_channel = claw_utils_string_dup(request->source_channel);
    item.owned_source_chat_id = claw_utils_string_dup(request->source_chat_id);
    item.owned_source_sender_id = claw_utils_string_dup(request->source_sender_id);
    item.owned_source_message_id = claw_utils_string_dup(request->source_message_id);
    item.owned_source_cap = claw_utils_string_dup(request->source_cap);
    item.owned_target_channel = claw_utils_string_dup(request->target_channel);
    item.owned_target_chat_id = claw_utils_string_dup(request->target_chat_id);
    item.owned_image_input_json = claw_utils_string_dup(request->image_input_json);

    item.view.session_id = item.owned_session_id;
    item.view.user_text = item.owned_user_text;
    item.view.source_channel = item.owned_source_channel;
    item.view.source_chat_id = item.owned_source_chat_id;
    item.view.source_sender_id = item.owned_source_sender_id;
    item.view.source_message_id = item.owned_source_message_id;
    item.view.source_cap = item.owned_source_cap;
    item.view.target_channel = item.owned_target_channel;
    item.view.target_chat_id = item.owned_target_chat_id;
    item.view.image_input_json = item.owned_image_input_json;
    if ((request->image_input_json && !item.owned_image_input_json) ||
            (request->session_id && !item.owned_session_id) ||
            (request->source_channel && !item.owned_source_channel) ||
            (request->source_chat_id && !item.owned_source_chat_id) ||
            (request->source_sender_id && !item.owned_source_sender_id) ||
            (request->source_message_id && !item.owned_source_message_id) ||
            (request->source_cap && !item.owned_source_cap) ||
            (request->target_channel && !item.owned_target_channel) ||
            (request->target_chat_id && !item.owned_target_chat_id) ||
            !item.owned_user_text) {
        claw_core_free_request_item(&item);
        return ESP_ERR_NO_MEM;
    }

    *out_item = item;
    return ESP_OK;
}

static esp_err_t queue_inbox_message_locked(claw_core_state_t *core,
                                            const char *session_id,
                                            char **owned_text)
{
    size_t tail;

    if (!core || !session_id || session_id[0] == '\0' || !owned_text ||
            !*owned_text || !(*owned_text)[0] ||
            core->inflight_request_id == 0 ||
            core->inflight_session_id[0] == '\0' ||
            strcmp(core->inflight_session_id, session_id) != 0) {
        return ESP_ERR_NOT_FOUND;
    }
    if (!claw_core_agent_loop_phase_is_insertable(core->agent_loop_phase)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (core->run_inbox_count >= CLAW_CORE_RUN_INBOX_CAPACITY) {
        return ESP_ERR_NO_MEM;
    }

    tail = (core->run_inbox_head + core->run_inbox_count) %
           CLAW_CORE_RUN_INBOX_CAPACITY;
    core->run_inbox[tail] = (claw_core_inbox_item_t) {
        .text = *owned_text,
    };
    *owned_text = NULL;
    core->run_inbox_count++;

    if (core->agent_loop_phase == CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP &&
            core->inflight_abort_reason != CLAW_CORE_CONTROL_ABORT_REASON_CANCEL) {
        core->inflight_abort = true;
        core->inflight_abort_reason = CLAW_CORE_CONTROL_ABORT_REASON_RUN_INBOX;
    }
    return ESP_OK;
}

static esp_err_t try_append_message(claw_core_state_t *core,
                                    const claw_core_request_t *message,
                                    claw_core_message_receipt_t *out_receipt)
{
    char *owned_text = NULL;
    uint32_t inflight_request_id;
    size_t depth;
    esp_err_t err;

    if (!core || !core->inflight_lock || !message || !out_receipt ||
            !message->session_id || !message->session_id[0] ||
            !message->user_text || !message->user_text[0]) {
        return ESP_ERR_INVALID_STATE;
    }
    owned_text = claw_utils_string_dup(message->user_text);
    if (!owned_text) return ESP_ERR_NO_MEM;

    if (xSemaphoreTake(core->inflight_lock, pdMS_TO_TICKS(200)) != pdTRUE) {
        free(owned_text);
        return ESP_ERR_TIMEOUT;
    }
    inflight_request_id = core->inflight_request_id;
    err = queue_inbox_message_locked(core, message->session_id, &owned_text);
    depth = core->run_inbox_count;
    xSemaphoreGive(core->inflight_lock);
    free(owned_text);

    if (err == ESP_OK) {
        xSemaphoreTake(core->inflight_lock, portMAX_DELAY);
        if (core->diagnostics_messages_received < UINT64_MAX) core->diagnostics_messages_received++;
        xSemaphoreGive(core->inflight_lock);
        out_receipt->disposition = CLAW_CORE_MESSAGE_APPENDED_TO_RUN;
        out_receipt->run_id = inflight_request_id;
        ESP_LOGI(TAG,
                 "appended conversation message=%" PRIu32 " to run=%" PRIu32
                 " session=%s depth=%u",
                 message->request_id,
                 inflight_request_id,
                 message->session_id,
                 (unsigned)depth);
    }
    return err;
}

esp_err_t claw_core_ingress_start_run(claw_core_state_t *core,
                                      const claw_core_request_t *request,
                                      uint32_t timeout_ms)
{
    claw_core_request_item_t item = {0};
    TickType_t ticks;
    esp_err_t err;

    if (!core || !core->started || !request || request->request_id == 0 ||
            !request->user_text || request->user_text[0] == '\0') {
        return (core && core->started) ? ESP_ERR_INVALID_ARG : ESP_ERR_INVALID_STATE;
    }

    err = clone_request_item(request, &item);
    if (err != ESP_OK) {
        return err;
    }

    item.pending = calloc(1, sizeof(*item.pending));
    if (!item.pending) { claw_core_free_request_item(&item); return ESP_ERR_NO_MEM; }
    item.owner = core;
    item.pending->session_id = item.view.session_id;
    item.pending->request_id = item.view.request_id;
    xSemaphoreTake(core->inflight_lock, portMAX_DELAY);
    item.pending->next = core->pending_runs;
    core->pending_runs = item.pending;
    xSemaphoreGive(core->inflight_lock);

    ticks = (timeout_ms == UINT32_MAX) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    if (xQueueSend(core->request_queue, &item, ticks) != pdTRUE) {
        claw_core_free_request_item(&item);
        return ESP_ERR_TIMEOUT;
    }

    xSemaphoreTake(core->inflight_lock, portMAX_DELAY);
    if (core->diagnostics_messages_received < UINT64_MAX) core->diagnostics_messages_received++;
    xSemaphoreGive(core->inflight_lock);

    return ESP_OK;
}

esp_err_t claw_core_ingress_post_message(
    claw_core_state_t *core,
    const claw_core_request_t *request,
    uint32_t timeout_ms,
    claw_core_message_receipt_t *out_receipt)
{
    esp_err_t err;

    if (!out_receipt) return ESP_ERR_INVALID_ARG;
    memset(out_receipt, 0, sizeof(*out_receipt));
    if (!core || !core->started || !request || request->request_id == 0 ||
            !request->user_text || !request->user_text[0]) {
        return (core && core->started) ? ESP_ERR_INVALID_ARG
                                       : ESP_ERR_INVALID_STATE;
    }

    /* The existing run inbox is text-only. Image messages keep their own run. */
    if (!request->image_input_json) {
        err = try_append_message(core, request, out_receipt);
        if (err == ESP_OK) return ESP_OK;
        if (err == ESP_ERR_NO_MEM || err == ESP_ERR_TIMEOUT) return err;
    }

    err = claw_core_ingress_start_run(core, request, timeout_ms);
    if (err == ESP_OK) {
        out_receipt->disposition = CLAW_CORE_MESSAGE_QUEUED_NEW_RUN;
        out_receipt->run_id = request->request_id;
    }
    return err;
}

bool claw_core_ingress_drain_run_inbox(claw_core_state_t *core,
                                       const char *session_id,
                                       char **texts,
                                       size_t max_count,
                                       size_t *out_count)
{
    bool found = false;

    if (!core || !session_id || session_id[0] == '\0' || !texts || max_count == 0 || !out_count) {
        return false;
    }
    *out_count = 0;
    if (!core->inflight_lock) {
        return false;
    }

    if (xSemaphoreTake(core->inflight_lock, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    while (core->run_inbox_count > 0 && *out_count < max_count) {
        claw_core_inbox_item_t *item = &core->run_inbox[core->run_inbox_head];

        texts[*out_count] = item->text;
        item->text = NULL;
        memset(item, 0, sizeof(*item));
        core->run_inbox_head = (core->run_inbox_head + 1) %
                               CLAW_CORE_RUN_INBOX_CAPACITY;
        core->run_inbox_count--;
        (*out_count)++;
        found = true;
    }
    if (core->run_inbox_count == 0) {
        core->run_inbox_head = 0;
    }
    xSemaphoreGive(core->inflight_lock);
    return found;
}

void claw_core_ingress_clear_run_inbox_locked(claw_core_state_t *core)
{
    size_t i;

    if (!core) {
        return;
    }

    for (i = 0; i < core->run_inbox_count; i++) {
        size_t index = (core->run_inbox_head + i) %
                       CLAW_CORE_RUN_INBOX_CAPACITY;

        free(core->run_inbox[index].text);
        memset(&core->run_inbox[index], 0,
               sizeof(core->run_inbox[index]));
    }
    core->run_inbox_head = 0;
    core->run_inbox_count = 0;
}

void claw_core_free_response_item(claw_core_response_item_t *item)
{
    if (!item) {
        return;
    }

    free(item->view.target_channel);
    free(item->view.target_chat_id);
    free(item->view.text);
    free(item->view.error_message);
    memset(item, 0, sizeof(*item));
}

/* Reserve a per-receiver notification bit so a push wakes every waiting
 * receiver without any receiver consuming another one's wake-up. Returns 0
 * when all slots are taken (the caller falls back to the shared bit with a
 * bounded poll). Caller must hold response_lock. */
static uint32_t response_waiter_bit_alloc_locked(claw_core_state_t *core)
{
    uint32_t slot;

    for (slot = 0; slot < CLAW_CORE_RESPONSE_WAITER_SLOT_COUNT; slot++) {
        uint32_t bit = (uint32_t)1u <<
                       (CLAW_CORE_RESPONSE_WAITER_SLOT_FIRST + slot);

        if ((core->response_waiter_bits & bit) == 0) {
            core->response_waiter_bits |= bit;
            return bit;
        }
    }
    return 0;
}

esp_err_t claw_core_response_push(claw_core_state_t *core, claw_core_response_item_t *item)
{
    if (!core || !core->response_items || !core->response_lock ||
            !core->response_ready || !core->response_space || !item) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Bounded backpressure: a full mail box with no consumer must not stall
     * the worker forever. On failure the caller still owns the item. */
    if (xSemaphoreTake(core->response_space,
                       pdMS_TO_TICKS(CLAW_CORE_RESPONSE_PUSH_TIMEOUT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    if (xSemaphoreTake(core->response_lock, portMAX_DELAY) != pdTRUE) {
        xSemaphoreGive(core->response_space);
        return ESP_FAIL;
    }
    if (core->response_count >= core->response_capacity) {
        xSemaphoreGive(core->response_lock);
        xSemaphoreGive(core->response_space);
        return ESP_FAIL;
    }

    core->response_items[core->response_count++] = *item;
    /* Broadcast to every registered receiver while holding the lock so a
     * receiver cannot observe the append, clear its bit and then block
     * without a wake-up. The shared teardown bit is included for fallback
     * receivers. */
    xEventGroupSetBits(core->response_ready,
                       CLAW_CORE_RESPONSE_READY_BIT |
                       core->response_waiter_bits);
    xSemaphoreGive(core->response_lock);

    memset(item, 0, sizeof(*item));
    return ESP_OK;
}

static bool remove_response_locked(claw_core_state_t *core,
                                   uint32_t request_id,
                                   bool match_any,
                                   claw_core_response_item_t *out_item)
{
    size_t index;

    if (!core || !out_item) {
        return false;
    }

    for (index = 0; index < core->response_count; index++) {
        claw_core_response_item_t *entry = &core->response_items[index];

        if (!match_any && entry->view.request_id != request_id) {
            continue;
        }
        *out_item = *entry;
        core->response_count--;
        if (index < core->response_count) {
            memmove(entry, entry + 1,
                    (core->response_count - index) * sizeof(*entry));
        }
        memset(&core->response_items[core->response_count], 0,
               sizeof(core->response_items[core->response_count]));
        return true;
    }

    return false;
}

static void move_response_item(claw_core_response_t *dst, claw_core_response_item_t *src)
{
    memset(dst, 0, sizeof(*dst));
    *dst = src->view;
    memset(src, 0, sizeof(*src));
}

static esp_err_t response_receive_for_impl(claw_core_state_t *core,
                                           uint32_t request_id,
                                           claw_core_response_t *response,
                                           uint32_t timeout_ms,
                                           EventBits_t notify_bit)
{
    claw_core_response_item_t item = {0};
    TickType_t start_ticks;
    TickType_t timeout_ticks;
    bool infinite;
    bool match_any;
    bool shared_wake;

    if (!core || !core->started || !response) {
        return (core && core->started) ? ESP_ERR_INVALID_ARG : ESP_ERR_INVALID_STATE;
    }
    if (!core->response_items || !core->response_lock ||
            !core->response_ready || !core->response_space) {
        return ESP_ERR_INVALID_STATE;
    }

    /* The clock starts before the first lock acquisition: lock time is part
     * of the caller's total receive budget. */
    start_ticks = xTaskGetTickCount();
    infinite = (timeout_ms == UINT32_MAX);
    timeout_ticks = infinite ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    match_any = (request_id == 0);
    /* A receiver without its own notification bit shares bit 0 with the
     * teardown signal, so it re-scans at a bounded interval instead of
     * trusting a wake-up another receiver may have consumed. */
    shared_wake = (notify_bit == CLAW_CORE_RESPONSE_READY_BIT);

    while (true) {
        if (!core->started || core->stop_requested) {
            return ESP_ERR_INVALID_STATE;
        }
        TickType_t elapsed = xTaskGetTickCount() - start_ticks;
        bool expired = !infinite && elapsed >= timeout_ticks;
        TickType_t wait_ticks = expired ? 0 :
                                (infinite ? portMAX_DELAY : timeout_ticks - elapsed);

        /* Never block on a mutex past the deadline. The lock is only held for
         * a bounded store scan, so a short wait is enough in practice. */
        if (xSemaphoreTake(core->response_lock, wait_ticks) != pdTRUE) {
            return infinite ? ESP_FAIL : ESP_ERR_TIMEOUT;
        }

        if (remove_response_locked(core, request_id, match_any, &item)) {
            xSemaphoreGive(core->response_lock);
            xSemaphoreGive(core->response_space);
            move_response_item(response, &item);
            return ESP_OK;
        }

        /* A zero/finite timeout still performs this poll before returning,
         * so a response already in the mail box is never missed. */
        if (expired) {
            xSemaphoreGive(core->response_lock);
            return ESP_ERR_TIMEOUT;
        }

        /* Clear and re-check under the same lock that push uses. A push is
         * therefore either visible to the scan above or sets the bit after
         * this clear, which makes the wait below return. A receiver that owns
         * a private notification bit must not clear the shared bit: its own
         * bit is consumed by the wait (clear-on-exit), and clearing the shared
         * bit here could swallow a fallback receiver's wake-up. */
        if (shared_wake) {
            xEventGroupClearBits(core->response_ready, CLAW_CORE_RESPONSE_READY_BIT);
        }
        xSemaphoreGive(core->response_lock);

        /* Teardown sets stop_requested first and then signals the ready bit
         * without holding response_lock. A receiver that cleared the bit after
         * that signal would otherwise block forever, keep response_waiters
         * non-zero and make claw_core_destroy defer until it always times out.
         * Re-check the stop state after the clear so the shutdown wake-up
         * cannot be swallowed. */
        if (!core->started || core->stop_requested) {
            return ESP_ERR_INVALID_STATE;
        }

        elapsed = xTaskGetTickCount() - start_ticks;
        if (!infinite) {
            if (elapsed >= timeout_ticks) {
                /* Deadline crossed while scanning: one final zero-wait poll. */
                continue;
            }
            wait_ticks = timeout_ticks - elapsed;
        } else {
            wait_ticks = portMAX_DELAY;
        }
        if (shared_wake &&
                wait_ticks > pdMS_TO_TICKS(CLAW_CORE_RESPONSE_FALLBACK_POLL_MS)) {
            wait_ticks = pdMS_TO_TICKS(CLAW_CORE_RESPONSE_FALLBACK_POLL_MS);
        }

        /* Every receiver has its own notification bit, so all of them re-scan
         * by request id without consuming an unrelated receiver's wake-up;
         * unrelated entries stay in the store. */
        (void)xEventGroupWaitBits(core->response_ready,
                                  notify_bit,
                                  pdTRUE, pdFALSE, wait_ticks);
    }
}

esp_err_t claw_core_response_receive_for(claw_core_state_t *core,
                                         uint32_t request_id,
                                         claw_core_response_t *response,
                                         uint32_t timeout_ms)
{
    EventBits_t notify_bit = CLAW_CORE_RESPONSE_READY_BIT;
    bool owns_slot = false;
    esp_err_t err;

    if (!core || !core->started || !response) {
        return (core && core->started) ? ESP_ERR_INVALID_ARG : ESP_ERR_INVALID_STATE;
    }
    (void)__atomic_add_fetch(&core->response_waiters, 1, __ATOMIC_ACQ_REL);
    /* Reserve a private notification bit before entering the wait loop. A
     * push broadcast then reaches every receiver without any of them clearing
     * another receiver's bit. This must not block: the caller's receive
     * deadline starts in the implementation below. If the mail box lock is
     * busy, fall back to the shared bit with a bounded re-scan interval. */
    if (core->response_lock &&
            xSemaphoreTake(core->response_lock, 0) == pdTRUE) {
        uint32_t bit = response_waiter_bit_alloc_locked(core);

        if (bit != 0) {
            notify_bit = (EventBits_t)bit;
            owns_slot = true;
        }
        xSemaphoreGive(core->response_lock);
    }
    err = response_receive_for_impl(core, request_id, response, timeout_ms,
                                    notify_bit);
    if (owns_slot) {
        if (xSemaphoreTake(core->response_lock, portMAX_DELAY) == pdTRUE) {
            core->response_waiter_bits &= ~(uint32_t)notify_bit;
            xSemaphoreGive(core->response_lock);
        }
    }
    (void)__atomic_sub_fetch(&core->response_waiters, 1, __ATOMIC_ACQ_REL);
    return err;
}

void claw_core_response_free(claw_core_response_t *response)
{
    if (!response) {
        return;
    }

    free(response->target_channel);
    free(response->target_chat_id);
    free(response->text);
    free(response->error_message);
    response->target_channel = NULL;
    response->target_chat_id = NULL;
    response->text = NULL;
    response->error_message = NULL;
}

const char *claw_core_session_state(claw_core_handle_t core, const char *session_id)
{
    if (!core || !session_id || !core->inflight_lock) return "idle";
    const char *state = "idle";
    xSemaphoreTake(core->inflight_lock, portMAX_DELAY);
    for (claw_core_pending_run_t *run = core->pending_runs; run; run = run->next) {
        if (run->session_id && strcmp(run->session_id, session_id) == 0) {
            state = run->request_id == core->inflight_request_id ? "running" : "queued";
            if (strcmp(state, "running") == 0) break;
        }
    }
    xSemaphoreGive(core->inflight_lock);
    return state;
}
