#pragma once

#include "FreeRTOS.h"

/* Opaque pthread-backed event group implemented in host_sync.c. The bounded
 * response mailbox signals completed responses with it. */
typedef struct host_event_group *EventGroupHandle_t;
typedef uint32_t EventBits_t;

EventGroupHandle_t xEventGroupCreate(void);
void vEventGroupDelete(EventGroupHandle_t event_group);
EventBits_t xEventGroupSetBits(EventGroupHandle_t event_group, EventBits_t bits);
EventBits_t xEventGroupClearBits(EventGroupHandle_t event_group, EventBits_t bits);
EventBits_t xEventGroupWaitBits(EventGroupHandle_t event_group,
                                EventBits_t bits_to_wait_for,
                                BaseType_t clear_on_exit,
                                BaseType_t wait_for_all_bits,
                                TickType_t ticks_to_wait);
