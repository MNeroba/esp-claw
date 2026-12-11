/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* CORE-04 host regression: bounded response mailbox, request-id routing,
 * receive deadline including lock acquisition, zero-time polling and
 * explicit (non-silent) failure when the bounded store is saturated.
 *
 * Production function bodies are generated at test build time from
 * claw_core_messages.c and compiled against the real claw_core_internal.h
 * state layout. Only the FreeRTOS boundary is implemented with pthreads. */
#include <inttypes.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "claw_core_internal.h"
#include "host_freertos.h"
#include "production_functions.inc"

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            exit(1); \
        } \
    } while (0)

static claw_core_state_t s_core;

static void core_init(size_t capacity)
{
    memset(&s_core, 0, sizeof(s_core));
    s_core.started = true;
    s_core.response_capacity = capacity;
    s_core.response_items = calloc(capacity, sizeof(*s_core.response_items));
    s_core.response_lock = xSemaphoreCreateMutex();
    s_core.response_ready = xEventGroupCreate();
    s_core.response_space = xSemaphoreCreateCounting(capacity, capacity);
    CHECK(s_core.response_items);
    CHECK(s_core.response_lock);
    CHECK(s_core.response_ready);
    CHECK(s_core.response_space);
}

static void core_deinit(void)
{
    size_t i;

    if (s_core.response_lock) {
        CHECK(xSemaphoreTake(s_core.response_lock, portMAX_DELAY) == pdTRUE);
    }
    for (i = 0; i < s_core.response_count; i++) {
        claw_core_free_response_item(&s_core.response_items[i]);
    }
    s_core.response_count = 0;
    if (s_core.response_lock) {
        xSemaphoreGive(s_core.response_lock);
    }
    free(s_core.response_items);
    s_core.response_items = NULL;
    if (s_core.response_ready) {
        vEventGroupDelete(s_core.response_ready);
        s_core.response_ready = NULL;
    }
    if (s_core.response_space) {
        vSemaphoreDelete(s_core.response_space);
        s_core.response_space = NULL;
    }
    if (s_core.response_lock) {
        vSemaphoreDelete(s_core.response_lock);
        s_core.response_lock = NULL;
    }
    memset(&s_core, 0, sizeof(s_core));
}

static claw_core_response_item_t make_item(uint32_t request_id, const char *text)
{
    claw_core_response_item_t item = {0};

    item.view.request_id = request_id;
    item.view.status = CLAW_CORE_RESPONSE_STATUS_OK;
    item.view.text = strdup(text);
    CHECK(item.view.text);
    return item;
}

static esp_err_t push_item(uint32_t request_id, const char *text)
{
    claw_core_response_item_t item = make_item(request_id, text);
    esp_err_t err = claw_core_response_push(&s_core, &item);

    if (err != ESP_OK) {
        claw_core_free_response_item(&item);
    }
    return err;
}

static void expect_response(uint32_t request_id, const char *text)
{
    claw_core_response_t response = {0};

    CHECK(claw_core_response_receive_for(&s_core, request_id, &response, 0) == ESP_OK);
    CHECK(response.request_id == request_id);
    CHECK(response.text != NULL);
    CHECK(strcmp(response.text, text) == 0);
    claw_core_response_free(&response);
}

typedef struct {
    pthread_t thread;
    uint32_t request_id;
    uint32_t timeout_ms;
    esp_err_t err;
    claw_core_response_t response;
    uint64_t elapsed_ms;
} receiver_task_t;

static void *receiver_main(void *arg)
{
    receiver_task_t *task = arg;
    uint64_t start = host_monotonic_ms();

    task->err = claw_core_response_receive_for(&s_core, task->request_id,
                                               &task->response, task->timeout_ms);
    task->elapsed_ms = host_monotonic_ms() - start;
    return NULL;
}

static void receiver_start(receiver_task_t *task, uint32_t request_id,
                           uint32_t timeout_ms)
{
    memset(task, 0, sizeof(*task));
    task->request_id = request_id;
    task->timeout_ms = timeout_ms;
    CHECK(pthread_create(&task->thread, NULL, receiver_main, task) == 0);
}

static void receiver_join(receiver_task_t *task)
{
    CHECK(pthread_join(task->thread, NULL) == 0);
}

static void test_zero_time_poll_does_not_lose_unrelated(void)
{
    core_init(4);
    CHECK(push_item(11, "eleven") == ESP_OK);

    uint64_t start = host_monotonic_ms();
    claw_core_response_t response = {0};

    CHECK(claw_core_response_receive_for(&s_core, 12, &response, 0) == ESP_ERR_TIMEOUT);
    CHECK(host_monotonic_ms() - start < 200);
    CHECK(s_core.response_count == 1);
    CHECK(response.text == NULL);

    CHECK(claw_core_response_receive_for(&s_core, 11, &response, 0) == ESP_OK);
    CHECK(response.request_id == 11);
    CHECK(response.text != NULL && strcmp(response.text, "eleven") == 0);
    claw_core_response_free(&response);
    CHECK(s_core.response_count == 0);

    /* A response already in the store is returned by a zero-time poll. */
    CHECK(push_item(13, "thirteen") == ESP_OK);
    expect_response(13, "thirteen");
    core_deinit();
}

