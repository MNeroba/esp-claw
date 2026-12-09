/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_lvgl.h"
#include "lua_lvgl_module_config.h"

#include <stdbool.h>
#include <string.h>
#include "cap_lua.h"
#include "lauxlib.h"
#include "lvgl.h"
#include "sdkconfig.h"

#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT
#error "The headless Lua binding must not replace a configured display"
#endif

void lua_lvgl_push_symbol_table(lua_State *L);
extern const luaL_Reg lua_lvgl_demo_module_funcs[];

/* Preserve the pre-init argument rules. No display, mutex, task, or native
 * object can be created on this board, so none needs to be allocated here. */
static bool opt_table(lua_State *L, int index)
{
    if (lua_isnoneornil(L, index)) return false;
    luaL_checktype(L, index, LUA_TTABLE);
    return true;
}

static int opt_integer(lua_State *L, int index, const char *field, int fallback)
{
    int value = fallback;
    lua_getfield(L, index, field);
    if (!lua_isnil(L, -1)) {
        if (!lua_isinteger(L, -1)) luaL_error(L, "lvgl option '%s' must be an integer", field);
        value = (int)lua_tointeger(L, -1);
    }
    lua_pop(L, 1);
    return value;
}

static int runtime_unavailable(lua_State *L)
{
    return luaL_error(L, "lvgl runtime is not initialized");
}

static int headless_init(lua_State *L)
{
    int buffer_lines = LUA_MODULE_LVGL_DEFAULT_BUFFER_LINES;
    int tick_ms = LUA_MODULE_LVGL_DEFAULT_TICK_MS;
    int task_period_ms = LUA_MODULE_LVGL_DEFAULT_TASK_PERIOD_MS;
    const char *job_id = cap_lua_runtime_job_id(L);
    int options = opt_table(L, 6) ? 6 : opt_table(L, 1) ? 1 : 0;
    if (options) {
        buffer_lines = opt_integer(L, options, "buffer_lines", buffer_lines);
        tick_ms = opt_integer(L, options, "tick_ms", tick_ms);
        task_period_ms = opt_integer(L, options, "task_period_ms", task_period_ms);
    }
    luaL_argcheck(L, buffer_lines > 0, 1, "buffer_lines must be positive");
    luaL_argcheck(L, tick_ms > 0, 6, "tick_ms must be positive");
    luaL_argcheck(L, task_period_ms > 0, 6, "task_period_ms must be positive");
    if (!job_id) return luaL_error(L, "lvgl init requires an asynchronous Lua job context");
    return luaL_error(L, "lvgl open display session failed: %s", esp_err_to_name(ESP_ERR_NOT_SUPPORTED));
}

static int headless_deinit(lua_State *L)
{
    lua_pushboolean(L, true);
    return 1;
}

static int headless_process_events(lua_State *L)
{
    if (!lua_isnoneornil(L, 1)) (void)luaL_checkinteger(L, 1);
    return runtime_unavailable(L);
}

/* Every ordinary factory first requires a parent object. No valid parent can
 * exist without a successful init. Keep that argument error and the configured
 * feature checks; do not make unsupported functions appear to succeed. */
