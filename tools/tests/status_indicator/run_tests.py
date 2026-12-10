#!/usr/bin/env python3
"""Compile the production LED controller against a small hardware/lease fake."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]
APP = ROOT / 'application' / 'edge_agent'
HERE = Path(__file__).resolve().parent

HEADERS = {
    'sdkconfig.h': '''#pragma once
#define CONFIG_APP_CLAW_LUA_MODULE_LED_STRIP 1
#define CONFIG_ESP_BOARD_NAME "esp32_s3_n16r8"
''',
    'claw_hw_registry.h': '''#pragma once
#include <stddef.h>
#include <stdint.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_INVALID_ARG 0x102
#define CLAW_HW_ERR_CONFLICT 0x7c01
#define CLAW_HW_KEY_SIZE 48
#define CLAW_HW_CLAIM_INVALID UINT64_C(0)
typedef void *claw_hw_registry_handle_t;
typedef uint64_t claw_hw_claim_id_t;
typedef struct {
    const char *owner;
    const char *const *resources;
    size_t resource_count;
} claw_hw_claim_config_t;
esp_err_t claw_hw_registry_claim(claw_hw_registry_handle_t, const claw_hw_claim_config_t *, claw_hw_claim_id_t *);
esp_err_t claw_hw_registry_release(claw_hw_registry_handle_t, claw_hw_claim_id_t);
const char *claw_hw_key_gpio(char *, size_t, int);
''',
    'led_strip.h': '''#pragma once
#include "claw_hw_registry.h"
typedef void *led_strip_handle_t;
typedef struct {
    int strip_gpio_num;
    uint32_t max_leds;
    int led_model;
    int color_component_format;
} led_strip_config_t;
#define LED_MODEL_WS2812 1
#define LED_STRIP_COLOR_COMPONENT_FMT_GRB 2
esp_err_t led_strip_set_pixel(led_strip_handle_t, uint32_t, uint32_t, uint32_t, uint32_t);
esp_err_t led_strip_refresh(led_strip_handle_t);
esp_err_t led_strip_del(led_strip_handle_t);
''',
    'led_strip_rmt.h': '''#pragma once
#include "led_strip.h"
#define RMT_CLK_SRC_DEFAULT 0
typedef struct { int clk_src; uint32_t resolution_hz; } led_strip_rmt_config_t;
esp_err_t led_strip_new_rmt_device(const led_strip_config_t *, const led_strip_rmt_config_t *, led_strip_handle_t *);
''',
    'led_strip_types.h': '',
}


def main():
    with tempfile.TemporaryDirectory(prefix='esp-claw-indicator-') as directory:
        work = Path(directory)
        for name, content in HEADERS.items():
            (work / name).write_text(content, encoding='utf-8')
        flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-g',
                 '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                 '-I', str(work), '-I', str(APP / 'components/app_config/include'),
                 '-I', str(APP / 'main')]
        compiler = os.environ.get('CC', 'cc')
        sources = [str(APP / 'components/app_config/app_indicator.c'),
                   str(APP / 'main/app_status_indicator.c')]
        env = dict(os.environ)
        env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
        env.setdefault('UBSAN_OPTIONS', 'halt_on_error=1')
        for test in ('test_indicator.c', 'test_recovery.c',
                     'test_delete_failure.c', 'test_budget.c'):
            binary = work / (Path(test).stem)
            subprocess.run([compiler, *flags, *sources, str(HERE / test),
                            '-o', str(binary)], check=True)
            subprocess.run([str(binary)], env=env, check=True)

        # A profile with the module disabled must not reference the LED SDK.
        (work / 'sdkconfig.h').write_text('#define CONFIG_APP_CLAW_LUA_MODULE_LED_STRIP 0\n', encoding='utf-8')
        (work / 'unsupported.c').write_text('''#include <assert.h>
#include "app_status_indicator.h"
int main(void) {
    app_indicator_status_t out;
    app_status_indicator_update((void *)1, APP_INDICATOR_DEFAULT,
                                APP_INDICATOR_IDLE, 0, &out);
    assert(!out.supported && !out.owned && !out.rgb_known);
    return 0;
}
''', encoding='utf-8')
        subprocess.run([compiler, *flags, *sources, str(work / 'unsupported.c'),
                        '-o', str(binary)], check=True)
        subprocess.run([str(binary)], env=env, check=True)
        print('PASS: module-disabled profile has no LED driver dependency')


if __name__ == '__main__':
    main()
