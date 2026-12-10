#!/usr/bin/env python3
"""Compile and run the AUTO-05 automation delivery journal host tests.

The production pure-policy translation unit is compiled as-is; no ESP-IDF,
FreeRTOS, cJSON or transport headers are required. ASan/UBSan and
warnings-as-errors are enabled like the other component host runners.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parent


def main():
    with tempfile.TemporaryDirectory(prefix="claw-automation-delivery-") as temporary:
        binary = Path(temporary) / "test_automation_delivery"
        command = [
            os.environ.get("CC", "cc"),
            "-std=gnu11",
            "-g",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fno-omit-frame-pointer",
            "-fsanitize=address,undefined",
            "-I" + str(COMPONENT / "include"),
            str(HERE / "test_automation_delivery.c"),
            str(COMPONENT / "src" / "claw_automation_delivery.c"),
            "-o",
            str(binary),
        ]
        if sys.platform == "darwin":
            command.insert(5, "-Wno-deprecated-declarations")
        subprocess.run(command, check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
