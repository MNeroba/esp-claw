#pragma once

/* Host-only type stub: the CORE-03 regression compiles production core
 * definitions that mention semaphore handles but never call FreeRTOS. */
#include <freertos/FreeRTOS.h>

typedef void *SemaphoreHandle_t;
