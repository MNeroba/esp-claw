#!/usr/bin/env python3
"""Compile the real transaction journal/recovery helper on the host.

No linker --wrap: disposable directories and induced permission/namespace
states exercise the real filesystem paths on both macOS and Linux.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
UTILS = ROOT / "components/claw_modules/claw_utils"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()

    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall", "-Wextra",
             "-Werror", "-fno-omit-frame-pointer"]
    if args.sanitize:
        flags += ["-fsanitize=address,undefined"]
        if os.uname().sysname != "Darwin":
            flags += ["-no-pie"]

    with tempfile.TemporaryDirectory(prefix="claw-txn-journal-") as directory:
        work = Path(directory)
        (work / "esp_err.h").write_text(
            "#pragma once\n"
            "typedef int esp_err_t;\n"
            "enum { ESP_OK=0, ESP_FAIL=-1, ESP_ERR_NO_MEM=0x101, "
            "ESP_ERR_INVALID_ARG=0x102, ESP_ERR_INVALID_STATE=0x103, "
            "ESP_ERR_INVALID_SIZE=0x104, ESP_ERR_NOT_FOUND=0x105 };\n"
            "static inline const char *esp_err_to_name(esp_err_t err) "
            "{ return err == ESP_OK ? \"ESP_OK\" : \"ESP_ERROR\"; }\n")
        (work / "esp_log.h").write_text(
            "#pragma once\n"
            "#define ESP_LOGW(tag, ...) do { (void)(tag); } while (0)\n"
            "#define ESP_LOGE ESP_LOGW\n"
            "#define ESP_LOGI ESP_LOGW\n")
        binary = work / "test"
        subprocess.run(
            flags + [
                "-I", str(work),
                "-I", str(UTILS / "include"),
                "-I", str(UTILS / "src"),
                "-DCLAW_UTILS_TXN_SCAN_DEPTH_MAX=3",
                "-DCLAW_UTILS_TXN_SCAN_ENTRIES_MAX=64",
                "-DCLAW_UTILS_TXN_SCAN_TXN_MAX=3",
                str(HERE / "test_txn_journal.c"),
                str(UTILS / "src/claw_utils_file.c"),
                str(UTILS / "src/claw_utils_file_recovery.c"),
                "-o", str(binary),
            ], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
