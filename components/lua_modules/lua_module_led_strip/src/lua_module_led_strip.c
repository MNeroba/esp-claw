/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_led_strip.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cap_lua.h"
#include "cap_lua_hw.h"
#include "esp_err.h"
#include "esp_log.h"
#include "lauxlib.h"
#include "led_strip.h"
#include "led_strip_rmt.h"
#include "led_strip_types.h"

#define LUA_MODULE_LED_STRIP_METATABLE "led_strip"
#define LUA_MODULE_LED_STRIP_RMT_RES_HZ (10 * 1000 * 1000)
#define LUA_MODULE_LED_STRIP_TAG "lua_led_strip"
/* A finalizer failure keeps the handle/lease in module-owned static storage so
 * a later Lua job can finish cleanup. Four slots match the runtime's concurrent
 * Lua job limit without heap allocation. */
#define LUA_MODULE_LED_STRIP_ORPHAN_SLOTS 4
/* Deleting a possibly partially deleted RMT handle repeatedly is unsafe, so
 * recovery attempts are bounded. After the limit the record is retained and
 * reported instead of silently dropping ownership. */
#define LUA_MODULE_LED_STRIP_MAX_RECOVERY_ATTEMPTS 3

typedef struct {
    led_strip_handle_t strip;
    cap_lua_hw_lease_t lease;
} lua_module_led_strip_ud_t;

typedef struct {
    bool in_use;
    bool busy;
    uint8_t attempts;
    lua_module_led_strip_ud_t resources;
} lua_module_led_strip_orphan_t;

static lua_module_led_strip_orphan_t s_orphans[LUA_MODULE_LED_STRIP_ORPHAN_SLOTS];
static atomic_flag s_orphan_lock = ATOMIC_FLAG_INIT;

/* Protect only short copies and flags. SDK and registry calls happen outside
 * the lock, so spinning is bounded to a few instructions even on one core. */
static void orphan_lock(void)
{
    while (atomic_flag_test_and_set_explicit(&s_orphan_lock, memory_order_acquire)) {
    }
}

static void orphan_unlock(void)
{
    atomic_flag_clear_explicit(&s_orphan_lock, memory_order_release);
}

static void lua_module_led_strip_hsv_to_rgb(uint32_t hue, uint32_t saturation, uint32_t value,
                                            uint32_t *red, uint32_t *green, uint32_t *blue)
{
    uint32_t region = 0;
    uint32_t remainder = 0;
    uint32_t p = 0;
    uint32_t q = 0;
    uint32_t t = 0;

    if (red) {
        *red = 0;
    }
    if (green) {
        *green = 0;
    }
    if (blue) {
        *blue = 0;
    }

    if (!red || !green || !blue) {
        return;
    }

    if (saturation == 0) {
        *red = value;
        *green = value;
        *blue = value;
        return;
    }

    hue %= 360;
    region = hue / 60;
    remainder = ((hue % 60) * 255) / 60;

    p = (value * (255 - saturation)) / 255;
    q = (value * (255 - ((saturation * remainder) / 255))) / 255;
    t = (value * (255 - ((saturation * (255 - remainder)) / 255))) / 255;

    switch (region) {
    case 0:
        *red = value;
        *green = t;
        *blue = p;
        break;
    case 1:
        *red = q;
        *green = value;
        *blue = p;
        break;
    case 2:
        *red = p;
        *green = value;
        *blue = t;
        break;
    case 3:
        *red = p;
        *green = q;
        *blue = value;
        break;
    case 4:
        *red = t;
        *green = p;
        *blue = value;
        break;
    default:
        *red = value;
        *green = p;
        *blue = q;
        break;
    }
}

static esp_err_t led_strip_release_resources(lua_module_led_strip_ud_t *resources)
{
    if (resources->strip) {
        esp_err_t err = led_strip_del(resources->strip);
        if (err != ESP_OK) return err;
        resources->strip = NULL;
    }
    esp_err_t err = cap_lua_hw_release(&resources->lease);
    /* An already absent claim has nothing left to release. */
    if (err == ESP_ERR_NOT_FOUND) {
        resources->lease.id = CLAW_HW_CLAIM_INVALID;
        return ESP_OK;
    }
    return err;
}

