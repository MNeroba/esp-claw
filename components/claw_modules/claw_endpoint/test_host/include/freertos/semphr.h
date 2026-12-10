#pragma once

/* Host adapter for the recursive mutex used by the attachment store.
 * The device build uses the real FreeRTOS semaphore API; this shim keeps the
 * production locking code unchanged and lets host tests exercise it with a
 * pthread recursive mutex. No task or ISR behavior is simulated. */
#include <pthread.h>
#include <stdlib.h>

#include "FreeRTOS.h"

typedef struct {
    pthread_mutex_t mutex;
} host_semaphore_t;

typedef host_semaphore_t *SemaphoreHandle_t;

static inline SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void)
{
    host_semaphore_t *semaphore = calloc(1, sizeof(*semaphore));
    pthread_mutexattr_t attributes;

    if (!semaphore) return NULL;
    if (pthread_mutexattr_init(&attributes) != 0) {
        free(semaphore);
        return NULL;
    }
    (void)pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE);
    if (pthread_mutex_init(&semaphore->mutex, &attributes) != 0) {
        pthread_mutexattr_destroy(&attributes);
        free(semaphore);
        return NULL;
    }
    pthread_mutexattr_destroy(&attributes);
    return semaphore;
}

static inline BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t semaphore,
                                                 TickType_t ticks)
{
    (void)ticks;
    return semaphore && pthread_mutex_lock(&semaphore->mutex) == 0
           ? pdTRUE : pdFALSE;
}

static inline BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t semaphore)
{
    return semaphore && pthread_mutex_unlock(&semaphore->mutex) == 0
           ? pdTRUE : pdFALSE;
}

static inline void vSemaphoreDelete(SemaphoreHandle_t semaphore)
{
    if (!semaphore) return;
    pthread_mutex_destroy(&semaphore->mutex);
    free(semaphore);
}
