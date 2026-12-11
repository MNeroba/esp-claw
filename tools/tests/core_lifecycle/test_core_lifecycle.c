/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* CORE-06 / CORE-07 host regression: claw_core worker ownership.
 *
 * The production stop/destroy/ingress/response functions are extracted
 * verbatim at test build time and compiled against the real claw_core state
 * layout. The only doubles are the FreeRTOS boundary (pthreads), the worker
 * body (a contract mock), the LLM runtime teardown and the attachment pin
 * release. Every production-owned allocation is tracked, so a scenario only
 * passes when all request/response/pending/inbox/queue ownership was released
 * exactly once; ASan/UBSan additionally cover use-after-free and double free.
 *
 * Covered contracts:
 *  - a timed-out stop or destroy keeps the handle and frees nothing;
 *  - a stopped handle is terminal: start cannot spawn a second worker, so a
 *    handle can never become "started" with no task and permanently
 *    undestroyable;
 *  - an in-flight request item, its pending-run node, its image pins and an
 *    appended run-inbox message stay owned by the worker/core until the
 *    confirmed teardown drains them;
 *  - create failures at every allocation position dismantle partial init;
 *  - destroy is all-or-nothing while a reader is not quiescent, and the
 *    shutdown wake-up is not swallowed by that reader;
 *  - repeated create/start/destroy and queue saturation leak nothing.
 */
#define _POSIX_C_SOURCE 200809L

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_core.h"
#include "claw_core_internal.h"
#include "host_alloc.h"
#include "host_freertos.h"
#include "host_stubs.h"
#include "mock_worker.h"

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            fflush(stderr); \
            exit(1); \
        } \
    } while (0)

#define RUN(case_name, function) \
    do { \
        fprintf(stderr, "-- %s\n", (case_name)); \
        (function)(); \
        fprintf(stderr, "   PASS %s\n", (case_name)); \
    } while (0)

static esp_err_t stub_provider_collect(const claw_core_request_t *request,
                                       claw_core_context_t *out_context,
                                       void *user_ctx)
{
    (void)request;
    (void)out_context;
    (void)user_ctx;
    return ESP_OK;
}

static claw_core_config_t make_config(void)
{
    return (claw_core_config_t) {
        .instance_id = 7,
        .system_prompt = "lifecycle-system-prompt",
        .api_key = "test-api-key",
        .backend_type = "openai_compatible",
        .model = "test-model",
        .base_url = "https://example.invalid/v1",
        .auth_type = "bearer",
        .timeout_ms = 1000,
        .max_tokens = 64,
        .context_target_tokens = 1024,
        .request_queue_len = 4,
        .response_queue_len = 4,
        .max_context_providers = 2,
        .task_stack_size = 4096,
        .task_priority = 5,
    };
}

static claw_core_request_t make_request(uint32_t request_id,
                                        const char *session_id,
                                        const char *user_text)
{
    return (claw_core_request_t) {
        .request_id = request_id,
        .session_id = session_id,
        .user_text = user_text,
        .source_channel = "host",
        .source_chat_id = "chat",
        .source_sender_id = "sender",
        .source_message_id = "message",
        .source_cap = "test-cap",
        .target_channel = "host-out",
        .target_chat_id = "chat-out",
    };
}

static size_t pending_run_count(claw_core_handle_t core)
{
    claw_core_pending_run_t *run;
    size_t count = 0;

    CHECK(core);
    CHECK(core->inflight_lock);
    CHECK(xSemaphoreTake(core->inflight_lock, portMAX_DELAY) == pdTRUE);
    for (run = core->pending_runs; run; run = run->next) {
        count++;
    }
    xSemaphoreGive(core->inflight_lock);
    return count;
}

static size_t mailbox_count(claw_core_handle_t core)
{
    size_t count;

    CHECK(core);
    CHECK(core->response_lock);
    CHECK(xSemaphoreTake(core->response_lock, portMAX_DELAY) == pdTRUE);
    count = core->response_count;
    xSemaphoreGive(core->response_lock);
    return count;
}

static void expect_clean(const char *label)
{
    host_task_join_all();
    mock_worker_reset();
    if (host_tracked_live_count() != 0) {
        host_tracked_report(label);
    }
    CHECK(host_tracked_live_count() == 0);
    CHECK(host_sync_live_count() == 0);
    CHECK(host_task_live_count() == 0);
    CHECK(host_queue_delete_nonempty_count() == 0);
    CHECK(mock_pins_overflow_count() == 0);
    CHECK(mock_worker_inflight_count() == 0);
    /* Scenario-local recording counters start fresh for the next scenario. */
    mock_pins_reset();
    mock_llm_reset();
}

