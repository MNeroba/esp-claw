/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* pthread-backed subset of the FreeRTOS API used by the claw_core lifecycle.
 *
 * Ticks are real monotonic milliseconds, so production stop/destroy deadline
 * arithmetic is tested as-is. Queues deep-copy item bytes like FreeRTOS, and
 * every queue/semaphore/event group/task is counted so a scenario can prove
 * that a confirmed destroy released all kernel objects. */
#define _POSIX_C_SOURCE 200809L

#include "host_freertos.h"

#include "esp_err.h"
#include "host_alloc.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct host_sem {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    int count;
    int max_count;
};

struct host_event_group {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    EventBits_t bits;
};

struct host_queue {
    pthread_mutex_t lock;
    pthread_cond_t not_empty;
    pthread_cond_t not_full;
    size_t length;
    size_t item_size;
    size_t count;
    size_t head;
    unsigned char *slots;
};

struct host_task {
    pthread_t thread;
    TaskFunction_t entry;
    void *arg;
    const char *name;
    bool exited;
    bool joined;
    struct host_task *next;
};

static pthread_mutex_t s_counter_lock = PTHREAD_MUTEX_INITIALIZER;
static size_t s_queue_live;
static size_t s_sem_live;
static size_t s_event_live;
static size_t s_task_live;
static size_t s_task_spawned;
static size_t s_queue_delete_nonempty;

static size_t bump(size_t *counter, int delta)
{
    size_t value;

    pthread_mutex_lock(&s_counter_lock);
    if (delta > 0) {
        (*counter)++;
    } else if (*counter > 0) {
        (*counter)--;
    }
    value = *counter;
    pthread_mutex_unlock(&s_counter_lock);
    return value;
}

size_t host_queue_live_count(void)
{
    size_t value;

    pthread_mutex_lock(&s_counter_lock);
    value = s_queue_live;
    pthread_mutex_unlock(&s_counter_lock);
    return value;
}

size_t host_sem_live_count(void)
{
    size_t value;

    pthread_mutex_lock(&s_counter_lock);
    value = s_sem_live;
    pthread_mutex_unlock(&s_counter_lock);
    return value;
}

size_t host_event_live_count(void)
{
    size_t value;

    pthread_mutex_lock(&s_counter_lock);
    value = s_event_live;
    pthread_mutex_unlock(&s_counter_lock);
    return value;
}

size_t host_sync_live_count(void)
{
    return host_queue_live_count() + host_sem_live_count() + host_event_live_count();
}

size_t host_task_live_count(void)
{
    size_t value;

    pthread_mutex_lock(&s_counter_lock);
    value = s_task_live;
    pthread_mutex_unlock(&s_counter_lock);
    return value;
}

size_t host_task_spawn_count(void)
{
    size_t value;

    pthread_mutex_lock(&s_counter_lock);
    value = s_task_spawned;
    pthread_mutex_unlock(&s_counter_lock);
    return value;
}

size_t host_queue_delete_nonempty_count(void)
{
    size_t value;

    pthread_mutex_lock(&s_counter_lock);
    value = s_queue_delete_nonempty;
    pthread_mutex_unlock(&s_counter_lock);
    return value;
}

uint64_t host_monotonic_ms(void)
{
    struct timespec now;

    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u;
}

static void deadline_after(TickType_t ticks, struct timespec *deadline)
{
    /* pthread_cond_timedwait uses CLOCK_REALTIME on hosts that do not support
     * pthread_condattr_setclock; the tick counter stays monotonic. */
    clock_gettime(CLOCK_REALTIME, deadline);
    deadline->tv_sec += (time_t)(ticks / 1000u);
    deadline->tv_nsec += (long)(ticks % 1000u) * 1000000L;
    if (deadline->tv_nsec >= 1000000000L) {
        deadline->tv_nsec -= 1000000000L;
        deadline->tv_sec += 1;
    }
}

