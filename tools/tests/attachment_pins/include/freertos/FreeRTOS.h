#pragma once

/* Minimal FreeRTOS surface for the pin registry. The production module uses a
 * portMUX critical section for short bookkeeping only; the host maps it to a
 * non-recursive pthread mutex so unbalanced enter/exit pairs deadlock instead
 * of silently passing. */
#include <pthread.h>

typedef struct {
    pthread_mutex_t lock;
} portMUX_TYPE;

#define portMUX_INITIALIZER_UNLOCKED { .lock = PTHREAD_MUTEX_INITIALIZER }
#define portENTER_CRITICAL(mux) ((void)pthread_mutex_lock(&(mux)->lock))
#define portEXIT_CRITICAL(mux) ((void)pthread_mutex_unlock(&(mux)->lock))