/* ------------------------------------------------- CORE-07 partial init */

static void test_partial_init_and_repeated_lifecycle(void)
{
    claw_core_config_t config = make_config();
    claw_core_context_provider_t provider = {
        .name = "host-provider",
        .collect = stub_provider_collect,
        .user_ctx = NULL,
    };
    claw_core_handle_t core = NULL;
    size_t attempts;
    size_t fail_at;
    size_t iteration;

    /* Baseline create/destroy proves the accounting itself works and that the
     * owned LLM runtime is deinitialized exactly once. */
    host_alloc_clear_failures();
    CHECK(claw_core_create(&config, &core) == ESP_OK);
    CHECK(core != NULL);
    CHECK(core->initialized);
    CHECK(core->request_queue != NULL);
    CHECK(mailbox_count(core) == 0);
    attempts = host_alloc_attempts();
    CHECK(attempts > 0);
    mock_llm_reset();
    core->llm_runtime = (claw_llm_runtime_t *)(uintptr_t)0x5a5a;
    CHECK(claw_core_destroy(core) == ESP_OK);
    CHECK(mock_llm_runtime_deinit_count() == 1);
    CHECK(mock_llm_runtime_last_deinitialized() == (const void *)(uintptr_t)0x5a5a);
    expect_clean("baseline create/destroy");

    /* Inject one failure at every allocation position used by create
     * (including the mock queue/semaphore/event-group positions). Every
     * partial initialisation must dismantle itself without leaking. */
    for (fail_at = 0; fail_at < attempts; fail_at++) {
        esp_err_t err;

        host_alloc_clear_failures();
        host_alloc_fail_after(fail_at);
        core = NULL;
        err = claw_core_create(&config, &core);
        host_alloc_clear_failures();
        if (err == ESP_OK) {
            CHECK(core != NULL);
            CHECK(claw_core_destroy(core) == ESP_OK);
        } else {
            CHECK(err == ESP_ERR_NO_MEM);
            CHECK(core == NULL);
        }
        expect_clean("create allocation sweep");
    }

    /* Context-provider name ownership across failure, capacity and destroy. */
    host_alloc_clear_failures();
    CHECK(claw_core_create(&config, &core) == ESP_OK);
    host_alloc_fail_after(0);
    CHECK(claw_core_add_context_provider(core, &provider) == ESP_ERR_NO_MEM);
    host_alloc_clear_failures();
    CHECK(claw_core_add_context_provider(core, &provider) == ESP_OK);
    CHECK(claw_core_add_context_provider(core, &provider) == ESP_OK);
    CHECK(claw_core_add_context_provider(core, &provider) == ESP_ERR_NO_MEM);
    CHECK(claw_core_destroy(core) == ESP_OK);
    expect_clean("context providers");

    /* Repeated close/create must not leak or double free, with and without a
     * started worker. */
    for (iteration = 0; iteration < 40; iteration++) {
        CHECK(claw_core_create(&config, &core) == ESP_OK);
        CHECK(claw_core_destroy(core) == ESP_OK);
        expect_clean("repeated create/destroy");

        CHECK(claw_core_create(&config, &core) == ESP_OK);
        CHECK(claw_core_start(core) == ESP_OK);
        CHECK(claw_core_destroy(core) == ESP_OK);
        expect_clean("repeated create/start/destroy");
    }

    /* A pending-run node whose owning request item was lost (only reachable
     * after a partial or interrupted ingress) must still be released by the
     * teardown sweep instead of being orphaned by destroy. */
    CHECK(claw_core_create(&config, &core) == ESP_OK);
    {
        claw_core_pending_run_t *orphan =
            host_tracked_calloc(1, sizeof(*orphan));

        CHECK(orphan != NULL);
        orphan->request_id = 999;
        CHECK(xSemaphoreTake(core->inflight_lock, portMAX_DELAY) == pdTRUE);
        orphan->next = core->pending_runs;
        core->pending_runs = orphan;
        xSemaphoreGive(core->inflight_lock);
        CHECK(pending_run_count(core) == 1);
    }
    CHECK(claw_core_destroy(core) == ESP_OK);
    expect_clean("orphaned pending node");

    /* A stop on an unstarted core is a no-op, and repeated stops are
     * idempotent. */
    CHECK(claw_core_create(&config, &core) == ESP_OK);
    CHECK(claw_core_stop(core, 10) == ESP_OK);
    CHECK(claw_core_stop(core, 10) == ESP_OK);
    CHECK(claw_core_start(core) == ESP_OK);
    CHECK(claw_core_start(core) == ESP_OK); /* already started: one worker */
    CHECK(host_task_spawn_count() >= 1);
    CHECK(claw_core_stop(core, 2000) == ESP_OK);
    CHECK(claw_core_stop(core, 2000) == ESP_OK);
    CHECK(claw_core_destroy(core) == ESP_OK);
    expect_clean("repeated stop");
}