#define PARENT_FACTORY(name, enabled) \
    static int headless_##name(lua_State *L) \
    { \
        if (!(enabled)) return luaL_error(L, "lvgl %s is not enabled in firmware", #name); \
        return luaL_argerror(L, 1, "lvgl object expected"); \
    }

PARENT_FACTORY(object, 1)
PARENT_FACTORY(container, 1)
PARENT_FACTORY(label, 1)
PARENT_FACTORY(button, 1)
PARENT_FACTORY(bar, 1)
PARENT_FACTORY(slider, 1)
PARENT_FACTORY(image, 1)
PARENT_FACTORY(line, 1)
PARENT_FACTORY(arc, 1)
PARENT_FACTORY(spinner, 1)
PARENT_FACTORY(scale, 1)
PARENT_FACTORY(checkbox, 1)
PARENT_FACTORY(switch, 1)
PARENT_FACTORY(dropdown, 1)
PARENT_FACTORY(roller, 1)
PARENT_FACTORY(keyboard, 1)
PARENT_FACTORY(list, 1)
PARENT_FACTORY(textarea, 1)
PARENT_FACTORY(table, 1)
PARENT_FACTORY(buttonmatrix, LV_USE_BUTTONMATRIX)
PARENT_FACTORY(calendar, LV_USE_CALENDAR)
PARENT_FACTORY(canvas, LV_USE_CANVAS)
PARENT_FACTORY(chart, LV_USE_CHART)
PARENT_FACTORY(imagebutton, LV_USE_IMAGEBUTTON)
PARENT_FACTORY(led, LV_USE_LED)
PARENT_FACTORY(menu, LV_USE_MENU)
PARENT_FACTORY(spangroup, LV_USE_SPAN)
PARENT_FACTORY(spinbox, LV_USE_SPINBOX)
PARENT_FACTORY(tabview, LV_USE_TABVIEW)
PARENT_FACTORY(tileview, LV_USE_TILEVIEW)
PARENT_FACTORY(window, LV_USE_WIN)
PARENT_FACTORY(eaf, 1)
#undef PARENT_FACTORY

static int headless_msgbox(lua_State *L)
{
#if LV_USE_MSGBOX
    if (!lua_isnoneornil(L, 1)) return luaL_argerror(L, 1, "lvgl object expected");
    (void)opt_table(L, 2);
    return runtime_unavailable(L);
#else
    return luaL_error(L, "lvgl msgbox is not enabled in firmware");
#endif
}

static int headless_font_load(lua_State *L)
{
#if LV_USE_TINY_TTF
    int options = 2;
    int size = 16;
    int cache_size = LV_TINY_TTF_CACHE_GLYPH_CNT;
    if (lua_isstring(L, 1)) (void)lua_tostring(L, 1);
    else if (lua_istable(L, 1)) options = 1;
    else if (!lua_isnoneornil(L, 1)) return luaL_argerror(L, 1, "font path must be a string or options table");
    if (opt_table(L, options)) {
        size = opt_integer(L, options, "size", size);
        cache_size = opt_integer(L, options, "cache_size", cache_size);
    }
    luaL_argcheck(L, size > 0, 2, "font size must be positive");
    luaL_argcheck(L, cache_size >= 0, 2, "cache_size must be non-negative");
    return runtime_unavailable(L);
#else
    return luaL_error(L, "LVGL tiny_ttf is disabled");
#endif
}

static int headless_set_default_font(lua_State *L)
{
#if LV_USE_TINY_TTF
    if (!lua_isnoneornil(L, 1)) (void)luaL_checkudata(L, 1, LUA_LVGL_FONT_MT);
    return runtime_unavailable(L);
#else
    return luaL_error(L, "LVGL tiny_ttf is disabled");
#endif
}

static const luaL_Reg headless_functions[] = {
    {"init", headless_init}, {"deinit", headless_deinit},
    {"screen", runtime_unavailable}, {"create_screen", runtime_unavailable},
    {"object", headless_object}, {"container", headless_container},
    {"label", headless_label}, {"button", headless_button},
    {"bar", headless_bar}, {"slider", headless_slider},
    {"image", headless_image}, {"line", headless_line},
    {"arc", headless_arc}, {"spinner", headless_spinner},
    {"scale", headless_scale}, {"checkbox", headless_checkbox},
    {"switch", headless_switch}, {"dropdown", headless_dropdown},
    {"roller", headless_roller}, {"keyboard", headless_keyboard},
    {"list", headless_list}, {"textarea", headless_textarea},
    {"table", headless_table}, {"buttonmatrix", headless_buttonmatrix},
    {"calendar", headless_calendar}, {"canvas", headless_canvas},
    {"chart", headless_chart}, {"imagebutton", headless_imagebutton},
    {"led", headless_led}, {"menu", headless_menu},
    {"msgbox", headless_msgbox}, {"spangroup", headless_spangroup},
    {"spinbox", headless_spinbox}, {"tabview", headless_tabview},
    {"tileview", headless_tileview}, {"window", headless_window},
    {"eaf", headless_eaf}, {"process_events", headless_process_events},
    {"run", runtime_unavailable}, {"font_load", headless_font_load},
    {"set_default_font", headless_set_default_font}, {NULL, NULL},
};

int luaopen_lvgl(lua_State *L)
{
    luaL_newlib(L, headless_functions);
    luaL_setfuncs(L, lua_lvgl_demo_module_funcs, 0);
    lua_pushinteger(L, LUA_MODULE_LVGL_PANEL_IF_IO); lua_setfield(L, -2, "PANEL_IF_IO");
    lua_pushinteger(L, LUA_MODULE_LVGL_PANEL_IF_RGB); lua_setfield(L, -2, "PANEL_IF_RGB");
    lua_pushinteger(L, LUA_MODULE_LVGL_PANEL_IF_MIPI_DSI); lua_setfield(L, -2, "PANEL_IF_MIPI_DSI");
    lua_lvgl_push_symbol_table(L); lua_setfield(L, -2, "SYMBOL");
    return 1;
}

static void headless_exit_cleanup(lua_State *L)
{
    (void)L;
}

esp_err_t lua_module_lvgl_register(void)
{
    return lua_module_lvgl_register_with_data_root(NULL);
}

esp_err_t lua_module_lvgl_register_with_data_root(const char *data_root)
{
    esp_err_t err = cap_lua_register_module(LUA_MODULE_LVGL_NAME, luaopen_lvgl);
    if (err != ESP_OK) return err;
#if LV_USE_TINY_TTF
    if (data_root && strlen(data_root) >= LUA_MODULE_LVGL_PATH_MAX) return ESP_ERR_INVALID_SIZE;
#else
    (void)data_root;
#endif
    return cap_lua_register_exit_cleanup(headless_exit_cleanup);
}
