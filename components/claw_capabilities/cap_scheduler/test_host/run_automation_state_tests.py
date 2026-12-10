#!/usr/bin/env python3
"""Compile and run the AUTO-01/AUTO-02 automation state host tests.

Two production pure-policy translation units are compiled as-is:

* ``src/claw_automation_acceptance.c`` needs no ESP-IDF headers at all;
* ``src/claw_automation_link.c`` only needs the public definition type, so a
  minimal cJSON/FreeRTOS/esp_err stub set is generated in a temporary
  directory. No ESP-IDF, board or real DATA directory is touched.

AddressSanitizer, UndefinedBehaviorSanitizer and warnings-as-errors are
enabled like the other component host runners.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parent


def flags():
    result = [
        os.environ.get("CC", "cc"),
        "-std=gnu11",
        "-g",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fno-omit-frame-pointer",
        "-fsanitize=address,undefined",
        "-I" + str(COMPONENT / "include"),
    ]
    if sys.platform == "darwin":
        result.insert(5, "-Wno-deprecated-declarations")
    return result


def build_acceptance(work):
    binary = work / "test_automation_acceptance"
    subprocess.run(
        flags()
        + [
            str(HERE / "test_automation_acceptance.c"),
            str(COMPONENT / "src" / "claw_automation_acceptance.c"),
            "-o",
            str(binary),
        ],
        check=True,
    )
    subprocess.run([str(binary)], check=True)


def write_stubs(work):
    (work / "freertos").mkdir()
    (work / "freertos" / "FreeRTOS.h").write_text(
        "#pragma once\n"
        "typedef unsigned int UBaseType_t;\n"
        "typedef int BaseType_t;\n"
    )
    (work / "cJSON.h").write_text(
        "#pragma once\n"
        "typedef struct cJSON cJSON;\n"
    )
    (work / "esp_err.h").write_text(
        "#pragma once\n"
        "typedef int esp_err_t;\n"
        "enum { ESP_OK=0, ESP_FAIL=-1, ESP_ERR_NO_MEM=0x101, "
        "ESP_ERR_INVALID_ARG=0x102, ESP_ERR_INVALID_STATE=0x103, "
        "ESP_ERR_INVALID_SIZE=0x104, ESP_ERR_INVALID_RESPONSE=0x105, "
        "ESP_ERR_NOT_FOUND=0x106, ESP_ERR_TIMEOUT=0x107 };\n"
        "static inline const char *esp_err_to_name(esp_err_t err) "
        "{ return err == ESP_OK ? \"ESP_OK\" : \"ESP_ERROR\"; }\n"
    )


def build_link(work):
    write_stubs(work)
    binary = work / "test_automation_link"
    subprocess.run(
        flags()
        + [
            "-I" + str(work),
            str(HERE / "test_automation_link.c"),
            str(COMPONENT / "src" / "claw_automation_link.c"),
            "-o",
            str(binary),
        ],
        check=True,
    )
    subprocess.run([str(binary)], check=True)


def main():
    with tempfile.TemporaryDirectory(prefix="claw-automation-state-") as temporary:
        work = Path(temporary)
        build_acceptance(work)
        build_link(work)


if __name__ == "__main__":
    main()
