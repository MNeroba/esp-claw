#!/usr/bin/env python3
"""Host lifecycle regression for the production led_strip Lua module (RGB-02).

Run from the repository root:

    python3 tools/tests/led_strip_lifecycle/run_tests.py

The real managed Lua VM, the production led_strip Lua bindings and the real
claw_hw_registry are compiled together. Only the led_strip SDK and the thin
cap_lua_hw lease wrapper are faked, which lets the tests inject persistent and
transient delete/release failures and observe ownership without an ESP-IDF
build or hardware. ASan and UBSan are enabled.
"""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
APP = ROOT / 'application' / 'edge_agent'
MODULE = ROOT / 'components/lua_modules/lua_module_led_strip'
CAP_LUA = ROOT / 'components/claw_capabilities/cap_lua'
REGISTRY = ROOT / 'components/common/claw_hw_registry'
HOST_FREERTOS = ROOT / 'tools/tests/core_response_dispatch'

FAKE_HEADERS = {
    'esp_err.h': '''#pragma once
#include <stddef.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_INVALID_SIZE 0x104
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_NOT_SUPPORTED 0x106
#define ESP_ERR_TIMEOUT 0x107
const char *esp_err_to_name(esp_err_t err);
''',
    'esp_log.h': '''#pragma once
void host_log_event(char level, const char *tag, const char *format, ...);
#define ESP_LOGE(tag, ...) host_log_event('E', (tag), __VA_ARGS__)
#define ESP_LOGW(tag, ...) host_log_event('W', (tag), __VA_ARGS__)
#define ESP_LOGI(tag, ...) host_log_event('I', (tag), __VA_ARGS__)
#define ESP_LOGD(tag, ...) host_log_event('D', (tag), __VA_ARGS__)
''',
    'cap_lua.h': '''#pragma once
#include "esp_err.h"
#include "lua.h"
typedef void (*cap_lua_exit_cleanup_fn_t)(lua_State *L);
esp_err_t cap_lua_register_module(const char *name, lua_CFunction open_fn);
esp_err_t cap_lua_register_exit_cleanup(cap_lua_exit_cleanup_fn_t cleanup_fn);
''',
    'led_strip.h': '''#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
typedef struct host_led_strip *led_strip_handle_t;
typedef struct {
    int strip_gpio_num;
    uint32_t max_leds;
    int led_model;
    int color_component_format;
    struct { bool invert_out; } flags;
} led_strip_config_t;
#define LED_MODEL_WS2812 1
#define LED_STRIP_COLOR_COMPONENT_FMT_GRB 2
esp_err_t led_strip_set_pixel(led_strip_handle_t, uint32_t, uint32_t, uint32_t, uint32_t);
esp_err_t led_strip_refresh(led_strip_handle_t);
esp_err_t led_strip_clear(led_strip_handle_t);
esp_err_t led_strip_del(led_strip_handle_t);
''',
    'led_strip_rmt.h': '''#pragma once
#include "led_strip.h"
#define RMT_CLK_SRC_DEFAULT 0
typedef struct {
    int clk_src;
    uint32_t resolution_hz;
    uint32_t mem_block_symbols;
    struct { int with_dma; } flags;
} led_strip_rmt_config_t;
esp_err_t led_strip_new_rmt_device(const led_strip_config_t *, const led_strip_rmt_config_t *, led_strip_handle_t *);
''',
    'led_strip_types.h': '',
}

TESTS = ('test_lifecycle.c', 'test_persistent_delete.c', 'test_persistent_release.c')
LIGHT_SWITCH = APP / 'fatfs_image/storage/skills/light_switch/scripts/led_strip_switch.lua'
LUA_EXCLUDED = {'lua.c', 'luac.c', 'onelua.c', 'ltests.c'}


def compile_object(cc: str, source: Path, output: Path, flags: list[str]) -> None:
    subprocess.run([cc, *flags, '-c', str(source), '-o', str(output)], check=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--managed-components', type=Path,
                        default=APP / 'managed_components')
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    args = parser.parse_args()
    lua = args.managed_components.resolve() / 'espressif__lua/lua'
    if not (lua / 'lua.h').is_file() or not (lua / 'lapi.c').is_file():
        parser.error('fetch managed Lua with ESP-IDF, or pass --managed-components')

    sanitize = ['-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    common = ['-std=c11', '-O1', '-g', *sanitize, '-pthread']
    includes = [
        '-I', str(HERE),
        '-I', str(MODULE / 'src'),
        '-I', str(CAP_LUA / 'include'),
        '-I', str(REGISTRY / 'include'),
        '-I', str(HOST_FREERTOS / 'include'),
        '-I', str(lua),
    ]

    with tempfile.TemporaryDirectory(prefix='esp-claw-led-strip-') as temporary:
        build = Path(temporary)
        for name, content in FAKE_HEADERS.items():
            (build / name).write_text(content, encoding='utf-8')
        fake_include = ['-I', str(build)]
        production_flags = [*common, *fake_include, *includes,
                            '-DLUA_MODULE_LED_STRIP_HOST_TEST',
                            '-Wall', '-Wextra', '-Werror']
        firmware_flags = [*common, *fake_include, *includes,
                          '-Wall', '-Wextra', '-Werror']
        lua_flags = [*common, '-I', str(lua), '-DLUA_USE_LINUX']
        # Firmware profile: the host-test hooks must not be required.
        compile_object(args.cc, MODULE / 'src/lua_module_led_strip.c',
                       build / 'lua_module_led_strip.firmware.o', firmware_flags)

        lua_objects = []
        for source in sorted(lua.glob('*.c')):
            if source.name in LUA_EXCLUDED:
                continue
            output = build / f'lua-{source.stem}.o'
            compile_object(args.cc, source, output, lua_flags)
            lua_objects.append(output)

        syntax_flags = [*common, *includes, '-Wall', '-Wextra', '-Werror']
        syntax_object = build / 'check_skill_syntax.o'
        compile_object(args.cc, HERE / 'check_skill_syntax.c',
                       syntax_object, syntax_flags)
        syntax_binary = build / 'check_skill_syntax'
        subprocess.run([args.cc, *sanitize, *lua_objects, syntax_object,
                        '-lm', '-ldl', '-o', str(syntax_binary)], check=True)
        subprocess.run([str(syntax_binary), str(LIGHT_SWITCH)], check=True)

        shared_objects = []
        for source, flags in (
            (MODULE / 'src/lua_module_led_strip.c', production_flags),
            (REGISTRY / 'src/claw_hw_registry.c', production_flags),
            (HOST_FREERTOS / 'host_freertos.c', production_flags),
            (HERE / 'host_fixture.c', production_flags),
        ):
            output = build / f'{source.stem}.o'
            compile_object(args.cc, source, output, flags)
            shared_objects.append(output)

        env = dict(os.environ)
        env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
        env.setdefault('UBSAN_OPTIONS', 'halt_on_error=1')
        for test in TESTS:
            test_object = build / f'{Path(test).stem}.o'
            compile_object(args.cc, HERE / test, test_object, production_flags)
            binary = build / Path(test).stem
            subprocess.run([args.cc, *sanitize, '-pthread', *shared_objects,
                            test_object, *lua_objects, '-lm', '-ldl', '-o', str(binary)],
                           check=True)
            subprocess.run([str(binary)], check=True, timeout=120, env=env)


if __name__ == '__main__':
    main()
