/* SPDX-License-Identifier: Apache-2.0 */
/* Host fixture for RGB-02: real Lua VM, production LED Lua bindings and the real
 * hardware registry; only the LED SDK and the thin lease wrapper are faked. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "claw_hw_registry.h"
#include "lua.h"

typedef struct {
    unsigned creates;
    unsigned delete_calls;
    unsigned delete_successes;
    unsigned release_calls;
    unsigned release_successes;
    unsigned live;
} host_fixture_counters_t;

void host_fixture_init(claw_hw_registry_handle_t registry);
const host_fixture_counters_t *host_fixture_counters(void);
void host_fixture_reset(void);
void host_fixture_fail_new(bool fail);
void host_fixture_fail_delete(bool fail);
void host_fixture_fail_release(bool fail);
unsigned host_fixture_log_count(char level);
void host_fixture_invoke_exit_cleanup(void);
bool host_fixture_gpio_claimed(int gpio);
lua_State *host_fixture_lua_new(void);
void host_fixture_lua_close(lua_State *L);