/* ------------------------------------------- CORE-06 timed-out stop/close */

static void test_stop_timeout_retains_handle(void)
{
    claw_core_config_t config = make_config();
    claw_core_handle_t core = NULL;
    size_t live_before;
    size_t spawn_before;

    mock_worker_arm_entry_hold(true);
    CHECK(claw_core_create(&config, &core) == ESP_OK);
    CHECK(claw_core_start(core) == ESP_OK);
    CHECK(mock_worker_wait_started(2000));
    spawn_before = host_task_spawn_count();

    /* The worker never observes stop_requested, so the cooperative stop must
     * time out and retain the handle. */
    CHECK(claw_core_stop(core, 50) == ESP_ERR_TIMEOUT);
    CHECK(core->initialized);
    CHECK(core->started);
    CHECK(core->request_queue != NULL);
    CHECK(pending_run_count(core) == 0);

    /* A start while the stop is pending must not spawn a second worker. */
    CHECK(claw_core_start(core) == ESP_ERR_INVALID_STATE);
    CHECK(host_task_spawn_count() == spawn_before);

    /* Destroy refuses to free a core whose stop is unconfirmed: it returns a
     * timeout after its bounded wait and keeps every owned allocation. */
    live_before = host_tracked_live_count();
    CHECK(live_before > 0);
    CHECK(claw_core_destroy(core) == ESP_ERR_TIMEOUT);
    CHECK(host_tracked_live_count() == live_before);
    CHECK(host_sync_live_count() > 0);
    CHECK(core->initialized);
    CHECK(core->response_items != NULL);
    CHECK(core->response_lock != NULL);
    CHECK(core->request_queue != NULL);

    /* Let the worker actually leave, then retry the explicit destruction. */
    mock_worker_release_entry();
    CHECK(mock_worker_wait_exited(2000));
    CHECK(!core->started);

    /* A stopped handle is terminal: start must not create a doomed worker that
     * would leave started=true with no task and make destroy impossible. */
    CHECK(claw_core_start(core) == ESP_ERR_INVALID_STATE);
    CHECK(host_task_spawn_count() == spawn_before);

    CHECK(claw_core_destroy(core) == ESP_OK);
    expect_clean("stop timeout retry");
}

/* ----------------------- CORE-07 in-flight/queued/inbox/mailbox ownership */

