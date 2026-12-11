#pragma once

/* Host FreeRTOS subset for the CORE-06/CORE-07 core lifecycle regression.
 * Ticks are real monotonic milliseconds (see host_freertos.c) so the
 * production stop/destroy deadline arithmetic is exercised unchanged. */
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
#define tskNO_AFFINITY ((BaseType_t)0x7fffffff)
