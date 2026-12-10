/* SPDX-License-Identifier: Apache-2.0 */
/* RGB-02 transient-failure and recovery paths: explicit close, finalizer (GC),
 * script exit and new-handle rollback. Each scenario starts from a clean module
 * state and releases every fake resource. */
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

static void create_strip(lua_State *L)
{
    run(L, "strip = led_strip.new(38, 1)");
}

static void collect_strip(lua_State *L)
{
    run(L, "strip = nil; collectgarbage('collect'); collectgarbage('collect')");
}

int main(void)
{
    claw_hw_registry_handle_t registry;
    assert(claw_hw_registry_create(&registry) == ESP_OK);
    host_fixture_init(registry);
    const host_fixture_counters_t *counters = host_fixture_counters();

    /* Explicit close: a transient delete failure keeps the handle and lease in
     * the userdata, the strip remains usable, and close can be retried. */
    host_fixture_reset();
    lua_State *L = host_fixture_lua_new();
    create_strip(L);
    assert(counters->creates == 1 && counters->live == 1 && host_fixture_gpio_claimed(38));
    host_fixture_fail_delete(true);
    run_fails(L, "strip:close()", "led_strip close failed");
    assert(counters->delete_calls == 1 && counters->delete_successes == 0);
    assert(counters->release_calls == 0 && counters->live == 1);
    assert(host_fixture_gpio_claimed(38));
    assert(lua_module_led_strip_test_orphan_count() == 0);
    run(L, "strip:set_pixel(0, 1, 2, 3)");
    host_fixture_fail_delete(false);
    run(L, "strip:close()");
    assert(counters->delete_calls == 2 && counters->delete_successes == 1);
    assert(counters->release_successes == 1 && counters->live == 0);
    assert(!host_fixture_gpio_claimed(38));
    run(L, "strip:close()"); /* explicit close remains idempotent */
    host_fixture_lua_close(L);

    /* Explicit close: a release failure keeps the lease in the userdata so the
     * caller can retry instead of losing GPIO ownership. */
    host_fixture_reset();
    L = host_fixture_lua_new();
    create_strip(L);
    host_fixture_fail_release(true);
    run_fails(L, "strip:close()", "led_strip close failed");
    assert(counters->delete_successes == 1 && counters->release_calls == 1);
    assert(counters->release_successes == 0 && counters->live == 0);
    assert(host_fixture_gpio_claimed(38));
    assert(lua_module_led_strip_test_orphan_count() == 0);
    run_fails(L, "strip:set_pixel(0, 0, 0, 0)", "invalid or closed handle");
    host_fixture_fail_release(false);
    run(L, "strip:close()");
    assert(counters->release_successes == 1 && !host_fixture_gpio_claimed(38));
    assert(lua_module_led_strip_test_orphan_count() == 0);
    host_fixture_lua_close(L);

    /* Finalizer delete failure: the module adopts the live handle and lease.
     * The next new() retries cleanup and then reacquires GPIO38. */
    host_fixture_reset();
    L = host_fixture_lua_new();
    create_strip(L);
    host_fixture_fail_delete(true);
    collect_strip(L);
    assert(lua_module_led_strip_test_orphan_count() == 1);
    assert(counters->delete_calls == 1 && counters->live == 1);
    assert(host_fixture_gpio_claimed(38));
    lua_State *next = host_fixture_lua_new();
    run_fails(next, "led_strip.new(38, 1)", "already in use");
    assert(counters->delete_calls == 2 && lua_module_led_strip_test_orphan_count() == 1);
    host_fixture_fail_delete(false);
    run(next, "strip = led_strip.new(38, 1)");
    assert(lua_module_led_strip_test_orphan_count() == 0);
    assert(counters->creates == 2 && counters->delete_successes == 1);
    assert(counters->release_successes == 1 && counters->live == 1);
    run(next, "strip:close()");
    assert(counters->live == 0 && !host_fixture_gpio_claimed(38));
    host_fixture_lua_close(next);
    host_fixture_lua_close(L);

    /* Script-exit path in runtime order: exit cleanup runs before lua_close, so
     * finalizers run afterwards. A failing finalizer is retained and recovered
     * by the next Lua state. */
    host_fixture_reset();
    L = host_fixture_lua_new();
    create_strip(L);
    host_fixture_invoke_exit_cleanup();
    assert(lua_module_led_strip_test_orphan_count() == 0);
    host_fixture_fail_delete(true);
    host_fixture_lua_close(L);
    assert(lua_module_led_strip_test_orphan_count() == 1);
    assert(counters->delete_calls == 1 && counters->live == 1);
    assert(host_fixture_gpio_claimed(38));
    host_fixture_fail_delete(false);
    next = host_fixture_lua_new();
    run(next, "strip = led_strip.new(38, 1)");
    assert(lua_module_led_strip_test_orphan_count() == 0);
    assert(counters->creates == 2 && counters->live == 1);
    run(next, "strip:close()");
    host_fixture_lua_close(next);

    /* Exit cleanup is also a safe retry point for an orphan created earlier. */
    host_fixture_reset();
    L = host_fixture_lua_new();
    create_strip(L);
    host_fixture_fail_delete(true);
    collect_strip(L);
    assert(lua_module_led_strip_test_orphan_count() == 1);
    host_fixture_fail_delete(false);
    host_fixture_invoke_exit_cleanup();
    assert(lua_module_led_strip_test_orphan_count() == 0);
    assert(counters->delete_successes == 1 && counters->release_successes == 1);
    assert(counters->live == 0 && !host_fixture_gpio_claimed(38));
    host_fixture_lua_close(L);

    /* Finalizer release failure: only the lease survives in the orphan record. */
    host_fixture_reset();
    L = host_fixture_lua_new();
    create_strip(L);
    host_fixture_fail_release(true);
    collect_strip(L);
    assert(lua_module_led_strip_test_orphan_count() == 1);
    assert(counters->delete_successes == 1 && counters->release_calls == 1);
    assert(counters->release_successes == 0 && counters->live == 0);
    assert(host_fixture_gpio_claimed(38));
    host_fixture_fail_release(false);
    next = host_fixture_lua_new();
    run(next, "strip = led_strip.new(38, 1)");
    assert(lua_module_led_strip_test_orphan_count() == 0);
    assert(counters->creates == 2 && counters->release_successes == 1);
    run(next, "strip:close()");
    assert(!host_fixture_gpio_claimed(38));
    host_fixture_lua_close(next);
    host_fixture_lua_close(L);

    /* Ordinary script completion: the finalizer releases a still-referenced
     * strip without creating an orphan record. */
    host_fixture_reset();
    L = host_fixture_lua_new();
    create_strip(L);
    host_fixture_lua_close(L);
    assert(counters->delete_successes == 1 && counters->release_successes == 1);
    assert(counters->live == 0 && !host_fixture_gpio_claimed(38));
    assert(lua_module_led_strip_test_orphan_count() == 0);

    /* Ordinary unreachable handle: GC cleanup also completes without an orphan. */
    host_fixture_reset();
    L = host_fixture_lua_new();
    create_strip(L);
    collect_strip(L);
    assert(counters->delete_successes == 1 && counters->release_successes == 1);
    assert(counters->live == 0 && !host_fixture_gpio_claimed(38));
    assert(lua_module_led_strip_test_orphan_count() == 0);
    host_fixture_lua_close(L);

    /* A driver-creation rollback must not lose a lease it cannot release. */
    host_fixture_reset();
    L = host_fixture_lua_new();
    host_fixture_fail_new(true);
    run_fails(L, "led_strip.new(38, 1)", "led_strip new failed");
    assert(counters->creates == 1 && counters->release_successes == 1);
    assert(!host_fixture_gpio_claimed(38));
    host_fixture_fail_new(true);
    host_fixture_fail_release(true);
    run_fails(L, "led_strip.new(38, 1)", "led_strip new failed");
    assert(counters->creates == 2 && counters->release_calls == 2);
    assert(counters->release_successes == 1);
    assert(lua_module_led_strip_test_orphan_count() == 1);
    assert(host_fixture_gpio_claimed(38));
    host_fixture_fail_new(false);
    host_fixture_fail_release(false);
    next = host_fixture_lua_new();
    run(next, "strip = led_strip.new(38, 1)");
    assert(lua_module_led_strip_test_orphan_count() == 0);
    assert(counters->release_successes == 2 && counters->live == 1);
    run(next, "strip:close()");
    host_fixture_lua_close(next);
    host_fixture_lua_close(L);

    puts("PASS: explicit close retains resources on failure; GC/script-exit failures "
         "are adopted by the module and recovered by new(); rollback does not lose leases");
    return 0;
}
