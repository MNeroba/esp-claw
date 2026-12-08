/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_runtime_diag.h"

#include "http_server.h"

#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"

RTC_NOINIT_ATTR static http_server_runtime_diag_t s_diag;

static void ensure_initialized(void)
{
    if (s_diag.magic == HTTP_SERVER_DIAG_MAGIC) return;
    memset(&s_diag, 0, sizeof(s_diag));
    s_diag.magic = HTTP_SERVER_DIAG_MAGIC;
    s_diag.reset_reason = (uint32_t)esp_reset_reason();
}

void http_server_diag_mark(uint32_t stage, uint32_t detail)
{
    http_server_runtime_diag_mark(stage, detail);
}

void http_server_runtime_diag_mark(uint32_t stage, uint32_t detail)
{
    ensure_initialized();
    s_diag.sequence++;
    s_diag.reset_reason = (uint32_t)esp_reset_reason();
    s_diag.stage = stage;
    s_diag.detail = detail;
    s_diag.free_internal = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    s_diag.minimum_internal = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    s_diag.free_psram = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    s_diag.uptime_ms = (uint32_t)(esp_timer_get_time() / 1000);
}

void http_server_runtime_diag_note_alloc_failure(size_t size, uint32_t tag)
{
    ensure_initialized();
    if (s_diag.alloc_failures != UINT32_MAX) s_diag.alloc_failures++;
    s_diag.last_alloc_size = (uint32_t)(size > UINT32_MAX ? UINT32_MAX : size);
    s_diag.last_alloc_tag = tag;
}

void http_server_runtime_diag_snapshot(http_server_runtime_diag_t *out)
{
    if (!out) return;
    ensure_initialized();
    *out = s_diag;
}