bool host_wait_until(bool (*predicate)(void *), void *context, unsigned timeout_ms)
{
    uint64_t deadline = host_monotonic_ms() + timeout_ms;

    while (host_monotonic_ms() <= deadline) {
        if (predicate(context)) {
            return true;
        }
        vTaskDelay(2);
    }
    return predicate(context);
}

TickType_t xTaskGetTickCount(void)
{
    return (TickType_t)host_monotonic_ms();
}

void vTaskDelay(TickType_t ticks)
{
    struct timespec delay = {
        .tv_sec = (time_t)(ticks / 1000u),
        .tv_nsec = (long)(ticks % 1000u) * 1000000L,
    };

    nanosleep(&delay, NULL);
}

/* ---------------------------------------------------------------- queues */

QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t item_size)
{
    struct host_queue *queue;

    if (length == 0 || item_size == 0 || !host_alloc_may_allocate()) {
        return NULL;
    }
    queue = calloc(1, sizeof(*queue));
    if (!queue) {
        return NULL;
    }
    if (pthread_mutex_init(&queue->lock, NULL) != 0) {
        free(queue);
        return NULL;
    }
    if (pthread_cond_init(&queue->not_empty, NULL) != 0) {
        pthread_mutex_destroy(&queue->lock);
        free(queue);
        return NULL;
    }
    if (pthread_cond_init(&queue->not_full, NULL) != 0) {
        pthread_cond_destroy(&queue->not_empty);
        pthread_mutex_destroy(&queue->lock);
        free(queue);
        return NULL;
    }
    queue->slots = calloc(length, item_size);
    if (!queue->slots) {
        pthread_cond_destroy(&queue->not_full);
        pthread_cond_destroy(&queue->not_empty);
        pthread_mutex_destroy(&queue->lock);
        free(queue);
        return NULL;
    }
    queue->length = length;
    queue->item_size = item_size;
    bump(&s_queue_live, 1);
    return queue;
}

void vQueueDelete(QueueHandle_t queue)
{
    if (!queue) {
        return;
    }
    pthread_mutex_lock(&queue->lock);
    if (queue->count != 0) {
        /* The production teardown must drain the queue before deleting it;
         * deleting a non-empty queue would orphan the item-owned payloads. */
        pthread_mutex_lock(&s_counter_lock);
        s_queue_delete_nonempty++;
        pthread_mutex_unlock(&s_counter_lock);
    }
    pthread_mutex_unlock(&queue->lock);
    pthread_cond_destroy(&queue->not_full);
    pthread_cond_destroy(&queue->not_empty);
    pthread_mutex_destroy(&queue->lock);
    free(queue->slots);
    free(queue);
    bump(&s_queue_live, -1);
}

static bool queue_wait_locked(struct host_queue *queue,
                              pthread_cond_t *condition,
                              TickType_t ticks_to_wait,
                              bool (*ready)(struct host_queue *queue))
{
    struct timespec deadline;

    if (ready(queue)) {
        return true;
    }
    if (ticks_to_wait == 0) {
        return false;
    }
    if (ticks_to_wait == portMAX_DELAY) {
        while (!ready(queue)) {
            pthread_cond_wait(condition, &queue->lock);
        }
        return true;
    }
    deadline_after(ticks_to_wait, &deadline);
    while (!ready(queue)) {
        int result = pthread_cond_timedwait(condition, &queue->lock, &deadline);

        if (result == ETIMEDOUT && !ready(queue)) {
            return false;
        }
    }
    return true;
}

static bool queue_has_space(struct host_queue *queue)
{
    return queue->count < queue->length;
}

static bool queue_has_item(struct host_queue *queue)
{
    return queue->count > 0;
}

