/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>

#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

int luaopen_led_strip(lua_State *L);
esp_err_t lua_module_led_strip_register(void);

#ifdef LUA_MODULE_LED_STRIP_HOST_TEST
/* Host-test only: clear module-owned orphan records after all fakes report the
 * resources released. Never compiled into firmware. */
void lua_module_led_strip_test_reset(void);
size_t lua_module_led_strip_test_orphan_count(void);
size_t lua_module_led_strip_test_max_recovery_attempts(void);
#endif

#ifdef __cplusplus
}
#endif
