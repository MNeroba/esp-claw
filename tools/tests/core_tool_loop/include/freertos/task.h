#pragma once

#include "FreeRTOS.h"

typedef void *TaskHandle_t;
typedef void (*TaskFunction_t)(void *);

/* Real monotonic milliseconds, implemented in host_sync.c. */
TickType_t xTaskGetTickCount(void);

/* Declared for the production agent-loop syntax check; the tool-loop
 * regression never deletes a task. */
void vTaskDelete(TaskHandle_t task);
