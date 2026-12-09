/* SPDX-License-Identifier: Apache-2.0 */
/* Host adapter only; production Lua modules, font reader, and Lua VM are real. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "cap_lua.h"
#include "lauxlib.h"
#include "lualib.h"
#include "lvgl.h"
#include "lua_module_display.h"
#include "lua_module_lvgl.h"
#include "expected_lvgl_keys.h"

static bool s_async_job;
static esp_err_t s_register_result;
static esp_err_t s_cleanup_result;
static int s_register_calls;
static int s_cleanup_calls;
static cap_lua_exit_cleanup_fn_t s_cleanup;

const char *esp_err_to_name(esp_err_t err)
{
    switch (err) {
    case ESP_OK: return "ESP_OK";
    case ESP_ERR_NO_MEM: return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG: return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_SIZE: return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_NOT_SUPPORTED: return "ESP_ERR_NOT_SUPPORTED";
    case ESP_ERR_NOT_FOUND: return "ESP_ERR_NOT_FOUND";
    default: return "ESP_FAIL";
    }
}

esp_err_t cap_lua_register_module(const char *name, lua_CFunction open_fn)
{
    assert((strcmp(name, "lvgl") == 0 && open_fn == luaopen_lvgl) ||
           (strcmp(name, "display") == 0 && open_fn == luaopen_display));
    ++s_register_calls;
    return s_register_result;
}

esp_err_t cap_lua_register_exit_cleanup(cap_lua_exit_cleanup_fn_t cleanup)
{
    assert(cleanup);
    s_cleanup = cleanup;
    ++s_cleanup_calls;
    return s_cleanup_result;
}

const char *cap_lua_runtime_job_id(lua_State *L)
{
    (void)L;
    return s_async_job ? "headless-contract" : NULL;
}

static int set_async_job(lua_State *L)
{
    s_async_job = lua_toboolean(L, 1);
    return 0;
}

static void check_registration(void)
{
    assert(lua_module_lvgl_register() == ESP_OK);
    assert(s_register_calls == 1 && s_cleanup_calls == 1);
    s_cleanup(NULL);

    char root[257];
    memset(root, 'x', sizeof(root) - 1);
    root[255] = '\0';
    assert(lua_module_lvgl_register_with_data_root(root) == ESP_OK);
    root[255] = 'x'; root[256] = '\0';
    int before = s_cleanup_calls;
#if LV_USE_TINY_TTF
    assert(lua_module_lvgl_register_with_data_root(root) == ESP_ERR_INVALID_SIZE);
    assert(s_cleanup_calls == before);
#else
    assert(lua_module_lvgl_register_with_data_root(root) == ESP_OK);
    assert(s_cleanup_calls == before + 1);
#endif
    s_register_result = ESP_ERR_NO_MEM;
    before = s_cleanup_calls;
    assert(lua_module_lvgl_register() == ESP_ERR_NO_MEM);
    assert(s_cleanup_calls == before);
    assert(lua_module_display_register() == ESP_ERR_NO_MEM);
    s_register_result = ESP_OK;
    s_cleanup_result = ESP_ERR_INVALID_SIZE;
    assert(lua_module_lvgl_register() == ESP_ERR_INVALID_SIZE);
    s_cleanup_result = ESP_OK;
    before = s_cleanup_calls;
    assert(lua_module_display_register() == ESP_OK);
    assert(s_cleanup_calls == before); /* No screen state needs job cleanup. */
}

int main(int argc, char **argv)
{
    assert(argc == 4);
    check_registration();
    lua_State *L = luaL_newstate();
    assert(L);
    luaL_openlibs(L);
    luaL_requiref(L, "lvgl", luaopen_lvgl, 0); lua_pop(L, 1);
    luaL_requiref(L, "display", luaopen_display, 0); lua_pop(L, 1);
    lua_pushcfunction(L, set_async_job); lua_setglobal(L, "set_async_job");
    lua_pushboolean(L, LV_USE_TINY_TTF); lua_setglobal(L, "TINY_TTF");
    lua_pushboolean(L, LV_USE_CHART); lua_setglobal(L, "CHART_ENABLED");
    lua_pushboolean(L, LV_USE_DEMO_WIDGETS); lua_setglobal(L, "DEMO_WIDGETS_ENABLED");
    lua_pushstring(L, argv[2]); lua_setglobal(L, "FONT_PATH");
    lua_pushstring(L, argv[3]); lua_setglobal(L, "BAD_FONT_PATH");
    lua_newtable(L);
    for (size_t i = 0; i < sizeof(expected_lvgl_keys) / sizeof(*expected_lvgl_keys); ++i) {
        lua_pushboolean(L, true); lua_setfield(L, -2, expected_lvgl_keys[i]);
    }
    lua_setglobal(L, "EXPECTED_LVGL_KEYS");
    if (luaL_dofile(L, argv[1]) != LUA_OK) {
        fprintf(stderr, "%s\n", lua_tostring(L, -1));
        lua_close(L);
        return 1;
    }
    s_cleanup(L);
    lua_close(L);
    puts("headless Lua contract: PASS");
    return 0;
}
