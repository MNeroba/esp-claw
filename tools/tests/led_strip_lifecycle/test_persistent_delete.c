/* SPDX-License-Identifier: Apache-2.0 */
/* RGB-02 stable boundary: persistent driver-delete failure. The orphan record
 * stays in module-owned storage, the GPIO lease stays held, and automatic delete
 * attempts stop at the documented bound instead of retrying forever. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "host_fixture.h"
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
#include "lua_module_led_strip.h"

static void run(lua_State *L, const char *code)
{
    if (luaL_dostring(L, code) != LUA_OK) {
        fprintf(stderr, "Lua error: %s\n", lua_tostring(L, -1));
        assert(0);
    }
}

static void run_fails(lua_State *L, const char *code, const char *fragment)
{
    int base = lua_gettop(L);

    if (luaL_dostring(L, code) == LUA_OK) {
        fprintf(stderr, "Expected Lua failure containing: %s\n", fragment);
        assert(0);
    }
    const char *message = lua_tostring(L, -1);
    if (!message || !strstr(message, fragment)) {
        fprintf(stderr, "Unexpected Lua error: %s\n", message ? message : "(not a string)");
        assert(0);
    }
    lua_settop(L, base);
}

static void expect_new_conflict(void)
{
    lua_State *L = host_fixture_lua_new();
    run_fails(L, "led_strip.new(38, 1)", "already in use");
    host_fixture_lua_close(L);
}

int main(void)
{
    claw_hw_registry_handle_t registry;
    assert(claw_hw_registry_create(&registry) == ESP_OK);
    host_fixture_init(registry);
    const host_fixture_counters_t *counters = host_fixture_counters();
    const size_t max_attempts = lua_module_led_strip_test_max_recovery_attempts();

    host_fixture_reset();
    lua_State *L = host_fixture_lua_new();
    run(L, "strip = led_strip.new(38, 1)");
    host_fixture_fail_delete(true);
    run(L, "strip = nil; collectgarbage('collect'); collectgarbage('collect')");
    assert(counters->delete_calls == 1 && counters->live == 1);
    assert(lua_module_led_strip_test_orphan_count() == 1);
    assert(host_fixture_gpio_claimed(38));

    /* Each new() makes one bounded cleanup attempt. Same-GPIO acquisition is
     * refused by the still-held lease claim, never silently duplicated. */
    for (size_t i = 0; i < max_attempts; ++i) {
        expect_new_conflict();
        assert(counters->delete_calls == 2 + i);
        assert(lua_module_led_strip_test_orphan_count() == 1);
        assert(host_fixture_gpio_claimed(38));
    }
    expect_new_conflict();
    assert(counters->delete_calls == 1 + max_attempts);

    /* Clearing the fault does not resume an exhausted record automatically. */
    host_fixture_fail_delete(false);
    expect_new_conflict();
    assert(counters->delete_calls == 1 + max_attempts);
    assert(lua_module_led_strip_test_orphan_count() == 1);
    assert(counters->live == 1 && host_fixture_gpio_claimed(38));

    host_fixture_lua_close(L);
    puts("PASS: persistent delete failure keeps the live driver/lease and reaches a "
         "stable conflict state after bounded cleanup attempts");
    return 0;
}
