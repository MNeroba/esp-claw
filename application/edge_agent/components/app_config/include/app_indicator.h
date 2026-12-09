/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define APP_INDICATOR_CONFIG_LEN 80
#define APP_INDICATOR_DEFAULT "1,off,10,22c55e,ffffff,ef4444,22c55e,38bdf8,2563eb,a855f7,f59e0b"

typedef enum {
    APP_INDICATOR_OFF = 0,
    APP_INDICATOR_AUTO,
    APP_INDICATOR_MANUAL,
} app_indicator_mode_t;

typedef enum {
    APP_INDICATOR_BOOT = 0,
    APP_INDICATOR_OFFLINE,
    APP_INDICATOR_IDLE,
    APP_INDICATOR_CONTEXT,
    APP_INDICATOR_LLM,
    APP_INDICATOR_TOOL,
    APP_INDICATOR_ERROR,
    APP_INDICATOR_PHASE_COUNT,
} app_indicator_phase_t;

typedef struct {
    app_indicator_mode_t mode;
    uint8_t brightness;
    uint32_t manual_rgb;
    uint32_t palette[APP_INDICATOR_PHASE_COUNT];
} app_indicator_config_t;

typedef enum {
    APP_INDICATOR_RESULT_OFF = 0,
    APP_INDICATOR_RESULT_OK,
    APP_INDICATOR_RESULT_CONFLICT,
    APP_INDICATOR_RESULT_ERROR,
    APP_INDICATOR_RESULT_CONFIG_ERROR,
    APP_INDICATOR_RESULT_PENDING,
} app_indicator_result_t;

typedef struct {
    bool supported;
    bool owned;
    bool rgb_known;
    app_indicator_phase_t phase;
    app_indicator_result_t result;
    uint32_t rgb;
} app_indicator_status_t;

/* Versioned, fixed-field ASCII config. Invalid input leaves out unchanged. */
bool app_indicator_parse(const char *text, app_indicator_config_t *out);
uint32_t app_indicator_target_rgb(const app_indicator_config_t *config, app_indicator_phase_t phase);
const char *app_indicator_phase_name(app_indicator_phase_t phase);
const char *app_indicator_result_name(app_indicator_result_t result);
