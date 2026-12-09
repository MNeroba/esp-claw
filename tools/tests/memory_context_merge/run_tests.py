#!/usr/bin/env python3
"""Exercise production persistence and transaction guards without a board or LLM."""

import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
MODULES = ROOT / "components/claw_modules"


def definitions(path: Path, names: tuple[str, ...]) -> str:
    source = path.read_text()
    pieces = []
    for name in names:
        pattern = (r"^(?:static )?[\w *]+\b" + re.escape(name)
                   + r"\([^;]*?\)\s*\n\{.*?^\}")
        matches = list(re.finditer(pattern, source, re.M | re.S))
        if len(matches) != 1:
            raise RuntimeError(f"Expected one production definition of {name} in {path}")
        match = matches[0]
        line = source.count("\n", 0, match.start()) + 1
        pieces.append(f'#line {line} "{path.as_posix()}"\n{match[0]}\n')
    return "\n".join(pieces)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    core = MODULES / "claw_core/src"
    capacity = re.search(r"^#define CLAW_CORE_RUN_INBOX_CAPACITY\s+\d+\s*$",
                         (core / "claw_core_internal.h").read_text(), re.M)
    if not capacity:
        raise RuntimeError("Missing production inbox capacity")
    production = capacity[0] + "\n" + definitions(core / "claw_core_context_persist.c", (
        "persist_context_batch_if_configured", "request_has_context_persistence",
        "claw_core_persist_context_user_messages_if_configured",
        "claw_core_persist_context_tool_round_if_configured",
        "claw_core_persist_context_final_if_configured",
    ))
    production += definitions(MODULES / "claw_memory/src/claw_memory_session.c", (
        "claw_memory_persist_context_callback",
    ))
    transactions = definitions(MODULES / "claw_memory/src/claw_memory.c", (
        "claw_memory_write_revision", "claw_memory_write_revision_bump",
        "claw_memory_write_guard_begin", "claw_memory_write_guard_end",
        "claw_memory_store", "claw_memory_store_with_result",
        "claw_memory_update_with_result", "claw_memory_forget_with_result",
        "claw_memory_recall", "claw_memory_list",
    ))
    with tempfile.TemporaryDirectory(prefix="claw-memory-context-") as temporary:
        build = Path(temporary)
        (build / "production_callbacks.inc").write_text(production)
        (build / "production_transactions.inc").write_text(transactions)
        for name, extra_flags in (
            ("test_context_persist", []),
            ("test_memory_transactions", ["-D_POSIX_C_SOURCE=200809L", "-pthread"]),
        ):
            executable = build / name
            command = [os.environ.get("CC", "cc"), "-std=c11", "-g", "-O1",
                       "-Wall", "-Wextra", "-Werror", "-fno-omit-frame-pointer",
                       "-I" + str(build),
                       "-I" + str(MODULES / "claw_core/include"),
                       "-I" + str(MODULES / "claw_endpoint/test_host/include"),
                       *extra_flags, str(HERE / (name + ".c")), "-o", str(executable)]
            if args.sanitize:
                command[1:1] = ["-fsanitize=address,undefined"]
            subprocess.run(command, check=True)
            subprocess.run([str(executable)], check=True, timeout=30)


if __name__ == "__main__":
    main()
