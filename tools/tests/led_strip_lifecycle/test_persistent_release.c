/* SPDX-License-Identifier: Apache-2.0 */
/* RGB-02 stable boundary: persistent lease-release failure. The driver is gone,
 * but the registry claim stays held and the orphan record prevents silent
 * reacquisition; retries stop at the documented bound. */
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
    host_fixture_fail_release(true);
    run(L, "strip = nil; collectgarbage('collect'); collectgarbage('collect')");
    assert(counters->delete_successes == 1 && counters->release_calls == 1);
    assert(counters->release_successes == 0 && counters->live == 0);
    assert(lua_module_led_strip_test_orphan_count() == 1);
    assert(host_fixture_gpio_claimed(38));

    for (size_t i = 0; i < max_attempts; ++i) {
        expect_new_conflict();
        assert(counters->release_calls == 2 + i);
        assert(counters->release_successes == 0);
        assert(lua_module_led_strip_test_orphan_count() == 1);
        assert(host_fixture_gpio_claimed(38));
    }
    expect_new_conflict();
    assert(counters->release_calls == 1 + max_attempts);

    host_fixture_fail_release(false);
    expect_new_conflict();
    assert(counters->release_calls == 1 + max_attempts);
    assert(lua_module_led_strip_test_orphan_count() == 1);
    assert(counters->release_successes == 0 && host_fixture_gpio_claimed(38));

    host_fixture_lua_close(L);
    puts("PASS: persistent release failure retains the claim, prevents reacquisition and "
         "stops automatic retries at the bound");
    return 0;
}
