/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* Dependency boundary for the extracted claw_core lifecycle translation
 * units. Everything here is a test double: the production functions under
 * test are compiled verbatim from claw_core.c / claw_core_messages.c /
 * claw_core_control.c / claw_core_llm.c. */
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "claw_core_internal.h"
#include "claw_task.h"
#include "host_alloc.h"
#include "host_freertos.h"
#include "host_stubs.h"
#include "mock_worker.h"

/* ------------------------------------------------------ tracked strings */

char *claw_utils_string_dup(const char *text)
{
    return host_tracked_strdup(text);
}

/* --------------------------------------------------- attachment pin shim */

#define MOCK_MAX_RELEASED_PINS 64

static char s_released_pins[MOCK_MAX_RELEASED_PINS][128];
static size_t s_released_pin_count;
static size_t s_released_pin_overflow;

int claw_utils_file_pin_release(const char *path)
{
    if (!path) {
        return -1;
    }
    if (s_released_pin_count >= MOCK_MAX_RELEASED_PINS) {
        s_released_pin_overflow++;
        return 0;
    }
    snprintf(s_released_pins[s_released_pin_count],
             sizeof(s_released_pins[s_released_pin_count]), "%s", path);
    s_released_pin_count++;
    return 0;
}

void mock_pins_reset(void)
{
    s_released_pin_count = 0;
    s_released_pin_overflow = 0;
}

size_t mock_pins_released_count(void)
{
    return s_released_pin_count;
}

const char *mock_pins_released_at(size_t index)
{
    if (index >= s_released_pin_count) {
        return NULL;
    }
    return s_released_pins[index];
}

size_t mock_pins_overflow_count(void)
{
    return s_released_pin_overflow;
}

/* ------------------------------------------------------- misc production */

void claw_core_check_timezone(void)
{
}

static size_t s_llm_runtime_deinit_count;
static const void *s_llm_runtime_last;

void claw_llm_runtime_deinit(claw_llm_runtime_t *runtime)
{
    s_llm_runtime_deinit_count++;
    s_llm_runtime_last = runtime;
}

size_t mock_llm_runtime_deinit_count(void)
{
    return s_llm_runtime_deinit_count;
}

const void *mock_llm_runtime_last_deinitialized(void)
{
    return s_llm_runtime_last;
}

void mock_llm_reset(void)
{
    s_llm_runtime_deinit_count = 0;
    s_llm_runtime_last = NULL;
}

/* ------------------------------------------------------------- task shim */

BaseType_t claw_task_create(const claw_task_config_t *config,
                            TaskFunction_t task_func,
                            void *arg,
                            TaskHandle_t *task_handle)
{
    host_task_handle_t task;

    if (task_handle) {
        *task_handle = NULL;
    }
    if (!config || !task_func || !task_handle) {
        return pdFAIL;
    }
    task = host_task_spawn(task_func, arg, config->name);
    if (!task) {
        return pdFAIL;
    }
    *task_handle = (TaskHandle_t)task;
    return pdPASS;
}

void claw_task_delete(TaskHandle_t task_handle)
{
    if (!task_handle) {
        /* FreeRTOS semantics: delete the calling task. */
        host_task_self_delete();
        return;
    }
    /* The production worker only self-deletes; a non-NULL delete is treated as
     * a synchronous join so the host test cannot leak the pthread. */
    host_task_join((host_task_handle_t)task_handle);
}
