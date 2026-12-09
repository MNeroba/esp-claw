/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

/* Lua-facing constants shared by the screen and no-screen implementations. */
#define LUA_MODULE_LVGL_NAME "lvgl"
#define LUA_MODULE_LVGL_DEFAULT_BUFFER_LINES 40
#define LUA_MODULE_LVGL_DEFAULT_TICK_MS 5
#define LUA_MODULE_LVGL_DEFAULT_TASK_PERIOD_MS 10
#define LUA_MODULE_LVGL_PANEL_IF_IO 0
#define LUA_MODULE_LVGL_PANEL_IF_RGB 1
#define LUA_MODULE_LVGL_PANEL_IF_MIPI_DSI 2
#define LUA_MODULE_LVGL_PATH_MAX 256
#define LUA_LVGL_FONT_MT "lvgl.font"
