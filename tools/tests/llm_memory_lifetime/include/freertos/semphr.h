#pragma once

/* Host-only type stub: the CORE-03 regression compiles production core
 * definitions that mention semaphore handles but never call FreeRTOS. */
#include <freertos/FreeRTOS.h>

typedef void *SemaphoreHandle_t;

/* Host-only recursive-mutex stubs for the attachment store; no actual
 * concurrency is exercised by this transport test. */
static inline SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void) {
    return (SemaphoreHandle_t)(uintptr_t)1;
}
static inline int xSemaphoreTakeRecursive(SemaphoreHandle_t sem, uint32_t wait) {
    (void)sem; (void)wait; return 1;
}
static inline int xSemaphoreGiveRecursive(SemaphoreHandle_t sem) {
    (void)sem; return 1;
}