static bool lua_module_led_strip_orphan_adopt(lua_module_led_strip_ud_t *resources)
{
    bool adopted = false;

    orphan_lock();
    for (size_t i = 0; i < LUA_MODULE_LED_STRIP_ORPHAN_SLOTS; ++i) {
        if (s_orphans[i].in_use) continue;
        s_orphans[i] = (lua_module_led_strip_orphan_t){
            .in_use = true, .busy = false, .attempts = 0, .resources = *resources,
        };
        adopted = true;
        break;
    }
    orphan_unlock();
    if (adopted) *resources = (lua_module_led_strip_ud_t){0};
    return adopted;
}

/* The Lua userdata is about to be freed. Transfer any remaining driver/lease
 * to module-owned storage so cleanup cannot be lost with the userdata. */
static void lua_module_led_strip_defer_cleanup(lua_module_led_strip_ud_t *resources, const char *where)
{
    if (!resources->strip && !resources->lease.id) return;
    if (lua_module_led_strip_orphan_adopt(resources)) {
        ESP_LOGW(LUA_MODULE_LED_STRIP_TAG,
                 "%s: driver/lease retained for bounded cleanup retry", where);
    } else {
        ESP_LOGE(LUA_MODULE_LED_STRIP_TAG,
                 "%s: no orphan slot available; driver/lease cannot be recovered", where);
    }
}

static bool lua_module_led_strip_orphan_begin(size_t start, size_t *slot,
                                              lua_module_led_strip_ud_t *resources)
{
    bool found = false;

    orphan_lock();
    for (size_t i = start; i < LUA_MODULE_LED_STRIP_ORPHAN_SLOTS; ++i) {
        lua_module_led_strip_orphan_t *entry = &s_orphans[i];
        if (!entry->in_use || entry->busy ||
            entry->attempts >= LUA_MODULE_LED_STRIP_MAX_RECOVERY_ATTEMPTS) {
            continue;
        }
        entry->busy = true;
        *slot = i;
        *resources = entry->resources;
        found = true;
        break;
    }
    orphan_unlock();
    return found;
}

static void lua_module_led_strip_orphan_finish(size_t slot,
                                               const lua_module_led_strip_ud_t *remaining,
                                               esp_err_t err)
{
    bool exhausted = false;

    orphan_lock();
    lua_module_led_strip_orphan_t *entry = &s_orphans[slot];
    if (err == ESP_OK) {
        *entry = (lua_module_led_strip_orphan_t){0};
    } else {
        entry->resources = *remaining;
        if (entry->attempts < UINT8_MAX) ++entry->attempts;
        entry->busy = false;
        exhausted = entry->attempts >= LUA_MODULE_LED_STRIP_MAX_RECOVERY_ATTEMPTS;
    }
    orphan_unlock();
    if (err == ESP_OK) {
        ESP_LOGD(LUA_MODULE_LED_STRIP_TAG, "deferred LED cleanup completed");
    } else if (exhausted) {
        ESP_LOGE(LUA_MODULE_LED_STRIP_TAG, "deferred LED cleanup retry limit reached: %s",
                 esp_err_to_name(err));
    } else {
        ESP_LOGW(LUA_MODULE_LED_STRIP_TAG, "deferred LED cleanup failed, will retry: %s",
                 esp_err_to_name(err));
    }
}

static void lua_module_led_strip_recover_orphans(const char *where)
{
    for (size_t slot = 0; slot < LUA_MODULE_LED_STRIP_ORPHAN_SLOTS; ++slot) {
        size_t index;
        lua_module_led_strip_ud_t resources;
        if (!lua_module_led_strip_orphan_begin(slot, &index, &resources)) continue;
        esp_err_t err = led_strip_release_resources(&resources);
        lua_module_led_strip_orphan_finish(index, &resources, err);
        slot = index;
        if (err != ESP_OK) {
            ESP_LOGD(LUA_MODULE_LED_STRIP_TAG, "%s: deferred cleanup still failing", where);
        }
    }
}

static lua_module_led_strip_ud_t *lua_module_led_strip_get_ud(lua_State *L, int idx)
{
    lua_module_led_strip_ud_t *ud =
        (lua_module_led_strip_ud_t *)luaL_checkudata(L, idx, LUA_MODULE_LED_STRIP_METATABLE);
    if (!ud || !ud->strip) {
        luaL_error(L, "led_strip: invalid or closed handle");
    }
    return ud;
}

