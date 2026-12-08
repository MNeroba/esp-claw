/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "llm/claw_llm_reservation.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static SemaphoreHandle_t s_heavy_mutex;
static portMUX_TYPE s_init_lock = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t s_owner;
static uint32_t s_refcount;

static esp_err_t ensure_mutex(void)
{
    if (s_heavy_mutex) return ESP_OK;
    taskENTER_CRITICAL(&s_init_lock);
    if (!s_heavy_mutex) {
        s_heavy_mutex = xSemaphoreCreateRecursiveMutex();
    }
    taskEXIT_CRITICAL(&s_init_lock);
    return s_heavy_mutex ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t claw_llm_heavy_acquire(uint32_t timeout_ms)
{
    esp_err_t err = ensure_mutex();
    if (err != ESP_OK) return err;
    TickType_t ticks = timeout_ms == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    if (xSemaphoreTakeRecursive(s_heavy_mutex, ticks) != pdTRUE) return ESP_ERR_TIMEOUT;
    s_owner = xTaskGetCurrentTaskHandle();
    s_refcount++;
    return ESP_OK;
}

void claw_llm_heavy_release(void)
{
    if (!s_heavy_mutex) return;
    if (s_owner == xTaskGetCurrentTaskHandle() && s_refcount > 0) {
        s_refcount--;
        if (s_refcount == 0) s_owner = NULL;
        xSemaphoreGiveRecursive(s_heavy_mutex);
    }
}

bool claw_llm_heavy_owned_by_current_task(void)
{
    return s_owner == xTaskGetCurrentTaskHandle();
}
