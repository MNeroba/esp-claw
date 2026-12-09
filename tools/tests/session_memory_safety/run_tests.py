#!/usr/bin/env python3
"""Compile selected, unmodified production functions with native fault hooks.

No device, real session directory, or firmware test resource is used. Functions
are extracted by name from the current source, not reimplemented in the harness.
"""

import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[3]
SESSION = ROOT / "components/claw_modules/claw_memory/src/claw_memory_session.c"
UTILS = ROOT / "components/claw_modules/claw_memory/src/claw_memory_utils.c"
INTERNAL = ROOT / "components/claw_modules/claw_memory/src/claw_memory_internal.h"
CORE = ROOT / "components/claw_modules/claw_core/include/claw_core.h"


def function(source: str, name: str) -> str:
    match = re.search(
        r"(?m)^[A-Za-z_][A-Za-z_0-9 *]*\b" + re.escape(name)
        + r"\s*\([^;]*?\)\s*\n\{", source
    )
    if not match:
        raise ValueError(f"Production function not found: {name}")
    # This project puts only top-level function-closing braces in column zero.
    end = source.index("\n}", match.end()) + 2
    return source[match.start():end] + "\n"


def declaration(source: str, kind: str, name: str) -> str:
    match = re.search(
        r"typedef " + kind + r"\s*\{[^}]*\}\s*(?:__attribute__\(\(packed\)\)\s*)?"
        + re.escape(name) + r";", source
    )
    if not match:
        raise ValueError(f"Production declaration not found: {name}")
    return match.group(0) + "\n"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cjson-dir", type=Path, required=True)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    if not all((args.cjson_dir / name).is_file() for name in ("cJSON.c", "cJSON.h")):
        parser.error("--cjson-dir must contain cJSON.c and cJSON.h")

    session = SESSION.read_text()
    utils = UTILS.read_text()
    internal = INTERNAL.read_text()
    core = CORE.read_text()
    declarations = [
        '#include "claw_memory_history_window.h"\n',
        declaration(core, "enum", "claw_core_context_record_type_t"),
        declaration(internal, "enum", "claw_memory_backend_format_t"),
    ]
    for name in ("claw_memory_session_index_header_t",
                 "claw_memory_session_index_t", "claw_memory_session_turn_t"):
        declarations.append(declaration(session, "struct", name))
    for source, names in (
        (internal, ("CLAW_MEMORY_DEFAULT_MAX_MESSAGE_CHARS", "CLAW_MEMORY_COMPACT_SUMMARY_MAX",
                    "CLAW_MEMORY_SESSION_SIZE_LIMIT")),
        (session, ("CLAW_MEMORY_SESSION_IDX_MAGIC", "CLAW_MEMORY_SESSION_IDX_VERSION",
                   "CLAW_MEMORY_SESSION_COMPACT_TOOL_TURNS")),
    ):
        for name in names:
            declarations.append(re.search(r"(?m)^#define " + name + r"\s+[^\n]+", source).group(0) + "\n")

    utility_names = (
        "dup_printf", "claw_memory_sanitize_session_id", "claw_memory_session_path_dup",
        "claw_memory_text_buffer_size", "utf8_sequence_len", "utf8_sequence_valid",
        "claw_memory_normalize_session_text", "claw_memory_write_session_raw_record", "file_size_bytes",
    )
    session_names = (
        "session_history_record_type_valid", "session_history_backend_format_valid",
        "session_history_idx_path_dup", "session_history_file_info",
        "session_history_index_header_init", "session_history_index_header_valid",
        "session_history_record_object_len", "session_history_write_index_header",
        "session_history_entry_count_from_idx_size", "session_history_index_free",
        "session_history_close_file", "session_history_read_index_file",
        "session_history_validate_pair", "session_history_read_record_into",
        "session_history_read_record_text", "session_history_append_loaded_record",
        "session_history_backend_mismatch", "session_history_degrade_assistant_final",
        "session_history_load_indexed_json", "session_history_create_empty_pair",
        "session_load_json_unlocked", "session_history_open_pair_for_append",
        "session_history_append_indexed_record", "session_history_analyze_turns",
        "session_history_compact_keep_record", "session_history_plan_compaction",
        "session_history_rewrite_compacted", "session_history_compact_if_needed",
        "session_history_insert_context_note", "claw_memory_history_recent_json",
    )
    functions = [function(utils, name) for name in utility_names]
    functions.extend(function(session, name) for name in session_names)
    with tempfile.TemporaryDirectory(prefix="esp-claw-history-host-") as temporary:
        build = Path(temporary)
        (build / "production_types.inc").write_text("\n".join(declarations))
        (build / "production_functions.inc").write_text("\n".join(functions))
        executable = build / "session_memory_safety"
        command = [os.environ.get("CC", "cc"), "-std=c11", "-D_POSIX_C_SOURCE=200809L",
                   "-Wall", "-Wextra", "-Werror", "-g", "-O1",
                   "-I", str(build), "-I", str(args.cjson_dir), "-I", str(SESSION.parent),
                   str(Path(__file__).with_name("test_session_memory.c")),
                   str(args.cjson_dir / "cJSON.c"), "-lm", "-o", str(executable)]
        if args.sanitize:
            command[1:1] = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)
    print(f"Production functions checked: {len(functions)}; session files remained in temporary storage.")


if __name__ == "__main__":
    main()
