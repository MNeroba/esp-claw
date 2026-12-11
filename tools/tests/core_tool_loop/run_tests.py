#!/usr/bin/env python3
"""Run the CORE-01/CORE-02 claw_core tool-loop regression on a host.

The tool-round orchestration, cancellation message, outcome publication, tool
result builder and bounded mailbox are extracted verbatim from the production
translation units, so the test cannot drift into a reimplementation. The real
`claw_core_internal.h` state layout, the real cancellation gate, the real cJSON
implementation and the real automation retry predicate are used. Only the
capability, context-persistence and log/LLM boundaries are doubles.

Every allocation owned by the extracted production code is registered by a
tracked allocator (malloc/calloc/realloc/strdup/free are remapped inside the
generated translation units only), so each scenario must return the live count
to zero.

Run from the repository root:

    python3 tools/tests/core_tool_loop/run_tests.py --sanitize

No ESP-IDF, board, LLM endpoint or network is required and no full `idf.py
build` is performed by this suite.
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
MODULES = ROOT / "components/claw_modules"
CORE = MODULES / "claw_core"
CORE_SRC = CORE / "src"
ENDPOINT = MODULES / "claw_endpoint"
SCHEDULER = ROOT / "components/claw_capabilities/cap_scheduler"
DEFAULT_CJSON = (ROOT / "application/edge_agent/managed_components/"
                 "espressif__cjson/cJSON")

# Functions extracted from each production translation unit. The list mirrors
# the tool-round cancellation/outcome surface; everything else is a test double.
AGENT_LOOP_FUNCTIONS = (
    "rollback_runtime_messages",
    "build_tool_round_failure_message",
    "claw_core_tool_round_run",
    "set_cancel_outcome_message",
    "apply_tool_round_outcome",
)
CONTEXT_FUNCTIONS = (
    "claw_core_append_assistant_tool_calls",
    "truncate_message_array",
    "claw_core_append_tool_results_messages",
    "claw_core_finish_from_plain_text",
)
UTILS_FUNCTIONS = (
    "claw_core_append_tool_summary_line",
)
PERSIST_FUNCTIONS = (
    "persist_context_batch_if_configured",
    "claw_core_persist_context_tool_round_if_configured",
    "claw_core_context_persistence_complete",
    "claw_core_build_context_failure_trace",
)
CONTROL_FUNCTIONS = (
    "claw_core_control_take_run_inbox_http_abort",
    "claw_core_control_cancel_request",
    "claw_core_control_cancel_requested",
)
INBOX_FUNCTIONS = (
    "claw_core_agent_loop_phase_is_insertable",
    "queue_inbox_message_locked",
    "claw_core_ingress_clear_run_inbox_locked",
)
MAILBOX_FUNCTIONS = (
    "response_waiter_bit_alloc_locked",
    "claw_core_response_push",
    "remove_response_locked",
    "move_response_item",
    "response_receive_for_impl",
    "claw_core_response_receive_for",
    "claw_core_response_free",
)


def definitions(path: Path, names: tuple[str, ...]) -> str:
    """Return the production bodies in source order with #line diagnostics."""
    source = path.read_text()
    pieces = []
    for name in names:
        # Production definitions and their final braces begin at column zero.
        # Reject ambiguous/missing matches instead of testing a stale copy.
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
    parser.add_argument("--cjson-dir", type=Path, default=DEFAULT_CJSON)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    cjson = args.cjson_dir.resolve()
    if not all((cjson / name).is_file() for name in ("cJSON.c", "cJSON.h")):
        parser.error("--cjson-dir must contain cJSON.c and cJSON.h")

    include_dirs = [
        HERE / "include",
        ENDPOINT / "test_host/include",
        cjson,
        CORE_SRC,
        ENDPOINT / "include",
        MODULES / "claw_utils/include",
        CORE / "include",
        SCHEDULER / "include",
    ]
    flags = [
        os.environ.get("CC", "cc"),
        "-std=gnu11",
        "-g",
        "-O1",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-Wno-unused-parameter",
        "-Wno-macro-redefined",
        "-fno-omit-frame-pointer",
        "-D_POSIX_C_SOURCE=200809L",
        "-pthread",
        "-include", str(ENDPOINT / "test_host/include/host_compat.h"),
    ]
    if args.sanitize:
        flags += ["-fsanitize=address,undefined"]
    flags += ["-I" + str(path) for path in include_dirs]

    with tempfile.TemporaryDirectory(prefix="claw-tool-loop-") as temporary:
        build = Path(temporary)
        (build / "tool_loop_functions.inc").write_text(
            definitions(CORE_SRC / "claw_core_agent_loop.c",
                        AGENT_LOOP_FUNCTIONS))
        (build / "tool_context_functions.inc").write_text(
            definitions(CORE_SRC / "claw_core_context.c", CONTEXT_FUNCTIONS))
        (build / "tool_utils_functions.inc").write_text(
            definitions(CORE_SRC / "claw_core_utils.c", UTILS_FUNCTIONS))
        (build / "tool_persist_functions.inc").write_text(
            definitions(CORE_SRC / "claw_core_context_persist.c",
                        PERSIST_FUNCTIONS))
        (build / "tool_control_functions.inc").write_text(
            definitions(CORE_SRC / "claw_core_control.c", CONTROL_FUNCTIONS))
        (build / "tool_mailbox_functions.inc").write_text(
            definitions(CORE_SRC / "claw_core_messages.c", MAILBOX_FUNCTIONS))
        (build / "tool_inbox_functions.inc").write_text(
            definitions(CORE_SRC / "claw_core_messages.c", INBOX_FUNCTIONS))

        cjson_object = build / "cJSON.o"
        cjson_flags = flags + (["-Wno-deprecated-declarations"]
                               if sys.platform == "darwin" else [])
        subprocess.run(cjson_flags + ["-c", str(cjson / "cJSON.c"),
                                      "-o", str(cjson_object)], check=True)

        binary = build / "test_tool_loop"
        command = flags + ["-I", str(build)]
        command += [str(HERE / "test_tool_loop.c"),
                    str(HERE / "host_sync.c"),
                    str(SCHEDULER / "src/claw_automation_retry.c"),
                    str(cjson_object),
                    "-lm",
                    "-o", str(binary)]
        subprocess.run(command, check=True)

        env = dict(os.environ)
        if args.sanitize:
            # LeakSanitizer is unavailable on Darwin; the tracked allocation
            # accounting still proves exactly-once frees there.
            env.setdefault("ASAN_OPTIONS",
                           "detect_leaks=0" if sys.platform == "darwin"
                           else "detect_leaks=1")
            env.setdefault("UBSAN_OPTIONS", "halt_on_error=1")
        subprocess.run([str(binary)], check=True, timeout=120, env=env)

        # Header/field/API drift check of the production translation units
        # under test against the same stub tree. This is not an ESP-IDF build.
        for source in (CORE_SRC / "claw_core_agent_loop.c",
                       CORE_SRC / "claw_core_control.c"):
            syntax = flags + ["-fsyntax-only", str(source)]
            subprocess.run(syntax, check=True)

        print("PASS: firmware syntax check of the tool-loop production sources")


if __name__ == "__main__":
    main()
