set(lua_lvgl_sources
    "src/lua_lvgl_symbols.c"
    "src/lua_lvgl_demos.c"
)
if(CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT)
    list(APPEND lua_lvgl_sources
        "src/lua_module_lvgl.c"
        "src/lua_lvgl_core_widgets.c"
        "src/lua_lvgl_image.c"
        "src/lua_lvgl_line.c"
        "src/lua_lvgl_complex_widgets.c"
        "src/lua_lvgl_events.c"
        "src/lua_lvgl_eaf.c"
        "src/lua_lvgl_font.c"
        "src/lua_lvgl_extra_widgets.c"
        "src/lua_lvgl_layout.c"
        "src/lua_lvgl_methods.c"
        "src/lua_lvgl_object.c"
        "src/lua_lvgl_parse.c"
        "src/lua_lvgl_runtime.c"
        "src/lua_lvgl_style.c"
        "src/lua_lvgl_value.c"
    )
else()
    # Keep the Lua module and its pre-init utilities on boards without a screen,
    # without retaining widget factories and the unreachable display runtime.
    list(APPEND lua_lvgl_sources "src/lua_lvgl_headless.c")
endif()

idf_component_register(
    SRCS ${lua_lvgl_sources}
    INCLUDE_DIRS
        "src"
    REQUIRES
        cap_lua
        claw_core
        display_service
        esp_lcd
        esp_timer
        lvgl
)
