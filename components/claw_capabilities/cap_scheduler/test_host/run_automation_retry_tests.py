#!/usr/bin/env python3
"""Compile and run the CORE-02 automation retry/outcome host tests.

The production pure-policy translation unit is compiled as-is; no ESP-IDF,
FreeRTOS or Agent Core headers are required. ASan/UBSan and warnings-as-errors
are enabled like the other component host runners.
"""
import os
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parent


def main():
    with tempfile.TemporaryDirectory(prefix="claw-automation-retry-") as temporary:
        binary = Path(temporary) / "test_automation_retry"
        command = [
            os.environ.get("CC", "cc"),
            "-std=gnu11",
            "-g",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fsanitize=address,undefined",
            "-fno-omit-frame-pointer",
            "-I" + str(COMPONENT / "include"),
            str(HERE / "test_automation_retry.c"),
            str(COMPONENT / "src" / "claw_automation_retry.c"),
            "-o",
            str(binary),
        ]
        subprocess.run(command, check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
