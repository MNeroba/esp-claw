#pragma once

/* Host-only type stub: the CORE-03 regression compiles production core
 * definitions that mention task handles but never call FreeRTOS. */
#include <freertos/FreeRTOS.h>

typedef void *TaskHandle_t;

void vTaskDelay(TickType_t ticks);
