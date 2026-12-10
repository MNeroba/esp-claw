#pragma once

/* Minimal FreeRTOS surface for the store's recursive mutex and the pin
 * registry's short critical sections. The host test implements the recursive
 * semaphore with a POSIX recursive mutex and maps portMUX to a plain mutex, so
 * an unbalanced enter/exit pair deadlocks instead of silently passing. */
#include <pthread.h>
#include <stdint.h>

typedef uint32_t TickType_t;
typedef int BaseType_t;

#define portMAX_DELAY 0xffffffffu

typedef struct {
    pthread_mutex_t lock;
} portMUX_TYPE;

#define portMUX_INITIALIZER_UNLOCKED { .lock = PTHREAD_MUTEX_INITIALIZER }
#define portENTER_CRITICAL(mux) ((void)pthread_mutex_lock(&(mux)->lock))
#define portEXIT_CRITICAL(mux) ((void)pthread_mutex_unlock(&(mux)->lock))
