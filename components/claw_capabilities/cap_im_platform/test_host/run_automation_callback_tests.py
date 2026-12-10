#!/usr/bin/env python3
"""Compile and run the AUTO-06 Telegram automation callback host tests.

Only the callback and its two argument parsers are extracted from production;
interactive delivery, localization and Automation Manager calls are scripted.
"""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
SOURCE = HERE.parent / "src" / "cap_im_tg_cmd_automation.c"
NAMES = [
    "cap_im_tg_automation_close_error",
    "cap_im_tg_automation_split_arg",
    "cap_im_tg_automation_parse_offset",
    "cap_im_tg_cmd_automation_callback",
]


def definitions(path, names):
    text = path.read_text()
    result = []
    for name in names:
        pattern = (r"^(?:static )?[\w *]+\b" + re.escape(name)
                   + r"\([^;]*?\)\s*\n\{.*?^\}")
        matches = list(re.finditer(pattern, text, re.M | re.S))
        if len(matches) != 1:
            raise RuntimeError(f"Expected one definition of {name} in {path}")
        result.append(matches[0][0])
    return "\n\n".join(result) + "\n"


def main():
    with tempfile.TemporaryDirectory(prefix="claw-tg-automation-") as temporary:
        temp = Path(temporary)
        (temp / "automation_cb.inc").write_text(definitions(SOURCE, NAMES))
        binary = temp / "test_automation_callback"
        command = [
            os.environ.get("CC", "cc"),
            "-std=gnu11",
            "-g",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fsanitize=address,undefined",
            "-fno-omit-frame-pointer",
            "-I" + str(temp),
            str(HERE / "test_automation_callback.c"),
            "-o",
            str(binary),
        ]
        if sys.platform != "darwin":
            command.insert(command.index("-o"), "-no-pie")
        subprocess.run(command, check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
