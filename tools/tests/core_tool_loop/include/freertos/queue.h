#pragma once

#include "FreeRTOS.h"

/* Type-only stub: the tool-loop regression never creates or receives from a
 * request queue, but the production agent loop is syntax-checked against this
 * header tree. */
typedef struct host_queue *QueueHandle_t;

BaseType_t xQueueReceive(QueueHandle_t queue, void *item, TickType_t ticks_to_wait);
