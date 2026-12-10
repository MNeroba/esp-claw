#!/usr/bin/env python3
"""Compile and run the explicit AUTO-05 delivery-retry host tests.

The production pure-policy units ``src/claw_automation_delivery_retry.c`` and
``src/claw_automation_delivery.c`` are compiled as-is; no ESP-IDF, FreeRTOS,
cJSON or transport headers are required. Storage/transport are scripted in the
test. ASan/UBSan and warnings-as-errors are enabled like the other runners.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parent


def main():
    with tempfile.TemporaryDirectory(prefix="claw-automation-delivery-retry-") as temporary:
        binary = Path(temporary) / "test_automation_delivery_retry"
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
            str(HERE / "test_automation_delivery_retry.c"),
            str(COMPONENT / "src" / "claw_automation_delivery_retry.c"),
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
