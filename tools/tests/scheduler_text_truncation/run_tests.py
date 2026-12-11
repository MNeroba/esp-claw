#!/usr/bin/env python3
"""Host regression for UTF-8-safe scheduler text truncation."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
SOURCE = ROOT / "components/claw_capabilities/cap_scheduler/src/cap_scheduler_store.c"


def function(source: str, name: str) -> str:
    match = re.search(r"(?m)^static void " + re.escape(name) + r"\s*\([^;]*?\)\s*\n\{",
                      source)
    if not match:
        raise SystemExit("production truncation helper not found")
    depth = 1
    index = match.end()
    while index < len(source) and depth:
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
        index += 1
    if depth:
        raise SystemExit("unbalanced production truncation helper")
    return source[match.start():index] + "\n"


def main() -> int:
    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall",
             "-Wextra", "-Werror"]
    with tempfile.TemporaryDirectory(prefix="claw-scheduler-text-") as directory:
        work = Path(directory)
        (work / "truncate_function.inc").write_text(
            "/* Extracted verbatim from cap_scheduler_store.c. */\n"
            + function(SOURCE.read_text(), "copy_utf8_bounded"))
        binary = work / "test_truncation"
        subprocess.run(flags + ["-I", str(work), str(HERE / "test_truncation.c"),
                                "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