static void test_finite_deadline_behind_indefinite_receiver(void)
{
    receiver_task_t blocked;
    claw_core_response_t response = {0};
    uint64_t start;
    uint64_t elapsed;

    core_init(4);
    receiver_start(&blocked, 404, UINT32_MAX);
    usleep(50000);

    /* An indefinite waiter must not hold the store lock. */
    CHECK(xSemaphoreTake(s_core.response_lock, 0) == pdTRUE);
    xSemaphoreGive(s_core.response_lock);

    start = host_monotonic_ms();
    CHECK(claw_core_response_receive_for(&s_core, 505, &response, 150) == ESP_ERR_TIMEOUT);
    elapsed = host_monotonic_ms() - start;
    CHECK(elapsed >= 100);
    CHECK(elapsed <= 600);

    CHECK(push_item(404, "four-o-four") == ESP_OK);
    receiver_join(&blocked);
    CHECK(blocked.err == ESP_OK);
    CHECK(blocked.response.request_id == 404);
    CHECK(blocked.response.text != NULL);
    CHECK(strcmp(blocked.response.text, "four-o-four") == 0);
    claw_core_response_free(&blocked.response);
    CHECK(s_core.response_count == 0);
    core_deinit();
}

static void test_lock_wait_is_inside_deadline(void)
{
    receiver_task_t task;

    core_init(4);
    CHECK(xSemaphoreTake(s_core.response_lock, portMAX_DELAY) == pdTRUE);

    receiver_start(&task, 606, 60);
    receiver_join(&task);
    CHECK(task.err == ESP_ERR_TIMEOUT);
    CHECK(task.elapsed_ms < 500);

    xSemaphoreGive(s_core.response_lock);
    CHECK(push_item(606, "six-o-six") == ESP_OK);
    expect_response(606, "six-o-six");
    core_deinit();
}

static void test_concurrent_routing_by_request_id(void)
{
    static const uint32_t ids[] = {100, 101, 102, 103};
    static const char *texts[] = {"one-hundred", "one-oh-one", "one-oh-two", "one-oh-three"};
    receiver_task_t receivers[4];
    receiver_task_t absent;
    size_t i;

    core_init(8);
    for (i = 0; i < 4; i++) {
        receiver_start(&receivers[i], ids[i], 3000);
    }
    receiver_start(&absent, 999, 250);
    usleep(60000);

    /* Deliver in reverse order; each waiter must still receive its own id. */
    for (i = 4; i > 0; i--) {
        CHECK(push_item(ids[i - 1], texts[i - 1]) == ESP_OK);
    }

    for (i = 0; i < 4; i++) {
        receiver_join(&receivers[i]);
        CHECK(receivers[i].err == ESP_OK);
        CHECK(receivers[i].response.request_id == ids[i]);
        CHECK(receivers[i].response.text != NULL);
        CHECK(strcmp(receivers[i].response.text, texts[i]) == 0);
        claw_core_response_free(&receivers[i].response);
    }
    receiver_join(&absent);
    CHECK(absent.err == ESP_ERR_TIMEOUT);
    CHECK(absent.response.text == NULL);
    CHECK(s_core.response_count == 0);
    core_deinit();
}

/* Regression for the shared wake bit: a receiver that scans and finds no
 * matching entry must not clear a wake-up another receiver still needs. The
 * single-bit design lost those wake-ups, so a reverse-order burst could leave
 * one receiver blocked until its deadline even though its response was in the
 * store. Repeat the burst so the race window is exercised every run. */
static void test_concurrent_wakeups_are_not_consumed(void)
{
    enum { ROUNDS = 12, WAITERS = 3 };
    static const uint32_t ids[WAITERS] = {700, 701, 702};
    static const char *texts[WAITERS] = {"seven-hundred", "seven-oh-one", "seven-oh-two"};

    core_init(8);
    for (int round = 0; round < ROUNDS; round++) {
        receiver_task_t receivers[WAITERS];

        for (size_t i = 0; i < WAITERS; i++) {
            receiver_start(&receivers[i], ids[i], 2000);
        }
        usleep(20000);
        for (size_t i = WAITERS; i > 0; i--) {
            CHECK(push_item(ids[i - 1], texts[i - 1]) == ESP_OK);
        }
        for (size_t i = 0; i < WAITERS; i++) {
            receiver_join(&receivers[i]);
            CHECK(receivers[i].err == ESP_OK);
            CHECK(receivers[i].response.request_id == ids[i]);
            CHECK(receivers[i].response.text != NULL);
            CHECK(strcmp(receivers[i].response.text, texts[i]) == 0);
            claw_core_response_free(&receivers[i].response);
        }
    }
    CHECK(s_core.response_count == 0);
    core_deinit();
}

