/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 *
 * Optional production-LLM checkpoints. The firmware HTTP diagnostics component
 * provides the strong implementation; host/test builds use the weak no-op.
 */
#pragma once

#include <stdint.h>

#if defined(__GNUC__)
__attribute__((weak))
#endif
void claw_llm_diag_checkpoint(uint32_t stage, uint32_t detail);
