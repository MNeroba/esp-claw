/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"

#define CLAW_CONTEXT_TARGET_DEFAULT 16384U
#define CLAW_CONTEXT_TARGET_MIN 4096U
#define CLAW_CONTEXT_TARGET_MAX 131072U
#define CLAW_CONTEXT_DEFAULT_OUTPUT 8192U
#define CLAW_CONTEXT_MIN_OUTPUT 256U
#define CLAW_CONTEXT_IMAGE_RESERVE 2048U

/* 0 disables the optional guard. All nonzero targets are bounded. */
bool claw_context_budget_parse(const char *text, uint32_t *target);
/* Allocation-free estimate, not the provider's tokenizer. No message is
 * removed or modified. On success, out_output is the effective output cap;
 * on failure, callers must not send a partially fitted request. */
bool claw_context_budget_fit(uint32_t target, uint32_t configured_output,
                             uint32_t requested_output, const char *system_prompt,
                             const cJSON *messages, const char *tools_json,
                             const cJSON *image_input, uint32_t *out_input,
                             uint32_t *out_output);