static int lua_module_led_strip_gc(lua_State *L)
{
    lua_module_led_strip_ud_t *ud =
        luaL_testudata(L, 1, LUA_MODULE_LED_STRIP_METATABLE);
    if (ud) {
        esp_err_t err = led_strip_release_resources(ud);
        if (err != ESP_OK) {
            ESP_LOGE(LUA_MODULE_LED_STRIP_TAG, "finalizer cleanup failed: %s", esp_err_to_name(err));
            lua_module_led_strip_defer_cleanup(ud, "finalizer");
        }
    }
    return 0;
}

static int lua_module_led_strip_set_pixel(lua_State *L)
{
    lua_module_led_strip_ud_t *ud = lua_module_led_strip_get_ud(L, 1);
    uint32_t index = (uint32_t)luaL_checkinteger(L, 2);
    uint32_t r = (uint32_t)luaL_checkinteger(L, 3);
    uint32_t g = (uint32_t)luaL_checkinteger(L, 4);
    uint32_t b = (uint32_t)luaL_checkinteger(L, 5);
    esp_err_t err = led_strip_set_pixel(ud->strip, index, r, g, b);
    if (err != ESP_OK) {
        return luaL_error(L, "led_strip set_pixel failed: %s", esp_err_to_name(err));
    }
    return 0;
}

static int lua_module_led_strip_set_pixel_hsv(lua_State *L)
{
    lua_module_led_strip_ud_t *ud = lua_module_led_strip_get_ud(L, 1);
    uint32_t index = (uint32_t)luaL_checkinteger(L, 2);
    uint32_t hue = (uint32_t)luaL_checkinteger(L, 3);
    uint32_t saturation = (uint32_t)luaL_checkinteger(L, 4);
    uint32_t value = (uint32_t)luaL_checkinteger(L, 5);
    uint32_t red = 0;
    uint32_t green = 0;
    uint32_t blue = 0;

    if (saturation > 255 || value > 255) {
        return luaL_error(L, "led_strip set_pixel_hsv requires s and v in range 0-255");
    }

    lua_module_led_strip_hsv_to_rgb(hue, saturation, value, &red, &green, &blue);

    esp_err_t err = led_strip_set_pixel(ud->strip, index, red, green, blue);
    if (err != ESP_OK) {
        return luaL_error(L, "led_strip set_pixel_hsv failed: %s", esp_err_to_name(err));
    }
    return 0;
}

static int lua_module_led_strip_refresh(lua_State *L)
{
    lua_module_led_strip_ud_t *ud = lua_module_led_strip_get_ud(L, 1);
    esp_err_t err = led_strip_refresh(ud->strip);
    if (err != ESP_OK) {
        return luaL_error(L, "led_strip refresh failed: %s", esp_err_to_name(err));
    }
    return 0;
}

static int lua_module_led_strip_clear(lua_State *L)
{
    lua_module_led_strip_ud_t *ud = lua_module_led_strip_get_ud(L, 1);
    esp_err_t err = led_strip_clear(ud->strip);
    if (err != ESP_OK) {
        return luaL_error(L, "led_strip clear failed: %s", esp_err_to_name(err));
    }
    return 0;
}

static int lua_module_led_strip_close(lua_State *L)
{
    lua_module_led_strip_ud_t *ud = luaL_checkudata(L, 1, LUA_MODULE_LED_STRIP_METATABLE);
    esp_err_t err = led_strip_release_resources(ud);
    if (err != ESP_OK) return luaL_error(L, "led_strip close failed: %s", esp_err_to_name(err));
    return 0;
}