static void test_inflight_and_drain_ownership(void)
{
    claw_core_config_t config = make_config();
    claw_core_request_t request_a = make_request(201, "sess-a", "hello-a");
    claw_core_request_t request_b = make_request(202, "sess-b", "hello-b");
    claw_core_request_t late = make_request(203, "sess-a", "late-message");
    claw_core_message_receipt_t receipt = {0};
    claw_core_handle_t core = NULL;
    size_t live_before;

    request_b.image_input_json =
        "{\"prompt\":\"describe\",\"paths\":[\"/data/a.jpg\",\"/data/b.jpg\"]}";
    mock_worker_arm_inflight_hold(true);
    CHECK(claw_core_create(&config, &core) == ESP_OK);
    CHECK(claw_core_start(core) == ESP_OK);
    CHECK(claw_core_start_run(core, &request_a, 1000) == ESP_OK);
    CHECK(mock_worker_wait_inflight(2000));
    CHECK(claw_core_start_run(core, &request_b, 1000) == ESP_OK);
    CHECK(pending_run_count(core) == 2);
    CHECK(strcmp(claw_core_session_state(core, "sess-a"), "running") == 0);
    CHECK(strcmp(claw_core_session_state(core, "sess-b"), "queued") == 0);

    /* Append a message to the in-flight run: the run inbox owns the copy. */
    CHECK(claw_core_post_message(core, &late, 0, &receipt) == ESP_OK);
    CHECK(receipt.disposition == CLAW_CORE_MESSAGE_APPENDED_TO_RUN);
    CHECK(receipt.run_id == request_a.request_id);
    CHECK(core->run_inbox_count == 1);

    /* The worker keeps owning request A (strings + pending node); request B,
     * its chain, its attachment pins and the run-inbox text remain owned by
     * the core. A timed-out stop/destroy must not free any of that. */
    CHECK(claw_core_stop(core, 50) == ESP_ERR_TIMEOUT);
    live_before = host_tracked_live_count();
    CHECK(live_before > 0);
    CHECK(claw_core_destroy(core) == ESP_ERR_TIMEOUT);
    CHECK(host_tracked_live_count() == live_before);
    CHECK(pending_run_count(core) == 2);
    CHECK(core->run_inbox_count == 1);
    CHECK(mock_worker_inflight_count() == 1);
    CHECK(mock_pins_released_count() == 0);

    /* Release the worker: it completes A, publishes its response, frees A's
     * request ownership and exits because a stop is pending. B, the pins, the
     * run inbox and the response mailbox stay owned by the core. */
    mock_worker_release_inflight();
    CHECK(mock_worker_wait_exited(2000));
    CHECK(mock_worker_completed_count() == 1);
    CHECK(pending_run_count(core) == 1);
    CHECK(core->run_inbox_count == 1);
    CHECK(mock_pins_released_count() == 0);
    CHECK(mailbox_count(core) == 1);

    /* Confirmed stop: the retried destroy drains B, its pins, the run inbox
     * and the response mailbox exactly once. */
    CHECK(claw_core_destroy(core) == ESP_OK);
    CHECK(mock_pins_released_count() == 2);
    CHECK(mock_pins_released_at(0) != NULL);
    CHECK(strcmp(mock_pins_released_at(0), "/data/a.jpg") == 0);
    CHECK(strcmp(mock_pins_released_at(1), "/data/b.jpg") == 0);
    expect_clean("in-flight drain");

    /* A response consumed before destroy is freed by the consumer; the rest
     * of the mailbox is drained by destroy. */
    mock_worker_set_push_responses(true);
    CHECK(claw_core_create(&config, &core) == ESP_OK);
    CHECK(claw_core_start(core) == ESP_OK);
    {
        claw_core_request_t requests[3];
        uint32_t index;
        uint64_t deadline = host_monotonic_ms() + 3000;

        for (index = 0; index < 3; index++) {
            requests[index] = make_request(300 + index, "sess-mailbox", "mailbox");
            CHECK(claw_core_start_run(core, &requests[index], 1000) == ESP_OK);
        }
        while (mock_worker_completed_count() < 3 &&
                host_monotonic_ms() < deadline) {
            vTaskDelay(5);
        }
        CHECK(mock_worker_completed_count() == 3);
    }
    CHECK(mailbox_count(core) == 3);
    {
        claw_core_response_t response = {0};

        CHECK(claw_core_response_receive_for(core, 301, &response, 0) == ESP_OK);
        CHECK(response.request_id == 301);
        CHECK(response.text != NULL);
        claw_core_response_free(&response);
    }
    CHECK(mailbox_count(core) == 2);
    CHECK(claw_core_destroy(core) == ESP_OK);
    expect_clean("mailbox drain");
}

/* ----------------------------------- CORE-07 request queue saturation */

