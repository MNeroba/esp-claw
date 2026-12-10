#pragma once

/* Host-only type stub: CORE-03 extracts production core definitions that
 * mention the response-ready event group but never create or wait on one. */
#include <freertos/FreeRTOS.h>

typedef struct host_event_group *EventGroupHandle_t;
typedef uint32_t EventBits_t;