BaseType_t xQueueSend(QueueHandle_t queue, const void *item, TickType_t ticks_to_wait)
{
    size_t tail;

    if (!queue || !item) {
        return pdFALSE;
    }
    pthread_mutex_lock(&queue->lock);
    if (!queue_wait_locked(queue, &queue->not_full, ticks_to_wait, queue_has_space)) {
        pthread_mutex_unlock(&queue->lock);
        return pdFALSE;
    }
    tail = (queue->head + queue->count) % queue->length;
    memcpy(queue->slots + tail * queue->item_size, item, queue->item_size);
    queue->count++;
    pthread_cond_signal(&queue->not_empty);
    pthread_mutex_unlock(&queue->lock);
    return pdTRUE;
}

BaseType_t xQueueReceive(QueueHandle_t queue, void *item, TickType_t ticks_to_wait)
{
    if (!queue || !item) {
        return pdFALSE;
    }
    pthread_mutex_lock(&queue->lock);
    if (!queue_wait_locked(queue, &queue->not_empty, ticks_to_wait, queue_has_item)) {
        pthread_mutex_unlock(&queue->lock);
        return pdFALSE;
    }
    memcpy(item, queue->slots + queue->head * queue->item_size, queue->item_size);
    memset(queue->slots + queue->head * queue->item_size, 0, queue->item_size);
    queue->head = (queue->head + 1) % queue->length;
    queue->count--;
    pthread_cond_signal(&queue->not_full);
    pthread_mutex_unlock(&queue->lock);
    return pdTRUE;
}

UBaseType_t uxQueueMessagesWaiting(QueueHandle_t queue)
{
    UBaseType_t count;

    if (!queue) {
        return 0;
    }
    pthread_mutex_lock(&queue->lock);
    count = (UBaseType_t)queue->count;
    pthread_mutex_unlock(&queue->lock);
    return count;
}

/* ------------------------------------------------------------ semaphores */

static SemaphoreHandle_t create_sem(int max_count, int initial_count)
{
    struct host_sem *sem;

    if (!host_alloc_may_allocate()) {
        return NULL;
    }
    sem = calloc(1, sizeof(*sem));
    if (!sem) {
        return NULL;
    }
    if (pthread_mutex_init(&sem->lock, NULL) != 0) {
        free(sem);
        return NULL;
    }
    if (pthread_cond_init(&sem->cond, NULL) != 0) {
        pthread_mutex_destroy(&sem->lock);
        free(sem);
        return NULL;
    }
    sem->count = initial_count;
    sem->max_count = max_count;
    bump(&s_sem_live, 1);
    return sem;
}

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    return create_sem(1, 1);
}

SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    return create_sem(1, 0);
}

SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t max_count,
                                           UBaseType_t initial_count)
{
    if (max_count == 0 || initial_count > max_count) {
        return NULL;
    }
    return create_sem((int)max_count, (int)initial_count);
}

void vSemaphoreDelete(SemaphoreHandle_t semaphore)
{
    if (!semaphore) {
        return;
    }
    pthread_cond_destroy(&semaphore->cond);
    pthread_mutex_destroy(&semaphore->lock);
    free(semaphore);
    bump(&s_sem_live, -1);
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t ticks_to_wait)
{
    if (!semaphore) {
        return pdFALSE;
    }

    pthread_mutex_lock(&semaphore->lock);
    if (ticks_to_wait == portMAX_DELAY) {
        while (semaphore->count == 0) {
            pthread_cond_wait(&semaphore->cond, &semaphore->lock);
        }
    } else if (ticks_to_wait == 0) {
        if (semaphore->count == 0) {
            pthread_mutex_unlock(&semaphore->lock);
            return pdFALSE;
        }
    } else {
        struct timespec deadline;

        deadline_after(ticks_to_wait, &deadline);
        while (semaphore->count == 0) {
            int result = pthread_cond_timedwait(&semaphore->cond,
                                                &semaphore->lock, &deadline);

            if (result == ETIMEDOUT && semaphore->count == 0) {
                pthread_mutex_unlock(&semaphore->lock);
                return pdFALSE;
            }
        }
    }
    semaphore->count--;
    pthread_mutex_unlock(&semaphore->lock);
    return pdTRUE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t semaphore)
{
    BaseType_t result = pdFALSE;

    if (!semaphore) {
        return pdFALSE;
    }
    pthread_mutex_lock(&semaphore->lock);
    if (semaphore->count < semaphore->max_count) {
        semaphore->count++;
        pthread_cond_signal(&semaphore->cond);
        result = pdTRUE;
    }
    pthread_mutex_unlock(&semaphore->lock);
    return result;
}