static void test_request_queue_saturation_ownership(void)
{
    claw_core_config_t config = make_config();
    claw_core_request_t request_a = make_request(401, "sess-q1", "queued-a");
    claw_core_request_t request_b = make_request(402, "sess-q2", "queued-b");
    claw_core_request_t request_c = make_request(403, "sess-q3", "rejected-c");
    claw_core_handle_t core = NULL;
    size_t live_before;

    config.request_queue_len = 2;
    request_b.image_input_json =
        "{\"prompt\":\"p\",\"paths\":[\"/data/queued.jpg\"]}";
    mock_worker_arm_entry_hold(true);
    CHECK(claw_core_create(&config, &core) == ESP_OK);
    CHECK(claw_core_start(core) == ESP_OK);
    CHECK(mock_worker_wait_started(2000));
    CHECK(claw_core_start_run(core, &request_a, 1000) == ESP_OK);
    CHECK(claw_core_start_run(core, &request_b, 1000) == ESP_OK);
    CHECK(pending_run_count(core) == 2);
    CHECK(uxQueueMessagesWaiting(core->request_queue) == 2);

    /* A rejected enqueue owns nothing: the cloned strings and the pending node
     * are released before the error returns. */
    live_before = host_tracked_live_count();
    CHECK(claw_core_start_run(core, &request_c, 0) == ESP_ERR_TIMEOUT);
    CHECK(host_tracked_live_count() == live_before);
    CHECK(pending_run_count(core) == 2);

    /* The stop wake cannot be enqueued into the full queue; the pending stop
     * is still visible to the worker, which exits before dequeuing anything. */
    CHECK(claw_core_stop(core, 50) == ESP_ERR_TIMEOUT);
    mock_worker_release_entry();
    CHECK(mock_worker_wait_exited(2000));
    CHECK(mock_worker_dequeued_count() == 0);

    CHECK(claw_core_destroy(core) == ESP_OK);
    CHECK(mock_pins_released_count() == 1);
    CHECK(strcmp(mock_pins_released_at(0), "/data/queued.jpg") == 0);
    expect_clean("queue saturation");
}

/* ------------------- CORE-06/07 reader quiescence and shutdown wake-up */

typedef struct {
    claw_core_handle_t core;
    esp_err_t err;
    claw_core_response_t response;
    atomic_bool done;
} receiver_ctx_t;

static void *receiver_thread(void *argument)
{
    receiver_ctx_t *ctx = argument;

    ctx->err = claw_core_response_receive_for(ctx->core, 0, &ctx->response,
                                              UINT32_MAX);
    atomic_store(&ctx->done, true);
    return NULL;
}

static bool receiver_done(void *context)
{
    receiver_ctx_t *ctx = context;

    return atomic_load(&ctx->done);
}

static bool waiters_present(void *context)
{
    claw_core_handle_t core = context;

    return __atomic_load_n(&core->response_waiters, __ATOMIC_ACQUIRE) != 0;
}

static void test_reader_quiescence_and_shutdown_wakeup(void)
{
    claw_core_config_t config = make_config();
    claw_core_handle_t core = NULL;
    receiver_ctx_t receiver = {0};
    pthread_t thread;
    size_t live_before;

    CHECK(claw_core_create(&config, &core) == ESP_OK);
    CHECK(claw_core_start(core) == ESP_OK);
    receiver.core = core;
    atomic_init(&receiver.done, false);
    receiver.err = ESP_FAIL;

    /* Hold the mail-box lock so the receiver blocks inside the receive path
     * while the main thread destroys the core. */
    CHECK(xSemaphoreTake(core->response_lock, portMAX_DELAY) == pdTRUE);
    CHECK(pthread_create(&thread, NULL, receiver_thread, &receiver) == 0);
    CHECK(host_wait_until(waiters_present, core, 2000));

    live_before = host_tracked_live_count();
    CHECK(live_before > 0);
    /* All-or-nothing: a non-quiescent reader makes destroy fail with the
     * handle and all owned state retained. */
    CHECK(claw_core_destroy(core) == ESP_ERR_TIMEOUT);
    CHECK(host_tracked_live_count() == live_before);
    CHECK(core->initialized);
    CHECK(core->response_items != NULL);
    /* The test still holds response_lock here, so inspect the store directly
     * instead of taking the (non-recursive) lock again. */
    CHECK(core->response_count == 0);

    /* Unblock the receiver. The pending stop must win without waiting for the
     * receive deadline: the shutdown wake-up must not be swallowed by the
     * receiver's own clear-and-wait sequence. */
    xSemaphoreGive(core->response_lock);
    CHECK(host_wait_until(receiver_done, &receiver, 3000));
    pthread_join(thread, NULL);
    CHECK(receiver.err == ESP_ERR_INVALID_STATE);
    CHECK(receiver.response.text == NULL);
    CHECK(__atomic_load_n(&core->response_waiters, __ATOMIC_ACQUIRE) == 0);

    CHECK(claw_core_destroy(core) == ESP_OK);
    expect_clean("reader quiescence");
}

/* A receiver blocked indefinitely on its private notification bit must be
 * woken by teardown: the mail box signal covers every registered waiter bit,
 * so destroy does not have to defer until the receive deadline. */
static bool waiter_bits_present(void *context)
{
    claw_core_handle_t core = context;

    return __atomic_load_n(&core->response_waiter_bits, __ATOMIC_ACQUIRE) != 0;
}

