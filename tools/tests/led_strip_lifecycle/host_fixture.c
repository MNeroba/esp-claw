/* SPDX-License-Identifier: Apache-2.0 */
/* Host-only LED SDK/lease fixture for the production led_strip Lua module.
 *
 * The Lua VM, the led_strip Lua bindings and claw_hw_registry are real. The
 * led_strip SDK and cap_lua_hw lease wrapper are small controllable fakes so a
 * test can inject delete/release failures and observe ownership. */
#include "host_fixture.h"

#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_lua.h"
#include "cap_lua_hw.h"
#include "esp_err.h"
#include "esp_log.h"
#include "lauxlib.h"
#include "lualib.h"
#include "led_strip.h"
#include "led_strip_rmt.h"
#include "lua_module_led_strip.h"

#define HOST_LED_MAGIC UINT32_C(0x4c454431)

struct host_led_strip {
    uint32_t magic;
    int gpio;
};

static claw_hw_registry_handle_t s_registry;
static host_fixture_counters_t s_counters;
static bool s_fail_new;
static bool s_fail_delete;
static bool s_fail_release;
static unsigned s_logs[3]; /* info, warn, error */

/* --- esp_err / logging ---------------------------------------------------- */

void host_log_event(char level, const char *tag, const char *format, ...)
{
    (void)tag;
    (void)format;
    if (level == 'I') ++s_logs[0];
    else if (level == 'W') ++s_logs[1];
    else ++s_logs[2];
}

/* --- LED SDK fake --------------------------------------------------------- */

esp_err_t led_strip_new_rmt_device(const led_strip_config_t *strip_config,
                                   const led_strip_rmt_config_t *rmt_config,
                                   led_strip_handle_t *ret_strip)
{
    assert(strip_config && rmt_config && ret_strip);
    ++s_counters.creates;
    if (s_fail_new) return ESP_FAIL;
    struct host_led_strip *strip = calloc(1, sizeof(*strip));
    assert(strip);
    strip->magic = HOST_LED_MAGIC;
    strip->gpio = strip_config->strip_gpio_num;
    ++s_counters.live;
    *ret_strip = strip;
    return ESP_OK;
}

static struct host_led_strip *check_strip(led_strip_handle_t handle)
{
    struct host_led_strip *strip = handle;
    assert(strip && strip->magic == HOST_LED_MAGIC);
    return strip;
}

esp_err_t led_strip_set_pixel(led_strip_handle_t handle, uint32_t index,
                              uint32_t red, uint32_t green, uint32_t blue)
{
    (void)index;
    (void)red;
    (void)green;
    (void)blue;
    (void)check_strip(handle);
    return ESP_OK;
}

esp_err_t led_strip_set_pixel_hsv(led_strip_handle_t handle, uint32_t index,
                                  uint16_t hue, uint8_t saturation, uint8_t value)
{
    (void)index;
    (void)hue;
    (void)saturation;
    (void)value;
    (void)check_strip(handle);
    return ESP_OK;
}

esp_err_t led_strip_refresh(led_strip_handle_t handle)
{
    (void)check_strip(handle);
    return ESP_OK;
}

esp_err_t led_strip_clear(led_strip_handle_t handle)
{
    (void)check_strip(handle);
    return ESP_OK;
}

esp_err_t led_strip_del(led_strip_handle_t handle)
{
    struct host_led_strip *strip = check_strip(handle);
    ++s_counters.delete_calls;
    if (s_fail_delete) return ESP_FAIL;
    strip->magic = 0;
    --s_counters.live;
    ++s_counters.delete_successes;
    free(strip);
    return ESP_OK;
}

/* --- cap_lua_hw lease fake backed by the real registry -------------------- */

static const char s_registry_key;

void cap_lua_hw_bind(lua_State *L, claw_hw_registry_handle_t registry)
{
    lua_pushlightuserdata(L, registry);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &s_registry_key);
}

claw_hw_registry_handle_t cap_lua_hw_get_registry(lua_State *L)
{
    lua_rawgetp(L, LUA_REGISTRYINDEX, &s_registry_key);
    claw_hw_registry_handle_t registry = lua_touserdata(L, -1);
    lua_pop(L, 1);
    return registry;
}

esp_err_t cap_lua_hw_claim(lua_State *L, cap_lua_hw_lease_t *lease,
                           const char *owner, const char *const *keys, size_t count)
{
    if (!lease || lease->id != CLAW_HW_CLAIM_INVALID) return ESP_ERR_INVALID_STATE;
    lease->registry = cap_lua_hw_get_registry(L);
    if (!lease->registry) return ESP_ERR_INVALID_STATE;
    const claw_hw_claim_config_t config = {
        .owner = owner, .resources = keys, .resource_count = count,
    };
    return claw_hw_registry_claim(lease->registry, &config, &lease->id);
}

