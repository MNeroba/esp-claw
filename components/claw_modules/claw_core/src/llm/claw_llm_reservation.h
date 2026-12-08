/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 *
 * One compact reservation for memory-heavy LLM/Vision operations. The
 * recursive mutex allows a Vision tool call made by the already-reserved
 * agent-loop task; unrelated tasks fail/queue instead of deadlocking.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

esp_err_t claw_llm_heavy_acquire(uint32_t timeout_ms);
void claw_llm_heavy_release(void);
bool claw_llm_heavy_owned_by_current_task(void);
