/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 *
 * Small RTC-backed breadcrumbs for reset/panic/OOM diagnostics. No allocation,
 * no task, no flash access from the failure callback.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#define HTTP_SERVER_DIAG_MAGIC 0x45534332u

enum {
    HTTP_SERVER_DIAG_STAGE_BOOT = 1,
    HTTP_SERVER_DIAG_STAGE_JSON_SEND = 10,
    HTTP_SERVER_DIAG_STAGE_JSON_SENT = 11,
    HTTP_SERVER_DIAG_STAGE_JSON_PARSE = 20,
    HTTP_SERVER_DIAG_STAGE_JSON_PARSED = 21,
    HTTP_SERVER_DIAG_STAGE_LLM_TEST_START = 30,
    HTTP_SERVER_DIAG_STAGE_LLM_TEST_DONE = 31,
    HTTP_SERVER_DIAG_STAGE_LLM_CONTEXT = 40,
    HTTP_SERVER_DIAG_STAGE_LLM_SERIALIZE = 41,
    HTTP_SERVER_DIAG_STAGE_LLM_TLS = 42,
    HTTP_SERVER_DIAG_STAGE_LLM_RESPONSE = 43,
    HTTP_SERVER_DIAG_STAGE_LLM_PARSE = 44,
    HTTP_SERVER_DIAG_STAGE_TOOL_EXEC = 45,
    HTTP_SERVER_DIAG_STAGE_VISION = 46,
    HTTP_SERVER_DIAG_STAGE_AUTOMATION = 47,
};

typedef struct {
    uint32_t sequence;
    uint32_t stage;
    uint32_t detail;
    uint32_t alloc_failures;
    uint32_t last_alloc_size;
    uint32_t last_alloc_caps;
    uint32_t last_alloc_tag;
    uint32_t free_internal;
    uint32_t minimum_internal;
    uint32_t free_psram;
    uint32_t minimum_psram;
    uint32_t largest_internal;
    uint32_t largest_psram;
    uint32_t free_dma;
    uint32_t largest_dma;
    uint32_t uptime_ms;
    uint32_t reset_reason;
} http_server_diag_boot_t;

typedef struct {
    uint32_t magic;
    uint32_t boot_sequence;
    http_server_diag_boot_t current;
    http_server_diag_boot_t previous;
} http_server_runtime_diag_t;

/** Rotate current -> previous at boot before recording new breadcrumbs. */
void http_server_diag_boot(void);
/** Record the last HTTP/LLM stage; task context only. */
void http_server_runtime_diag_mark(uint32_t stage, uint32_t detail);
/** Record a targeted allocation failure; safe from any task context. */
void http_server_runtime_diag_note_alloc_failure(size_t size, uint32_t caps, uint32_t tag);
/** Enrich the last failure with a subsystem tag without counting it twice. */
void http_server_runtime_diag_note_alloc_tag(uint32_t tag);
/** Register the global heap failure callback. */
void http_server_diag_register_oom_hook(void);
/** Copy current and previous boot snapshots. */
void http_server_runtime_diag_snapshot(http_server_runtime_diag_t *out);
/** Read the current boot allocation-failure counter without copying a full snapshot. */
uint32_t http_server_runtime_diag_alloc_failures(void);
