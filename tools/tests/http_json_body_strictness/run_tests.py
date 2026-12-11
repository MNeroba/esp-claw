#!/usr/bin/env python3
"""Host regression for strict HTTP JSON request-body admission (SEC-01).

Run from the repository root:

    python3 tools/tests/http_json_body_strictness/run_tests.py

Builds the production pure-C validator `http_server_json_body.c` with the
bundled cJSON source under ASan/UBSan. Covers duplicate root and recursive
object keys (including objects in arrays), escaped/Unicode key equivalence,
ordinary strings and arrays, trailing documents, embedded NULs, valid request
payloads and the exact 32 KiB body limit. No ESP-IDF build, network, NVS or
device is involved.
"""

import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
HTTP_SERVER = ROOT / "application/edge_agent/components/http_server"
CJSON = ROOT / "application/edge_agent/managed_components/espressif__cjson/cJSON"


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
    ]
    sanitize = "--no-sanitize" not in sys.argv[1:]
    if sanitize:
        flags += ["-fsanitize=address,undefined"]

    includes = ["-I" + str(HTTP_SERVER), "-I" + str(CJSON)]
    env = dict(os.environ)
    env.setdefault("ASAN_OPTIONS", "detect_leaks=0")
    env.setdefault("UBSAN_OPTIONS", "halt_on_error=1")

    with tempfile.TemporaryDirectory(prefix="esp-claw-json-strictness-") as temporary:
        build = Path(temporary)
        cjson_object = build / "cJSON.o"
        cjson_flags = flags + ["-I" + str(CJSON)]
        if sys.platform == "darwin":
            # Third-party cJSON uses sprintf(3); keep its SDK deprecation notice
            # out of the project's -Werror scope.
            cjson_flags += ["-Wno-deprecated-declarations"]
        subprocess.run(
            cjson_flags + ["-c", str(CJSON / "cJSON.c"), "-o", str(cjson_object)],
            check=True,
        )

        binary = build / "test_http_json_body_strictness"
        subprocess.run(
            flags
            + includes
            + [
                str(HTTP_SERVER / "http_server_json_body.c"),
                str(HERE / "test_http_json_body_strictness.c"),
                str(cjson_object),
                "-o",
                str(binary),
            ],
            check=True,
        )
        subprocess.run([str(binary)], check=True, timeout=60, env=env)
        print("PASS: HTTP JSON request-body strictness host regression")


if __name__ == "__main__":
    main()
