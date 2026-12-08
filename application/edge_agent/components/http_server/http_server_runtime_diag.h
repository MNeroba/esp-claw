/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 *
 * Small RTC-backed breadcrumb ring used to identify the last HTTP/LLM stage
 * before a panic/reset. It never allocates and never starts a task.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#define HTTP_SERVER_DIAG_MAGIC 0x45534331u
#define HTTP_SERVER_DIAG_NO_VALUE UINT32_MAX

enum {
    HTTP_SERVER_DIAG_STAGE_BOOT = 1,
    HTTP_SERVER_DIAG_STAGE_JSON_SEND = 10,
    HTTP_SERVER_DIAG_STAGE_JSON_SENT = 11,
    HTTP_SERVER_DIAG_STAGE_JSON_PARSE = 20,
    HTTP_SERVER_DIAG_STAGE_JSON_PARSED = 21,
    HTTP_SERVER_DIAG_STAGE_LLM_TEST_START = 30,
    HTTP_SERVER_DIAG_STAGE_LLM_TEST_DONE = 31,
};

typedef struct {
    uint32_t magic;
    uint32_t sequence;
    uint32_t stage;
    uint32_t detail;
    uint32_t alloc_failures;
    uint32_t last_alloc_size;
    uint32_t last_alloc_tag;
    uint32_t free_internal;
    uint32_t minimum_internal;
    uint32_t free_psram;
    uint32_t uptime_ms;
    uint32_t reset_reason;
} http_server_runtime_diag_t;

void http_server_runtime_diag_mark(uint32_t stage, uint32_t detail);
void http_server_runtime_diag_note_alloc_failure(size_t size, uint32_t tag);
void http_server_runtime_diag_snapshot(http_server_runtime_diag_t *out);
