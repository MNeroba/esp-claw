/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* pthread-backed subset of the FreeRTOS API used by the extracted claw_core
 * cancellation gate and bounded response mailbox.
 *
 * Only what those production paths touch is implemented: mutex/binary/counting
 * semaphores and one event group, with real monotonic millisecond ticks. The
 * host harness never creates a task or queue. */
#define _POSIX_C_SOURCE 200809L

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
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

static void deadline_after(TickType_t ticks, struct timespec *deadline)
{
    clock_gettime(CLOCK_REALTIME, deadline);
    deadline->tv_sec += (time_t)(ticks / 1000u);
    deadline->tv_nsec += (long)(ticks % 1000u) * 1000000L;
    if (deadline->tv_nsec >= 1000000000L) {
        deadline->tv_sec++;
        deadline->tv_nsec -= 1000000000L;
    }
}

TickType_t xTaskGetTickCount(void)
{
    struct timespec now;

    clock_gettime(CLOCK_MONOTONIC, &now);
    return (TickType_t)((uint64_t)now.tv_sec * 1000u +
                        (uint64_t)now.tv_nsec / 1000000u);
}

static SemaphoreHandle_t semaphore_create(int max_count, int initial_count)
{
    struct host_sem *semaphore = calloc(1, sizeof(*semaphore));

    if (!semaphore) {
        return NULL;
    }
    if (pthread_mutex_init(&semaphore->lock, NULL) != 0) {
        free(semaphore);
        return NULL;
    }
    if (pthread_cond_init(&semaphore->cond, NULL) != 0) {
        pthread_mutex_destroy(&semaphore->lock);
        free(semaphore);
        return NULL;
    }
    semaphore->count = initial_count;
    semaphore->max_count = max_count;
    return semaphore;
}

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    return semaphore_create(1, 1);
}

SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    return semaphore_create(1, 0);
}

SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t max_count,
                                           UBaseType_t initial_count)
{
    return semaphore_create((int)max_count, (int)initial_count);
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
    struct timespec deadline;
    bool timed = ticks_to_wait != portMAX_DELAY && ticks_to_wait != 0;
    bool immediate = ticks_to_wait == 0;

    if (!semaphore) {
        return pdFALSE;
    }
    if (timed) {
        deadline_after(ticks_to_wait, &deadline);
    }
    pthread_mutex_lock(&semaphore->lock);
    while (semaphore->count == 0) {
        if (immediate) {
            pthread_mutex_unlock(&semaphore->lock);
            return pdFALSE;
        }
        if (timed) {
            int result = pthread_cond_timedwait(&semaphore->cond,
                                                &semaphore->lock, &deadline);

            if (result == ETIMEDOUT && semaphore->count == 0) {
                pthread_mutex_unlock(&semaphore->lock);
                return pdFALSE;
            }
        } else {
            pthread_cond_wait(&semaphore->cond, &semaphore->lock);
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
    bool timed = ticks_to_wait != portMAX_DELAY && ticks_to_wait != 0;

    if (!event_group) {
        return 0;
    }
    if (timed) {
        deadline_after(ticks_to_wait, &deadline);
    }
    pthread_mutex_lock(&event_group->lock);
    for (;;) {
        EventBits_t matched = event_group->bits & bits_to_wait_for;
        bool ready = wait_for_all_bits ? (matched == bits_to_wait_for)
                                       : (matched != 0);

        if (ready) {
            break;
        }
        if (ticks_to_wait == 0) {
            result = event_group->bits;
            pthread_mutex_unlock(&event_group->lock);
            return result;
        }
        if (timed) {
            int wait_result = pthread_cond_timedwait(&event_group->cond,
                                                     &event_group->lock,
                                                     &deadline);

            if (wait_result == ETIMEDOUT &&
                    (event_group->bits & bits_to_wait_for) == 0) {
                result = event_group->bits;
                pthread_mutex_unlock(&event_group->lock);
                return result;
            }
        } else {
            pthread_cond_wait(&event_group->cond, &event_group->lock);
        }
    }
    result = event_group->bits;
    if (clear_on_exit) {
        event_group->bits &= ~bits_to_wait_for;
    }
    pthread_mutex_unlock(&event_group->lock);
    return result;
}
