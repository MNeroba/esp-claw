-- Run by run_tests.py against the production bindings and real Lua VM.
local lvgl = require("lvgl")
local display = require("display")
local function fails(fragment, fn, ...)
    local ok, err = pcall(fn, ...)
    assert(not ok, "expected error: " .. fragment)
    assert(tostring(err):find(fragment, 1, true), tostring(err))
end

-- Compare the public table with the full binding's actual registration tables.
for key in pairs(EXPECTED_LVGL_KEYS) do assert(lvgl[key] ~= nil, "missing " .. key) end
for key in pairs(lvgl) do assert(EXPECTED_LVGL_KEYS[key], "extra " .. key) end
assert(lvgl.PANEL_IF_IO == 0 and lvgl.PANEL_IF_RGB == 1 and lvgl.PANEL_IF_MIPI_DSI == 2)
assert(lvgl.SYMBOL.OK == utf8.char(0xF00C))
assert(lvgl.SYMBOL.CAT == utf8.char(0xF6BE))
for name, glyph in pairs(lvgl.SYMBOL) do
    assert(type(name) == "string" and utf8.len(glyph) == 1)
end
for key in pairs(display) do assert(key == "open" or key == "color" or key == "load_font") end

-- Input validation precedes the asynchronous-job and unavailable-display errors.
set_async_job(false)
fails("buffer_lines must be positive", lvgl.init, {buffer_lines = 0})
fails("tick_ms must be positive", lvgl.init, {tick_ms = 0})
fails("task_period_ms must be positive", lvgl.init, {task_period_ms = -1})
fails("option 'buffer_lines' must be an integer", lvgl.init, {buffer_lines = 1.5})
fails("option 'tick_ms' must be an integer", lvgl.init, {tick_ms = "5"})
fails("table expected", lvgl.init, false)
fails("table expected", lvgl.init, nil, nil, nil, nil, nil, false)
fails("requires an asynchronous Lua job context", lvgl.init)
set_async_job(true)
local unsupported = "lvgl open display session failed: ESP_ERR_NOT_SUPPORTED"
fails(unsupported, lvgl.init)
fails(unsupported, lvgl.init, {buffer_lines = 40, tick_ms = 5, task_period_ms = 10})
-- Sixth-argument options have precedence over ignored legacy positional values.
fails(unsupported, lvgl.init, false, false, -1, -1, -1, {})
fails("tick_ms must be positive", lvgl.init, {tick_ms = 5}, nil, nil, nil, nil, {tick_ms = 0})
assert(lvgl.deinit() and lvgl.deinit())
for _, key in ipairs({"screen", "create_screen", "run"}) do
    fails("lvgl runtime is not initialized", lvgl[key], false)
end
fails("number expected", lvgl.process_events, {})
fails("lvgl runtime is not initialized", lvgl.process_events, 0)
for _, key in ipairs({"object", "container", "label", "button", "bar", "slider", "image", "line",
    "arc", "spinner", "scale", "checkbox", "switch", "dropdown", "roller", "keyboard", "list",
    "textarea", "table", "buttonmatrix", "calendar", "canvas", "imagebutton", "led", "menu",
    "spangroup", "spinbox", "tabview", "tileview", "window", "eaf"}) do
    fails("lvgl object expected", lvgl[key])
    fails("lvgl object expected", lvgl[key], {})
end
fails(CHART_ENABLED and "lvgl object expected" or "lvgl chart is not enabled in firmware", lvgl.chart)
fails("lvgl object expected", lvgl.msgbox, {})
fails("table expected", lvgl.msgbox, nil, false)
fails("lvgl runtime is not initialized", lvgl.msgbox)

local demos = lvgl.demos()
assert(#demos == (DEMO_WIDGETS_ENABLED and 1 or 0))
if DEMO_WIDGETS_ENABLED then
    assert(demos[1] == "widgets")
    fails("lvgl runtime is not initialized", lvgl.demo, "widgets")
end
fails("lvgl demo unavailable: no-such-demo", lvgl.demo, "no-such-demo")
fails("string expected", lvgl.demo, {})
if TINY_TTF then
    fails("font path must be a string or options table", lvgl.font_load, false)
    fails("table expected", lvgl.font_load, "font.ttf", false)
    fails("font size must be positive", lvgl.font_load, {size = 0})
    fails("cache_size must be non-negative", lvgl.font_load, {cache_size = -1})
    fails("option 'size' must be an integer", lvgl.font_load, {size = 1.5})
    fails("lvgl runtime is not initialized", lvgl.font_load, {size = 16, cache_size = 0})
    fails("lvgl runtime is not initialized", lvgl.font_load, 123)
    fails("lvgl runtime is not initialized", lvgl.set_default_font)
    fails("lvgl.font expected", lvgl.set_default_font, {})
else
    fails("LVGL tiny_ttf is disabled", lvgl.font_load, false)
    fails("LVGL tiny_ttf is disabled", lvgl.set_default_font, false)
end

-- These utilities remain working without native display/FreeRTOS/LVGL objects.
assert(display.color(0, 0, 0) & 0xFFFFFFFF == 0xFF000000)
assert(display.color(255, 128, 1, 64) & 0xFFFFFFFF == 0x40FF8001)
assert(display.color(255, 255, 255, 0) & 0xFFFFFFFF == 0x00FFFFFF)
fails("display r must be an integer", display.color, "1", 2, 3)
fails("display r must be in [0, 255]", display.color, -1, 0, 0)
fails("display a must be in [0, 255]", display.color, 0, 0, 0, 256)
fails("table expected", display.open, false)
fails("display framebuffer_count must be an integer", display.open, {framebuffer_count = 1.5})
fails("display framebuffer_count must be 1 or 2", display.open, {framebuffer_count = 0})
fails("display framebuffer_count must be 1 or 2", display.open, {framebuffer_count = 3})
for _, options in ipairs({{}, {framebuffer_count = 1}, {framebuffer_count = 2}}) do
    fails("display open failed: ESP_ERR_NOT_SUPPORTED", display.open, options)
end
-- open uses raw fields; an options metatable must not change its behavior.
fails("display open failed: ESP_ERR_NOT_SUPPORTED", display.open,
      setmetatable({}, {__index = function() error("must not run") end}))
local font = display.load_font(FONT_PATH)
assert(type(font) == "userdata")
font:close()
font:close()
do local scoped <close> = display.load_font(FONT_PATH) end
for _ = 1, 20 do display.load_font(FONT_PATH) end
collectgarbage("collect")
fails("display load_font failed: ESP_ERR_INVALID_SIZE", display.load_font, BAD_FONT_PATH)
fails("display load_font failed: ESP_ERR_NOT_FOUND", display.load_font, FONT_PATH .. ".missing")
fails("string expected", display.load_font, false)
assert(lvgl.deinit())
