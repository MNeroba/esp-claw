/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* pthread-backed subset of the FreeRTOS synchronization API.
 *
 * Ticks are real monotonic milliseconds so the production deadline arithmetic
 * in claw_core_response_receive_for is tested, not simulated away. */
#define _POSIX_C_SOURCE 200809L

#include "host_freertos.h"

#include "esp_err.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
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

static SemaphoreHandle_t create_sem(int max_count, int initial_count)
{
    struct host_sem *sem = calloc(1, sizeof(*sem));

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

EventGroupHandle_t xEventGroupCreate(void)
{
    struct host_event_group *group = calloc(1, sizeof(*group));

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
