set(lua_display_sources
        "src/display_color.c"
        "src/display_text.c"
        "src/lua_module_display.c"
)
if(CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT)
    list(APPEND lua_display_sources
        "src/display_dirty.c"
        "src/display_core.c"
        "src/display_raster.c"
        "src/display_bitmap.c"
    )
endif()

idf_component_register(
    SRCS ${lua_display_sources}
    INCLUDE_DIRS
        "src"
    REQUIRES
        cap_lua
        display_service
        esp_timer
        esp_painter
        lua_module_image
)
