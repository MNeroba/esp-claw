#pragma once

/* Minimal host FreeRTOS subset for the CORE-01/CORE-02 tool-loop regression.
 * Ticks are real monotonic milliseconds so production deadline arithmetic in
 * the response mailbox is exercised unchanged. */
#include <stdint.h>

typedef uint32_t TickType_t;
typedef int BaseType_t;
typedef unsigned int UBaseType_t;

#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define pdFAIL 0
#define portMAX_DELAY 0xffffffffu
