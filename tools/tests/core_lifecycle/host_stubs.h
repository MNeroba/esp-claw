#pragma once

#include <stddef.h>

/* Recording doubles for dependencies of the extracted claw_core lifecycle. */

void mock_pins_reset(void);
size_t mock_pins_released_count(void);
const char *mock_pins_released_at(size_t index);
size_t mock_pins_overflow_count(void);

void mock_llm_reset(void);
size_t mock_llm_runtime_deinit_count(void);
const void *mock_llm_runtime_last_deinitialized(void);
