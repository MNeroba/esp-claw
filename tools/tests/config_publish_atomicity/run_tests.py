#!/usr/bin/env python3
"""Host regression for atomic 45-field configuration publication (SEC-03).

Builds the production app_config.c/app_config_validate.c against an in-memory
fault-injecting settings store. Covers healthy publication, commit failure,
pre-commit write failure, readback mismatch and an unreadable previous
snapshot (which must fail closed before writing any key). No ESP-IDF, NVS,
network or device is involved.
"""

import os
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
APP = ROOT / "application" / "edge_agent"
APP_CONFIG = APP / "components" / "app_config"
SETTINGS = ROOT / "components" / "common" / "settings"

FAKE_HEADERS = {
    "esp_err.h": """#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_INVALID_SIZE 0x104
#define ESP_ERR_NOT_FOUND 0x105
const char *esp_err_to_name(esp_err_t code);
""",
    "esp_log.h": """#pragma once
#define ESP_LOGE(tag, fmt, ...) do { (void)(tag); } while (0)
#define ESP_LOGW(tag, fmt, ...) do { (void)(tag); } while (0)
#define ESP_LOGI(tag, fmt, ...) do { (void)(tag); } while (0)
""",
    "esp_check.h": """#pragma once
#include "esp_log.h"
#define ESP_RETURN_ON_ERROR(expr, tag, fmt, ...) do { \\
    esp_err_t err_rc_ = (expr); \\
    if (err_rc_ != ESP_OK) { ESP_LOGE(tag, fmt, ##__VA_ARGS__); return err_rc_; } \\
} while (0)
""",
    "nvs.h": """#pragma once
#define ESP_ERR_NVS_TYPE_MISMATCH 0x1101
#define ESP_ERR_NVS_INVALID_LENGTH 0x1102
""",
}


def main() -> None:
    compiler = os.environ.get("CC", "cc")
    flags = [
        compiler,
        "-std=gnu11",
        "-g",
        "-O1",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fno-omit-frame-pointer",
        "-fsanitize=address,undefined",
        "-Dstrlcpy=host_strlcpy",
        '-DCONFIG_APP_WIFI_SSID="wifi-default"',
        '-DCONFIG_APP_WIFI_PASSWORD="wifi-password-default"',
        '-DCONFIG_APP_SEARCH_HTTP_ALLOWLIST="allowed.example"',
        "-I" + str(ROOT / "components" / "common" / "app_claw" / "include"),
        "-I" + str(ROOT / "components" / "common" / "claw_hw_registry" / "include"),
        "-I" + str(APP_CONFIG / "include"),
        "-I" + str(SETTINGS / "include"),
    ]
    env = dict(os.environ)
    env.setdefault("ASAN_OPTIONS", "detect_leaks=0")
    env.setdefault("UBSAN_OPTIONS", "halt_on_error=1")

    with tempfile.TemporaryDirectory(prefix="esp-claw-config-publish-") as name:
        build = Path(name)
        for header, content in FAKE_HEADERS.items():
            (build / header).write_text(content, encoding="utf-8")

        binary = build / "test_config_publish_atomicity"
        subprocess.run(
            flags
            + ["-I" + str(build)]
            + [
                str(APP_CONFIG / "app_config.c"),
                str(APP_CONFIG / "app_config_validate.c"),
                str(APP_CONFIG / "app_indicator.c"),
                str(HERE / "test_config_publish_atomicity.c"),
                "-o",
                str(binary),
            ],
            check=True,
        )
        subprocess.run([str(binary)], check=True, timeout=60, env=env)
        print("PASS: atomic configuration publication host regression")


if __name__ == "__main__":
    main()
