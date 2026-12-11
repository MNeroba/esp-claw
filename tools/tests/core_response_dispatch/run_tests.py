#!/usr/bin/env python3
"""Run the CORE-04 response dispatch regression on a native host.

The production definitions are extracted from claw_core_messages.c so the
test cannot silently drift into a reimplementation. The real
claw_core_internal.h state layout is used; only the FreeRTOS synchronization
boundary is provided by a pthread-backed mock with a monotonic millisecond
tick. No ESP-IDF, board, LLM endpoint or network is required.
"""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
CORE = ROOT / "components/claw_modules/claw_core"
MESSAGES = CORE / "src/claw_core_messages.c"
CORE_SOURCE = CORE / "src/claw_core.c"

FUNCTIONS = (
    "claw_core_free_response_item",
    "response_waiter_bit_alloc_locked",
    "claw_core_response_push",
    "remove_response_locked",
    "move_response_item",
    "response_receive_for_impl",
    "claw_core_response_receive_for",
    "claw_core_response_free",
)


def definitions(path: Path, names: tuple[str, ...]) -> str:
    source = path.read_text()
    pieces = []
    for name in names:
        pattern = (r"^(?:static )?[\w *]+\b" + re.escape(name)
                   + r"\([^;]*?\)\s*\n\{.*?^\}")
        matches = list(re.finditer(pattern, source, re.M | re.S))
        if len(matches) != 1:
            raise RuntimeError(f"Expected one definition of {name} in {path}")
        match = matches[0]
        line = source.count("\n", 0, match.start()) + 1
        pieces.append((match.start(),
                       f'#line {line} "{path.as_posix()}"\n{match[0]}\n'))
    pieces.sort(key=lambda item: item[0])
    return "\n".join(piece[1] for piece in pieces)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()

    include_dirs = [
        HERE / "include",
        CORE / "src",
        CORE / "include",
        # Real public header for the transient attachment pins referenced by
        # claw_core_messages.c; its esp_err.h resolves to the stub above.
        ROOT / "components/claw_modules/claw_utils/include",
    ]
    common = [
        os.environ.get("CC", "cc"),
        "-std=c11",
        "-g",
        "-O1",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fno-omit-frame-pointer",
        "-D_POSIX_C_SOURCE=200809L",
        "-pthread",
        "-include", str(HERE / "include/host_compat.h"),
    ]
    if args.sanitize:
        common += ["-fsanitize=address,undefined"]

    with tempfile.TemporaryDirectory(prefix="claw-core04-") as temporary:
        build = Path(temporary)
        (build / "production_functions.inc").write_text(
            definitions(MESSAGES, FUNCTIONS))
        # Compile against an exact copy of the production state header so the
        # dependency stubs in include/ are selected instead of the real LLM
        # stack (quoted includes search the including file's directory first).
        (build / "claw_core_internal.h").write_text(
            (CORE / "src/claw_core_internal.h").read_text())
        syntax_sources = []
        for source in (MESSAGES, CORE_SOURCE):
            copy = build / source.name
            copy.write_text(source.read_text())
            syntax_sources.append(copy)

        binary = build / "test_response_dispatch"
        command = common + ["-I" + str(build)]
        command += ["-I" + str(path) for path in include_dirs]
        command += [
            str(HERE / "test_response_dispatch.c"),
            str(HERE / "host_freertos.c"),
            "-o", str(binary),
        ]
        subprocess.run(command, check=True)
        env = dict(os.environ)
        if args.sanitize:
            # LeakSanitizer is unavailable on Darwin; keep ASan/UBSan
            # there and use leak detection where the host supports it.
            env.setdefault("ASAN_OPTIONS",
                           "detect_leaks=0" if sys.platform == "darwin"
                           else "detect_leaks=1")
            env.setdefault("UBSAN_OPTIONS", "halt_on_error=1")
        subprocess.run([str(binary)], check=True, timeout=60, env=env)

        # Firmware syntax check of the two modified production translation
        # units against the same dependency stubs. This is not an ESP-IDF
        # build; it catches header/field/API drift on the host.
        for source in syntax_sources:
            syntax = common + ["-fsyntax-only", "-I" + str(build)]
            syntax += ["-I" + str(path) for path in include_dirs]
            syntax.append(str(source))
            subprocess.run(syntax, check=True)


if __name__ == "__main__":
    main()