/* ----------------------------------------------------------- event groups */

EventGroupHandle_t xEventGroupCreate(void)
{
    struct host_event_group *group;

    if (!host_alloc_may_allocate()) {
        return NULL;
    }
    group = calloc(1, sizeof(*group));
    if (!group) {
        return NULL;
    }
    if (pthread_mutex_init(&group->lock, NULL) != 0) {
        free(group);
        return NULL;
    }
    if (pthread_cond_init(&group->cond, NULL) != 0) {
        pthread_mutex_destroy(&group->lock);
        free(group);
        return NULL;
    }
    bump(&s_event_live, 1);
    return group;
}

void vEventGroupDelete(EventGroupHandle_t event_group)
{
    if (!event_group) {
        return;
    }
    pthread_cond_destroy(&event_group->cond);
    pthread_mutex_destroy(&event_group->lock);
    free(event_group);
    bump(&s_event_live, -1);
}

EventBits_t xEventGroupSetBits(EventGroupHandle_t event_group, EventBits_t bits)
{
    EventBits_t result;

    if (!event_group) {
        return 0;
    }
    pthread_mutex_lock(&event_group->lock);
    event_group->bits |= bits;
    result = event_group->bits;
    pthread_cond_broadcast(&event_group->cond);
    pthread_mutex_unlock(&event_group->lock);
    return result;
}

EventBits_t xEventGroupClearBits(EventGroupHandle_t event_group, EventBits_t bits)
{
    EventBits_t result;

    if (!event_group) {
        return 0;
    }
    pthread_mutex_lock(&event_group->lock);
    event_group->bits &= ~bits;
    result = event_group->bits;
    pthread_mutex_unlock(&event_group->lock);
    return result;
}

EventBits_t xEventGroupWaitBits(EventGroupHandle_t event_group,
                                EventBits_t bits_to_wait_for,
                                BaseType_t clear_on_exit,
                                BaseType_t wait_for_all_bits,
                                TickType_t ticks_to_wait)
{
    EventBits_t result;
    struct timespec deadline;
    bool deadline_set = false;

    if (!event_group) {
        return 0;
    }
    if (ticks_to_wait != portMAX_DELAY && ticks_to_wait != 0) {
        deadline_after(ticks_to_wait, &deadline);
        deadline_set = true;
    }
    pthread_mutex_lock(&event_group->lock);
    for (;;) {
        EventBits_t matched = event_group->bits & bits_to_wait_for;
        bool condition = wait_for_all_bits ?
                         (matched == bits_to_wait_for) : (matched != 0);

        if (condition) {
            break;
        }
        if (ticks_to_wait == 0) {
            result = event_group->bits;
            pthread_mutex_unlock(&event_group->lock);
            return result;
        }
        if (ticks_to_wait == portMAX_DELAY) {
            pthread_cond_wait(&event_group->cond, &event_group->lock);
            continue;
        }
        int wait_result = pthread_cond_timedwait(&event_group->cond,
                                                 &event_group->lock, &deadline);
        if (wait_result == ETIMEDOUT) {
            struct timespec now;

            if (deadline_set) {
                clock_gettime(CLOCK_REALTIME, &now);
                if (now.tv_sec > deadline.tv_sec ||
                        (now.tv_sec == deadline.tv_sec &&
                         now.tv_nsec >= deadline.tv_nsec)) {
                    result = event_group->bits;
                    pthread_mutex_unlock(&event_group->lock);
                    return result;
                }
            }
        }
    }
    result = event_group->bits;
    if (clear_on_exit) {
        event_group->bits &= ~bits_to_wait_for;
    }
    pthread_mutex_unlock(&event_group->lock);
    return result;
}

