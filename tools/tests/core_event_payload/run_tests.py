#!/usr/bin/env python3
"""Host regression for the core out_message response payload."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
SOURCE = ROOT / "components/claw_modules/claw_core/src/claw_core_events.c"
CJSON = ROOT / "application/edge_agent/managed_components/espressif__cjson/cJSON"


def function(source: str, name: str) -> str:
    match = re.search(r"(?m)^static esp_err_t " + re.escape(name) + r"\s*\([^;]*?\)\s*\n\{",
                      source)
    if not match:
        raise SystemExit("production payload helper not found")
    depth = 1
    index = match.end()
    while index < len(source) and depth:
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
        index += 1
    if depth:
        raise SystemExit("unbalanced production payload helper")
    return source[match.start():index] + "\n"


def main() -> int:
    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall",
             "-Wextra", "-Werror", "-Wno-deprecated-declarations",
             "-I", str(CJSON)]
    with tempfile.TemporaryDirectory(prefix="claw-core-payload-") as directory:
        work = Path(directory)
        (work / "payload_function.inc").write_text(
            "/* Extracted verbatim from claw_core_events.c. */\n"
            + function(SOURCE.read_text(), "build_response_payload_json"))
        binary = work / "test_core_event_payload"
        subprocess.run(flags + ["-I", str(work), str(HERE / "test_core_event_payload.c"),
                                str(CJSON / "cJSON.c"), "-lm", "-o", str(binary)],
                       check=True)
        subprocess.run([str(binary)], check=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
