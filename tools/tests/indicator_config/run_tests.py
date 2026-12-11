#!/usr/bin/env python3
"""Host regression for the optional LED indicator setting (RGB-03).

Run from the repository root:

    python3 tools/tests/indicator_config/run_tests.py

The test compiles the production app-config loader and indicator parser with
ASan/UBSan. A fake settings store injects the NVS outcomes that matter for an
optional setting: missing key, empty value, invalid text, wrong type, oversized
value and a read error. It also checks that loading an unreadable indicator key
never writes NVS, that unrelated valid settings survive, and that the SEC-03
batch save still restores the previous snapshot when its commit fails.

No ESP-IDF build, real NVS, network or hardware is involved.
"""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]
APP = ROOT / 'application' / 'edge_agent'
HERE = Path(__file__).resolve().parent

FAKE_HEADERS = {
    'esp_err.h': '''#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_INVALID_SIZE 0x104
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_NVS_NOT_FOUND 0x1102
#define ESP_ERR_NVS_TYPE_MISMATCH 0x1103
#define ESP_ERR_NVS_INVALID_LENGTH 0x1104
const char *esp_err_to_name(esp_err_t code);
''',
    'esp_log.h': '''#pragma once
#define ESP_LOGE(tag, fmt, ...) do { (void)(tag); } while (0)
#define ESP_LOGW(tag, fmt, ...) do { (void)(tag); } while (0)
#define ESP_LOGI(tag, fmt, ...) do { (void)(tag); } while (0)
#define ESP_LOGD(tag, fmt, ...) do { (void)(tag); } while (0)
''',
    'esp_check.h': '''#pragma once
#include "esp_err.h"
#define ESP_RETURN_ON_ERROR(expr, tag, fmt, ...) \\
    do { esp_err_t err__ = (expr); if (err__ != ESP_OK) { (void)(tag); return err__; } } while (0)
#define ESP_RETURN_ON_FALSE(cond, err, tag, fmt, ...) \\
    do { if (!(cond)) { (void)(tag); return (err); } } while (0)
''',
    'nvs.h': '#pragma once\n',
}


def main():
    compiler = os.environ.get('CC', 'cc')
    env = dict(os.environ)
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    env.setdefault('UBSAN_OPTIONS', 'halt_on_error=1')

    with tempfile.TemporaryDirectory(prefix='esp-claw-indicator-config-') as directory:
        work = Path(directory)
        for name, content in FAKE_HEADERS.items():
            (work / name).write_text(content, encoding='utf-8')

        flags = [
            '-std=gnu11',
            '-Wall',
            '-Wextra',
            '-Werror',
            '-g',
            '-fsanitize=address,undefined',
            '-fno-omit-frame-pointer',
            # Portable strlcpy for hosts whose libc does not provide it.
            '-Dstrlcpy=host_strlcpy',
            '-DCONFIG_APP_WIFI_SSID="wifi-default"',
            '-DCONFIG_APP_WIFI_PASSWORD="wifi-password-default"',
            '-DCONFIG_APP_SEARCH_HTTP_ALLOWLIST="allowed.example"',
            '-I', str(work),
            '-I', str(APP / 'components/app_config/include'),
            '-I', str(ROOT / 'components/common/settings/include'),
            '-I', str(ROOT / 'components/common/app_claw/include'),
            '-I', str(ROOT / 'components/common/claw_hw_registry/include'),
        ]

        binary = work / 'test_indicator_config'
        sources = [
            str(APP / 'components/app_config/app_config.c'),
            str(APP / 'components/app_config/app_config_validate.c'),
            str(APP / 'components/app_config/app_indicator.c'),
            str(HERE / 'test_indicator_config.c'),
        ]
        subprocess.run([compiler, *flags, *sources, '-o', str(binary)], check=True)
        subprocess.run([str(binary)], env=env, check=True)


if __name__ == '__main__':
    main()