/* ----------------------------------------------------------------- tasks */

static pthread_once_t s_task_key_once = PTHREAD_ONCE_INIT;
static pthread_key_t s_task_key;
static pthread_mutex_t s_task_lock = PTHREAD_MUTEX_INITIALIZER;
static struct host_task *s_tasks;

static void task_key_init(void)
{
    pthread_key_create(&s_task_key, NULL);
}

static void *task_trampoline(void *context)
{
    struct host_task *task = context;

    pthread_once(&s_task_key_once, task_key_init);
    pthread_setspecific(s_task_key, task);
    if (task->entry) {
        task->entry(task->arg);
    }
    pthread_mutex_lock(&s_task_lock);
    task->exited = true;
    pthread_mutex_unlock(&s_task_lock);
    return NULL;
}

host_task_handle_t host_task_spawn(TaskFunction_t entry, void *arg, const char *name)
{
    struct host_task *task;

    if (!entry || !host_alloc_may_allocate()) {
        return NULL;
    }
    task = calloc(1, sizeof(*task));
    if (!task) {
        return NULL;
    }
    task->entry = entry;
    task->arg = arg;
    task->name = name;
    if (pthread_create(&task->thread, NULL, task_trampoline, task) != 0) {
        free(task);
        return NULL;
    }
    pthread_mutex_lock(&s_task_lock);
    task->next = s_tasks;
    s_tasks = task;
    pthread_mutex_unlock(&s_task_lock);
    bump(&s_task_live, 1);
    bump(&s_task_spawned, 1);
    return task;
}

void host_task_self_delete(void)
{
    struct host_task *task;

    pthread_once(&s_task_key_once, task_key_init);
    task = pthread_getspecific(s_task_key);
    if (task) {
        pthread_mutex_lock(&s_task_lock);
        task->exited = true;
        pthread_mutex_unlock(&s_task_lock);
    }
    pthread_exit(NULL);
}

static void task_release(struct host_task *task)
{
    pthread_join(task->thread, NULL);
    free(task);
    bump(&s_task_live, -1);
}

void host_task_join(host_task_handle_t task)
{
    struct host_task **slot;

    if (!task) {
        return;
    }
    pthread_mutex_lock(&s_task_lock);
    for (slot = &s_tasks; *slot; slot = &(*slot)->next) {
        if (*slot == task) {
            *slot = task->next;
            break;
        }
    }
    pthread_mutex_unlock(&s_task_lock);
    task_release(task);
}

void host_task_join_all(void)
{
    struct host_task *task;

    pthread_mutex_lock(&s_task_lock);
    task = s_tasks;
    s_tasks = NULL;
    pthread_mutex_unlock(&s_task_lock);
    while (task) {
        struct host_task *next = task->next;

        task_release(task);
        task = next;
    }
}

bool host_task_exited(host_task_handle_t task)
{
    bool exited;

    if (!task) {
        return false;
    }
    pthread_mutex_lock(&s_task_lock);
    exited = task->exited;
    pthread_mutex_unlock(&s_task_lock);
    return exited;
}

void host_log_noop(const char *tag, const char *format, ...)
{
    (void)tag;
    (void)format;
}

const char *esp_err_to_name(esp_err_t err)
{
    switch (err) {
    case ESP_OK:
        return "ESP_OK";
    case ESP_FAIL:
        return "ESP_FAIL";
    case ESP_ERR_NO_MEM:
        return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG:
        return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE:
        return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_TIMEOUT:
        return "ESP_ERR_TIMEOUT";
    default:
        return "ESP_ERR_UNKNOWN";
    }
}