static void test_destroy_wakes_indefinite_receiver(void)
{
    claw_core_config_t config = make_config();
    claw_core_handle_t core = NULL;
    receiver_ctx_t receiver = {0};
    pthread_t thread;

    CHECK(claw_core_create(&config, &core) == ESP_OK);
    CHECK(claw_core_start(core) == ESP_OK);
    receiver.core = core;
    atomic_init(&receiver.done, false);
    receiver.err = ESP_FAIL;
    CHECK(pthread_create(&thread, NULL, receiver_thread, &receiver) == 0);
    CHECK(host_wait_until(waiters_present, core, 2000));
    /* Wait until the receiver owns a private wake-up bit, i.e. it is about to
     * block on it rather than still entering the receive path. */
    CHECK(host_wait_until(waiter_bits_present, core, 2000));

    CHECK(claw_core_destroy(core) == ESP_OK);
    CHECK(host_wait_until(receiver_done, &receiver, 3000));
    pthread_join(thread, NULL);
    CHECK(receiver.err == ESP_ERR_INVALID_STATE);
    CHECK(receiver.response.text == NULL);
    expect_clean("destroy wakes indefinite receiver");
}

/* ------------------ CORE-06 independent handles around a failed close */

static void test_second_handle_while_stop_unconfirmed(void)
{
    claw_core_config_t config = make_config();
    claw_core_handle_t core_a = NULL;
    claw_core_handle_t core_b = NULL;
    claw_core_request_t request_a = make_request(501, "sess-a2", "a");
    claw_core_request_t request_b = make_request(502, "sess-b2", "b");
    claw_core_response_t response = {0};
    size_t spawn_before;

    CHECK(claw_core_create(&config, &core_a) == ESP_OK);
    CHECK(claw_core_create(&config, &core_b) == ESP_OK);
    CHECK(claw_core_start(core_a) == ESP_OK);
    CHECK(claw_core_start(core_b) == ESP_OK);
    mock_worker_arm_inflight_hold_for(core_a, true);
    spawn_before = host_task_spawn_count();
    CHECK(claw_core_start_run(core_a, &request_a, 1000) == ESP_OK);
    CHECK(claw_core_start_run(core_b, &request_b, 1000) == ESP_OK);
    CHECK(mock_worker_wait_inflight(2000));

    /* A's stop is unconfirmed. No second worker may be created for A. */
    CHECK(claw_core_stop(core_a, 50) == ESP_ERR_TIMEOUT);
    CHECK(claw_core_start(core_a) == ESP_ERR_INVALID_STATE);
    CHECK(host_task_spawn_count() == spawn_before);

    /* A separate handle is independent and can complete and be destroyed
     * without touching A's retained state. */
    CHECK(claw_core_response_receive_for(core_b, request_b.request_id,
                                         &response, 5000) == ESP_OK);
    CHECK(response.request_id == request_b.request_id);
    claw_core_response_free(&response);
    CHECK(claw_core_destroy(core_b) == ESP_OK);
    CHECK(core_a->initialized);
    CHECK(core_a->started);
    CHECK(pending_run_count(core_a) == 1);

    mock_worker_release_inflight();
    CHECK(mock_worker_wait_exited(2000));
    CHECK(claw_core_destroy(core_a) == ESP_OK);
    expect_clean("independent handles");
}

int main(void)
{
    setvbuf(stderr, NULL, _IONBF, 0);

    mock_worker_reset();
    mock_pins_reset();
    mock_llm_reset();
    host_alloc_clear_failures();
    expect_clean("initial");

    RUN("core partial init and repeated lifecycle",
        test_partial_init_and_repeated_lifecycle);
    RUN("stop timeout retains the handle",
        test_stop_timeout_retains_handle);
    RUN("in-flight/queued/inbox/mailbox drain ownership",
        test_inflight_and_drain_ownership);
    RUN("request queue saturation ownership",
        test_request_queue_saturation_ownership);
    RUN("reader quiescence and shutdown wake-up",
        test_reader_quiescence_and_shutdown_wakeup);
    RUN("destroy wakes an indefinite receiver",
        test_destroy_wakes_indefinite_receiver);
    RUN("independent handles while a stop is unconfirmed",
        test_second_handle_while_stop_unconfirmed);

    expect_clean("final");
    fprintf(stderr, "PASS: CORE-06/CORE-07 claw_core lifecycle regression\n");
    return 0;
}