/* When the mail-box lock is busy at receiver entry, no private waiter bit can
 * be reserved. The fallback receiver must still get its response within the
 * caller's deadline by re-scanning the store at a bounded interval. */
static void test_receiver_falls_back_when_lock_is_busy(void)
{
    receiver_task_t task;

    core_init(4);
    CHECK(xSemaphoreTake(s_core.response_lock, portMAX_DELAY) == pdTRUE);
    receiver_start(&task, 808, 2000);
    usleep(80000);
    xSemaphoreGive(s_core.response_lock);

    CHECK(push_item(808, "eight-oh-eight") == ESP_OK);
    receiver_join(&task);
    CHECK(task.err == ESP_OK);
    CHECK(task.response.request_id == 808);
    CHECK(task.response.text != NULL &&
          strcmp(task.response.text, "eight-oh-eight") == 0);
    claw_core_response_free(&task.response);
    CHECK(s_core.response_count == 0);
    core_deinit();
}

static void test_saturated_store_fails_explicitly_and_keeps_entries(void)
{
    claw_core_response_item_t overflow = make_item(3, "three");
    uint64_t start;
    uint64_t elapsed;

    core_init(2);
    CHECK(push_item(1, "one") == ESP_OK);
    CHECK(push_item(2, "two") == ESP_OK);

    start = host_monotonic_ms();
    CHECK(claw_core_response_push(&s_core, &overflow) == ESP_ERR_TIMEOUT);
    elapsed = host_monotonic_ms() - start;
    CHECK(elapsed >= (CLAW_CORE_RESPONSE_PUSH_TIMEOUT_MS * 3) / 4);
    CHECK(elapsed <= CLAW_CORE_RESPONSE_PUSH_TIMEOUT_MS + 1500);

    /* The rejected item stays owned by the caller and existing entries stay. */
    CHECK(overflow.view.text != NULL);
    claw_core_free_response_item(&overflow);
    CHECK(s_core.response_count == 2);
    expect_response(1, "one");
    expect_response(2, "two");

    /* A receive frees a slot, so a later push is accepted. */
    CHECK(push_item(4, "four") == ESP_OK);
    expect_response(4, "four");
    core_deinit();
}

static void test_timeout_preserves_unrelated_entries(void)
{
    claw_core_response_t response = {0};

    core_init(4);
    CHECK(push_item(21, "twenty-one") == ESP_OK);
    CHECK(push_item(22, "twenty-two") == ESP_OK);
    CHECK(claw_core_response_receive_for(&s_core, 23, &response, 50) == ESP_ERR_TIMEOUT);
    CHECK(s_core.response_count == 2);
    expect_response(22, "twenty-two");
    expect_response(21, "twenty-one");
    CHECK(s_core.response_count == 0);
    core_deinit();
}

static void test_removing_middle_preserves_fifo(void)
{
    claw_core_response_t response = {0};

    core_init(4);
    CHECK(push_item(41, "forty-one") == ESP_OK);
    CHECK(push_item(42, "forty-two") == ESP_OK);
    CHECK(push_item(43, "forty-three") == ESP_OK);

    CHECK(claw_core_response_receive_for(&s_core, 42, &response, 0) == ESP_OK);
    CHECK(strcmp(response.text, "forty-two") == 0);
    claw_core_response_free(&response);

    CHECK(claw_core_response_receive_for(&s_core, 0, &response, 0) == ESP_OK);
    CHECK(response.request_id == 41);
    claw_core_response_free(&response);
    CHECK(claw_core_response_receive_for(&s_core, 0, &response, 0) == ESP_OK);
    CHECK(response.request_id == 43);
    claw_core_response_free(&response);
    core_deinit();
}

static void test_match_any_is_fifo(void)
{
    claw_core_response_t response = {0};

    core_init(4);
    CHECK(push_item(31, "thirty-one") == ESP_OK);
    CHECK(push_item(32, "thirty-two") == ESP_OK);

    CHECK(claw_core_response_receive_for(&s_core, 0, &response, 0) == ESP_OK);
    CHECK(response.request_id == 31);
    claw_core_response_free(&response);
    CHECK(claw_core_response_receive_for(&s_core, 0, &response, 0) == ESP_OK);
    CHECK(response.request_id == 32);
    claw_core_response_free(&response);
    core_deinit();
}

int main(void)
{
    test_zero_time_poll_does_not_lose_unrelated();
    test_finite_deadline_behind_indefinite_receiver();
    test_lock_wait_is_inside_deadline();
    test_concurrent_routing_by_request_id();
    test_concurrent_wakeups_are_not_consumed();
    test_receiver_falls_back_when_lock_is_busy();
    test_saturated_store_fails_explicitly_and_keeps_entries();
    test_timeout_preserves_unrelated_entries();
    test_removing_middle_preserves_fifo();
    test_match_any_is_fifo();
    puts("core_response_dispatch: PASS");
    return 0;
}