esp_err_t cap_lua_hw_release(cap_lua_hw_lease_t *lease)
{
    if (!lease) return ESP_ERR_INVALID_ARG;
    if (!lease->id) return ESP_OK;
    ++s_counters.release_calls;
    if (s_fail_release) return ESP_FAIL;
    esp_err_t err = claw_hw_registry_release(lease->registry, lease->id);
    if (err == ESP_OK) {
        lease->id = CLAW_HW_CLAIM_INVALID;
        ++s_counters.release_successes;
    }
    return err;
}

esp_err_t cap_lua_hw_claim_gpio(lua_State *L, cap_lua_hw_lease_t *lease,
                                const char *owner, int gpio)
{
    char key[CLAW_HW_KEY_SIZE];
    const char *keys[] = {claw_hw_key_gpio(key, sizeof(key), gpio)};
    if (!keys[0]) return ESP_ERR_INVALID_ARG;
    return cap_lua_hw_claim(L, lease, owner, keys, 1);
}

esp_err_t cap_lua_hw_timer_call(esp_err_t (*operation)(void *), void *arg)
{
    (void)operation;
    (void)arg;
    return ESP_ERR_NOT_SUPPORTED;
}

/* --- cap_lua registration fake ------------------------------------------- */

static lua_CFunction s_open_fn;
static cap_lua_exit_cleanup_fn_t s_cleanup;

esp_err_t cap_lua_register_module(const char *name, lua_CFunction open_fn)
{
    assert(name && strcmp(name, "led_strip") == 0 && open_fn);
    s_open_fn = open_fn;
    return ESP_OK;
}

esp_err_t cap_lua_register_exit_cleanup(cap_lua_exit_cleanup_fn_t cleanup_fn)
{
    assert(cleanup_fn);
    s_cleanup = cleanup_fn;
    return ESP_OK;
}

/* --- fixture API ---------------------------------------------------------- */

void host_fixture_init(claw_hw_registry_handle_t registry)
{
    assert(registry);
    s_registry = registry;
    const claw_hw_resource_config_t resources[] = {
        {.resource = "gpio:38", .policy = CLAW_HW_EXCLUSIVE},
    };
    assert(claw_hw_registry_register(registry, resources, 1) == ESP_OK);
    assert(lua_module_led_strip_register() == ESP_OK);
    assert(s_open_fn == luaopen_led_strip);
    assert(s_cleanup);
}

const host_fixture_counters_t *host_fixture_counters(void)
{
    return &s_counters;
}

void host_fixture_reset(void)
{
    assert(s_counters.live == 0);
    assert(lua_module_led_strip_test_orphan_count() == 0);
    assert(!host_fixture_gpio_claimed(38));
    lua_module_led_strip_test_reset();
    memset(&s_counters, 0, sizeof(s_counters));
    memset(s_logs, 0, sizeof(s_logs));
    s_fail_new = false;
    s_fail_delete = false;
    s_fail_release = false;
}

void host_fixture_fail_new(bool fail)
{
    s_fail_new = fail;
}

void host_fixture_fail_delete(bool fail)
{
    s_fail_delete = fail;
}

void host_fixture_fail_release(bool fail)
{
    s_fail_release = fail;
}

unsigned host_fixture_log_count(char level)
{
    if (level == 'I') return s_logs[0];
    if (level == 'W') return s_logs[1];
    return s_logs[2];
}

void host_fixture_invoke_exit_cleanup(void)
{
    assert(s_cleanup);
    s_cleanup(NULL);
}

bool host_fixture_gpio_claimed(int gpio)
{
    char key[CLAW_HW_KEY_SIZE];
    claw_hw_entry_t entries[4];
    size_t count = 0;
    if (!claw_hw_key_gpio(key, sizeof(key), gpio)) return false;
    esp_err_t err = claw_hw_registry_query(s_registry, key, entries, 4, &count);
    if (err == ESP_ERR_NOT_FOUND) return false;
    assert(err == ESP_OK);
    for (size_t i = 0; i < count; ++i) {
        if (entries[i].users) return true;
    }
    return false;
}

lua_State *host_fixture_lua_new(void)
{
    lua_State *L = luaL_newstate();
    assert(L);
    luaL_openlibs(L);
    cap_lua_hw_bind(L, s_registry);
    luaL_requiref(L, "led_strip", luaopen_led_strip, 0);
    lua_setglobal(L, "led_strip");
    return L;
}

void host_fixture_lua_close(lua_State *L)
{
    lua_close(L);
}
