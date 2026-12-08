/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_runtime_diag.h"

#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

RTC_NOINIT_ATTR static http_server_runtime_diag_t s_diag;
static portMUX_TYPE s_diag_lock = portMUX_INITIALIZER_UNLOCKED;

static void fill_live_counters(http_server_diag_boot_t *out)
{
    out->free_internal = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    out->minimum_internal = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    out->free_psram = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    out->minimum_psram = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
    out->largest_internal = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    out->largest_psram = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    out->free_dma = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_DMA);
    out->largest_dma = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_DMA);
    out->uptime_ms = (uint32_t)(esp_timer_get_time() / 1000);
    out->reset_reason = (uint32_t)esp_reset_reason();
}

void http_server_diag_boot(void)
{
    http_server_diag_boot_t live = {0};
    fill_live_counters(&live);
    taskENTER_CRITICAL(&s_diag_lock);
    if (s_diag.magic == HTTP_SERVER_DIAG_MAGIC) {
        s_diag.previous = s_diag.current;
        s_diag.boot_sequence++;
    } else {
        memset(&s_diag, 0, sizeof(s_diag));
        s_diag.magic = HTTP_SERVER_DIAG_MAGIC;
    }
    s_diag.current = live;
    taskEXIT_CRITICAL(&s_diag_lock);
}

void http_server_runtime_diag_mark(uint32_t stage, uint32_t detail)
{
    http_server_diag_boot_t live = {0};
    fill_live_counters(&live);
    taskENTER_CRITICAL(&s_diag_lock);
    if (s_diag.magic != HTTP_SERVER_DIAG_MAGIC) {
        memset(&s_diag, 0, sizeof(s_diag));
        s_diag.magic = HTTP_SERVER_DIAG_MAGIC;
    }
    s_diag.current.sequence++;
    s_diag.current.stage = stage;
    s_diag.current.detail = detail;
    s_diag.current.free_internal = live.free_internal;
    s_diag.current.minimum_internal = live.minimum_internal;
    s_diag.current.free_psram = live.free_psram;
    s_diag.current.minimum_psram = live.minimum_psram;
    s_diag.current.largest_internal = live.largest_internal;
    s_diag.current.largest_psram = live.largest_psram;
    s_diag.current.free_dma = live.free_dma;
    s_diag.current.largest_dma = live.largest_dma;
    s_diag.current.uptime_ms = live.uptime_ms;
    s_diag.current.reset_reason = live.reset_reason;
    taskEXIT_CRITICAL(&s_diag_lock);
}

IRAM_ATTR void http_server_runtime_diag_note_alloc_failure(size_t size, uint32_t caps, uint32_t tag)
{
    if (s_diag.magic != HTTP_SERVER_DIAG_MAGIC) return;
    __atomic_add_fetch(&s_diag.current.alloc_failures, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&s_diag.current.last_alloc_size,
                     (uint32_t)(size > UINT32_MAX ? UINT32_MAX : size), __ATOMIC_RELAXED);
    __atomic_store_n(&s_diag.current.last_alloc_caps, caps, __ATOMIC_RELAXED);
    __atomic_store_n(&s_diag.current.last_alloc_tag, tag, __ATOMIC_RELAXED);
}

void http_server_runtime_diag_note_alloc_tag(uint32_t tag)
{
    if (s_diag.magic != HTTP_SERVER_DIAG_MAGIC) return;
    __atomic_store_n(&s_diag.current.last_alloc_tag, tag, __ATOMIC_RELAXED);
}

uint32_t http_server_runtime_diag_alloc_failures(void)
{
    if (s_diag.magic != HTTP_SERVER_DIAG_MAGIC) return 0;
    return __atomic_load_n(&s_diag.current.alloc_failures, __ATOMIC_RELAXED);
}

void http_server_runtime_diag_snapshot(http_server_runtime_diag_t *out)
{
    if (!out) return;
    taskENTER_CRITICAL(&s_diag_lock);
    *out = s_diag;
    taskEXIT_CRITICAL(&s_diag_lock);
}

/* IRAM-only: no logging, allocation, flash access or blocking. The function
 * name pointer may live in flash, so it is deliberately not dereferenced. */
static void IRAM_ATTR failed_alloc_cb(size_t size, uint32_t caps, const char *function_name)
{
    (void)function_name;
    if (s_diag.magic != HTTP_SERVER_DIAG_MAGIC) return;
    http_server_runtime_diag_note_alloc_failure(size, caps, 0);
}

void http_server_diag_register_oom_hook(void)
{
    (void)heap_caps_register_failed_alloc_callback(failed_alloc_cb);
}

void http_server_diag_mark(uint32_t stage, uint32_t detail)
{
    http_server_runtime_diag_mark(stage, detail);
}

/* Strong implementation for the weak core checkpoint hook. RTC writes are
 * short critical sections and never allocate. */
void claw_llm_diag_checkpoint(uint32_t stage, uint32_t detail)
{
    http_server_runtime_diag_mark(stage, detail);
}
