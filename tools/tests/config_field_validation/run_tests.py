#!/usr/bin/env python3
"""Host regression for centralized configuration-field validation (SEC-02).

Run from the repository root:

    python3 tools/tests/config_field_validation/run_tests.py

The test compiles the production field catalogue/validator, the production
config POST patch helper, the strict JSON request-body parser, the secret
placeholder helper and the real MCP policy validator with ASan/UBSan. It
exercises every field's default, boundary and invalid domain values, UTF-8
overlong/truncated sequences, decoded-NUL rejection and mixed valid/invalid
request bodies. A fake save callback proves that a rejected body produces no
NVS publication and that a save failure leaves the caller's snapshot intact.

No ESP-IDF build, network, NVS or device is involved.
"""

import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
HERE = Path(__file__).resolve().parent
APP = ROOT / "application" / "edge_agent"
HTTP_SERVER = APP / "components" / "http_server"
APP_CONFIG = APP / "components" / "app_config"
CJSON = APP / "managed_components" / "espressif__cjson" / "cJSON"
MCP = ROOT / "components" / "claw_capabilities" / "cap_mcp_client"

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
#define ESP_ERR_NOT_SUPPORTED 0x106
const char *esp_err_to_name(esp_err_t code);
""",
    "esp_log.h": """#pragma once
#define ESP_LOGE(tag, fmt, ...) do { (void)(tag); } while (0)
#define ESP_LOGW(tag, fmt, ...) do { (void)(tag); } while (0)
#define ESP_LOGI(tag, fmt, ...) do { (void)(tag); } while (0)
#define ESP_LOGD(tag, fmt, ...) do { (void)(tag); } while (0)
""",
}


def main() -> None:
    if not (CJSON / "cJSON.c").is_file():
        raise SystemExit(f"Missing bundled cJSON at {CJSON}")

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
        # Portable strlcpy for hosts whose libc does not provide it.
        "-Dstrlcpy=host_strlcpy",
        '-DCONFIG_APP_WIFI_SSID="wifi-default"',
        '-DCONFIG_APP_WIFI_PASSWORD="wifi-password-default"',
        '-DCONFIG_APP_SEARCH_HTTP_ALLOWLIST="allowed.example"',
        "-I" + str(ROOT / "components" / "common" / "app_claw" / "include"),
        "-I" + str(ROOT / "components" / "common" / "claw_hw_registry" / "include"),
        "-I" + str(MCP / "include"),
        "-I" + str(CJSON),
    ]
    env = dict(os.environ)
    env.setdefault("ASAN_OPTIONS", "detect_leaks=0")
    env.setdefault("UBSAN_OPTIONS", "halt_on_error=1")

    with tempfile.TemporaryDirectory(prefix="esp-claw-config-fields-") as name:
        build = Path(name)
        for header, content in FAKE_HEADERS.items():
            (build / header).write_text(content, encoding="utf-8")

        includes = [
            "-I" + str(build),
            "-I" + str(APP_CONFIG / "include"),
            "-I" + str(HTTP_SERVER),
        ]
        cjson_flags = flags + ["-I" + str(CJSON)]
        if sys.platform == "darwin":
            # Third-party cJSON uses sprintf(3); keep its deprecation notice
            # out of the project's -Werror scope.
            cjson_flags += ["-Wno-deprecated-declarations"]
        cjson_object = build / "cJSON.o"
        subprocess.run(
            cjson_flags + ["-c", str(CJSON / "cJSON.c"), "-o", str(cjson_object)],
            check=True,
        )

        binary = build / "test_config_field_validation"
        sources = [
            str(APP_CONFIG / "app_config_validate.c"),
            str(APP_CONFIG / "app_indicator.c"),
            str(HTTP_SERVER / "http_server_config_patch.c"),
            str(HTTP_SERVER / "http_server_json_body.c"),
            str(HTTP_SERVER / "http_server_secrets.c"),
            str(MCP / "src" / "cap_mcp_policy.c"),
            str(HERE / "test_config_field_validation.c"),
            str(cjson_object),
        ]
        subprocess.run(
            flags + includes + sources + ["-o", str(binary)],
            check=True,
        )
        subprocess.run([str(binary)], env=env, check=True, timeout=120)
        print("PASS: configuration field validation host regression")


if __name__ == "__main__":
    main()
