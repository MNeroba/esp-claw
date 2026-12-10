#!/usr/bin/env python3
"""Host regression for durable attachment consumers (STO-03 follow-up).

Run from the repository root:

    python3 tools/tests/attachment_consumers/run_tests.py --sanitize

Compiles the real manifest, process-wide attachment store, mutation fence,
core media pipeline, transient file-pin verifier and session-history annotator.
Only ESP-IDF error/log/FreeRTOS-semaphore adapters and the mbedtls SHA-256 /
Base64 surface are host shims; the production store, verification and encoding
paths are exercised as shipped.

Covered behavior:
- untracked local media keeps the legacy consume path;
- tracked accepted media is consumed, while same-size and size-changing
  replacements fail with an explicit attachment-changed result before Base64;
- a tracked file that disappeared fails with an explicit unavailable result,
  while an untracked missing path keeps the generic error;
- the mutation predicate protects tracked paths, descendants, the manifest
  self-path and unnormalizable targets;
- Web Chat batch tracking, acceptance promotion and relative verification;
- Telegram-owned identity survives store reopen and a changed photo/document
  is rejected before analysis;
- session history is annotated in memory (available/missing/changed/invalid/
  untracked) without rewriting the text, with reference deduplication and a
  bounded response capacity.

No ESP-IDF build, board, network, NVS or real DATA is involved.
"""

import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
UTILS = ROOT / "components/claw_modules/claw_utils"
CORE = ROOT / "components/claw_modules/claw_core"
ENDPOINT = ROOT / "components/claw_modules/claw_endpoint"
HTTP_SERVER = ROOT / "application/edge_agent/components/http_server"
CJSON = ROOT / "application/edge_agent/managed_components/espressif__cjson/cJSON"


def main() -> None:
    if not (CJSON / "cJSON.c").is_file():
        raise SystemExit(f"Missing bundled cJSON at {CJSON}")

    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-O1",
             "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
             "-Wno-deprecated-declarations", "-fno-omit-frame-pointer",
             "-D_GNU_SOURCE", "-pthread"]
    if "--sanitize" in sys.argv[1:]:
        flags += ["-fsanitize=address,undefined"]

    sources = [
        HERE / "test_attachment_consumers.c",
        UTILS / "src/claw_utils_attachment_fence.c",
        UTILS / "src/claw_utils_attachment_manifest.c",
        UTILS / "src/claw_utils_attachment_store.c",
        UTILS / "src/claw_utils_file.c",
        UTILS / "src/claw_utils_file_pin.c",
        CORE / "src/claw_paths.c",
        CORE / "src/llm/media/claw_media_pipeline.c",
        HTTP_SERVER / "http_server_attachment_history.c",
        ENDPOINT / "test_host/host_crypto.c",
        CJSON / "cJSON.c",
    ]
    includes = [
        ENDPOINT / "test_host/include",
        UTILS / "include",
        CORE / "include",
        CORE / "src",
        ENDPOINT / "include",
        CJSON,
        HTTP_SERVER,
    ]

    with tempfile.TemporaryDirectory(prefix="claw-attachment-consumers-") as temporary:
        binary = Path(temporary) / "test_attachment_consumers"
        command = flags + ["-include", str(ENDPOINT / "test_host/include/host_compat.h")]
        command += ["-I" + str(path) for path in includes]
        command += [str(path) for path in sources] + ["-lm", "-o", str(binary)]
        subprocess.run(command, check=True)

        env = dict(os.environ)
        if "--sanitize" in sys.argv[1:]:
            env.setdefault("ASAN_OPTIONS",
                           "detect_leaks=0" if sys.platform == "darwin"
                           else "detect_leaks=1")
            env.setdefault("UBSAN_OPTIONS", "halt_on_error=1")
        subprocess.run([str(binary)], check=True, timeout=90, env=env)
        print("PASS: attachment consumers host regression")


if __name__ == "__main__":
    main()