static int lua_module_led_strip_new(lua_State *L)
{
    int gpio = (int)luaL_checkinteger(L, 1);
    int max_leds = (int)luaL_checkinteger(L, 2);
    esp_err_t err;

    if (max_leds <= 0) {
        return luaL_error(L, "max_leds must be positive");
    }

    /* Finish a previous finalizer failure before reacquiring hardware. If the
     * retained lease still owns the requested GPIO, the claim below reports the
     * normal conflict instead of silently creating a second owner. */
    lua_module_led_strip_recover_orphans("new");

    led_strip_config_t strip_config = {
        .strip_gpio_num = gpio,
        .max_leds = (uint32_t)max_leds,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        .flags = {
            .invert_out = false,
        }
    };
    led_strip_rmt_config_t rmt_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = LUA_MODULE_LED_STRIP_RMT_RES_HZ,
        .mem_block_symbols = 0,
        .flags = {
            .with_dma = 0,
        }
    };

    lua_module_led_strip_ud_t *ud = lua_newuserdata(L, sizeof(*ud));
    *ud = (lua_module_led_strip_ud_t){0};
    luaL_setmetatable(L, LUA_MODULE_LED_STRIP_METATABLE);
    err = cap_lua_hw_claim_gpio(L, &ud->lease, "lua/led_strip", gpio);
    if (err == CLAW_HW_ERR_CONFLICT) return luaL_error(L, "led_strip claim failed: GPIO %d is already in use", gpio);
    if (err != ESP_OK) return luaL_error(L, "led_strip claim failed: GPIO %d: %s (code %d)", gpio, esp_err_to_name(err), (int)err);
    err = led_strip_new_rmt_device(&strip_config, &rmt_config, &ud->strip);
    if (err != ESP_OK) {
        esp_err_t cleanup = led_strip_release_resources(ud);
        if (cleanup != ESP_OK) {
            ESP_LOGE(LUA_MODULE_LED_STRIP_TAG, "driver creation rollback failed: %s",
                     esp_err_to_name(cleanup));
            lua_module_led_strip_defer_cleanup(ud, "new rollback");
        }
        return luaL_error(L, "led_strip new failed: %s", esp_err_to_name(err));
    }
    return 1;
}

int luaopen_led_strip(lua_State *L)
{
    if (luaL_newmetatable(L, LUA_MODULE_LED_STRIP_METATABLE)) {
        lua_pushcfunction(L, lua_module_led_strip_gc);
        lua_setfield(L, -2, "__gc");
        lua_pushvalue(L, -1);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, lua_module_led_strip_set_pixel);
        lua_setfield(L, -2, "set_pixel");
        lua_pushcfunction(L, lua_module_led_strip_set_pixel_hsv);
        lua_setfield(L, -2, "set_pixel_hsv");
        lua_pushcfunction(L, lua_module_led_strip_refresh);
        lua_setfield(L, -2, "refresh");
        lua_pushcfunction(L, lua_module_led_strip_clear);
        lua_setfield(L, -2, "clear");
        lua_pushcfunction(L, lua_module_led_strip_close);
        lua_setfield(L, -2, "close");
    }
    lua_pop(L, 1);

    lua_newtable(L);
    lua_pushcfunction(L, lua_module_led_strip_new);
    lua_setfield(L, -2, "new");
    return 1;
}

static void lua_module_led_strip_exit_cleanup(lua_State *L)
{
    (void)L;
    lua_module_led_strip_recover_orphans("script exit");
}

esp_err_t lua_module_led_strip_register(void)
{
    esp_err_t err = cap_lua_register_module("led_strip", luaopen_led_strip);
    if (err != ESP_OK) return err;
    esp_err_t cleanup = cap_lua_register_exit_cleanup(lua_module_led_strip_exit_cleanup);
    /* Registration is idempotent at the runtime boundary. */
    return cleanup == ESP_ERR_INVALID_STATE ? ESP_OK : cleanup;
}

#ifdef LUA_MODULE_LED_STRIP_HOST_TEST
void lua_module_led_strip_test_reset(void)
{
    orphan_lock();
    for (size_t i = 0; i < LUA_MODULE_LED_STRIP_ORPHAN_SLOTS; ++i) {
        s_orphans[i] = (lua_module_led_strip_orphan_t){0};
    }
    orphan_unlock();
}

size_t lua_module_led_strip_test_orphan_count(void)
{
    size_t count = 0;

    orphan_lock();
    for (size_t i = 0; i < LUA_MODULE_LED_STRIP_ORPHAN_SLOTS; ++i) {
        count += s_orphans[i].in_use;
    }
    orphan_unlock();
    return count;
}

size_t lua_module_led_strip_test_max_recovery_attempts(void)
{
    return LUA_MODULE_LED_STRIP_MAX_RECOVERY_ATTEMPTS;
}
#endif
