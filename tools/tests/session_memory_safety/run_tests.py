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
GEN = ROOT / "components/claw_modules/claw_memory/src/claw_memory_session_gen.c"
UTILS = ROOT / "components/claw_modules/claw_memory/src/claw_memory_utils.c"
INTERNAL = ROOT / "components/claw_modules/claw_memory/src/claw_memory_internal.h"
CORE = ROOT / "components/claw_modules/claw_core/include/claw_core.h"

HOST_ESP_ERR = """#pragma once
#include <stddef.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_ARG 1
#define ESP_ERR_INVALID_STATE 2
#define ESP_ERR_INVALID_SIZE 3
#define ESP_ERR_NOT_FOUND 4
#define ESP_ERR_NO_MEM 5
#define ESP_ERR_INVALID_RESPONSE 6
"""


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
    gen = GEN.read_text()
    utils = UTILS.read_text()
    internal = INTERNAL.read_text()
    core = CORE.read_text()
    declarations = [
        '#include "claw_memory_history_window.h"\n',
        '#include "claw_memory_session_gen.h"\n',
        declaration(core, "enum", "claw_core_context_record_type_t"),
        declaration(internal, "enum", "claw_memory_backend_format_t"),
        declaration(core, "struct", "claw_core_context_record_t"),
        declaration(core, "struct", "claw_core_context_persist_batch_t"),
    ]
    for name in ("claw_memory_session_index_header_t",
                 "claw_memory_session_index_t", "claw_memory_session_turn_t",
                 "claw_memory_session_append_record_t",
                 "claw_memory_session_round_journal_header_t",
                 "claw_memory_session_round_journal_t"):
        declarations.append(declaration(session, "struct", name))
    for source, names in (
        (internal, ("CLAW_MEMORY_DEFAULT_MAX_MESSAGE_CHARS", "CLAW_MEMORY_COMPACT_SUMMARY_MAX",
                    "CLAW_MEMORY_SESSION_SIZE_LIMIT")),
        (session, ("CLAW_MEMORY_SESSION_IDX_MAGIC", "CLAW_MEMORY_SESSION_IDX_VERSION",
                   "CLAW_MEMORY_SESSION_COMPACT_TOOL_TURNS",
                   "CLAW_MEMORY_SESSION_TAIL_COPY_CHUNK",
                   "CLAW_MEMORY_SESSION_APPEND_BATCH_MAX",
                   "CLAW_MEMORY_SESSION_ROUND_MAGIC",
                   "CLAW_MEMORY_SESSION_ROUND_VERSION_LEGACY",
                   "CLAW_MEMORY_SESSION_ROUND_VERSION",
                   "CLAW_MEMORY_SESSION_ROUND_KIND_NONE",
                   "CLAW_MEMORY_SESSION_ROUND_KIND_TOOL",
                   "CLAW_MEMORY_SESSION_ROUND_KIND_BATCH")),
    ):
        for name in names:
            declarations.append(re.search(r"(?m)^#define " + name + r"\s+[^\n]+", source).group(0) + "\n")

    utility_names = (
        "dup_printf", "claw_memory_sanitize_session_id", "claw_memory_session_path_dup",
        "claw_memory_text_buffer_size", "utf8_sequence_len", "utf8_sequence_valid",
        "claw_memory_normalize_session_text", "claw_memory_write_session_raw_record", "file_size_bytes",
    )
    gen_names = (
        "session_gen_marker_equal", "session_gen_checksum", "session_gen_join_dup",
        "session_gen_numbered_path_dup", "session_gen_data_path_dup",
        "session_gen_idx_path_dup", "session_gen_slot_path_dup",
        "session_gen_marker_tmp_path_dup", "session_gen_legacy_idx_path_dup",
        "session_gen_unlink_path", "session_gen_delete_generation",
        "session_gen_marker_read", "session_gen_file_size",
        "claw_memory_session_pair_resolve", "claw_memory_session_pair_free",
        "claw_memory_session_gen_paths", "claw_memory_session_gen_unmarked_artifacts_exist",
        "session_gen_write_marker_file", "claw_memory_session_gen_marker_publish",
        "claw_memory_session_gen_cleanup_stale",
        "claw_memory_session_gen_delete_artifacts",
    )
    # Definitions are concatenated in dependency order; every helper is listed
    # before its first caller so the generated translation unit needs no
    # duplicated declarations.
    session_names = (
        "session_history_record_type_valid", "session_history_backend_format_valid",
        "session_history_idx_path_dup", "session_history_blocked_path_dup",
        "session_history_close_file",
        "session_history_round_journal_path_dup",
        "session_history_round_journal_tmp_path_dup",
        "session_history_checksum_update",
        "session_history_round_journal_checksum",
        "session_history_round_journal_legacy_checksum",
        "session_history_round_journal_read",
        "session_history_round_journal_write",
        "session_history_round_journal_remove",
        "session_history_path_exists", "session_history_file_info",
        "session_history_unlink_path", "session_history_session_blocked",
        "session_history_index_header_init", "session_history_index_header_valid",
        "session_history_record_object_len", "session_history_write_index_header",
        "session_history_entry_count_from_idx_size", "session_history_index_free",
        "session_history_read_index_file", "session_history_validate_pair",
        "session_history_stream_size", "session_history_round_tail_entry_valid",
        "session_history_round_tail_complete",
        "session_history_round_recover", "session_history_round_visible_count",
        "session_history_read_record_into",
        "session_history_read_record_text", "session_history_append_loaded_record",
        "session_history_message_role", "session_history_message_role_is",
        "session_history_tool_call_count", "session_history_tool_call_id_at",
        "session_history_tool_result_id", "session_history_tool_round_complete",
        "session_history_tool_result_matches_call",
        "session_history_remove_record_at", "session_history_validate_tool_rounds",
        "session_history_backend_mismatch", "session_history_degrade_assistant_final",
        "session_history_load_indexed_json", "session_history_repair_index_tail",
        "session_history_create_empty_pair",
        "session_load_json_unlocked", "session_history_open_pair_for_append",
        "session_history_build_text_record_json", "session_history_append_rollback",
        "session_history_append_journal_kind", "session_history_append_records",
        "session_history_append_indexed_record",
        "session_history_analyze_turns", "session_history_compact_keep_record",
        "session_history_plan_compaction", "session_history_rewrite_compacted",
        "session_history_compact_if_needed", "claw_memory_session_validate_batch",
        "claw_memory_session_record_text_role",
        "session_history_free_prepared_records", "session_history_prepare_batch",
        "persist_context_unlocked",
        "session_history_insert_context_note", "claw_memory_history_recent_json",
    )
    functions = [function(utils, name) for name in utility_names]
    functions.extend(function(gen, name) for name in gen_names)
    functions.extend(function(session, name) for name in session_names)
    with tempfile.TemporaryDirectory(prefix="esp-claw-history-host-") as temporary:
        build = Path(temporary)
        (build / "esp_err.h").write_text(HOST_ESP_ERR)
        (build / "production_types.inc").write_text("\n".join(declarations))
        (build / "production_functions.inc").write_text("\n".join(functions))
        executable = build / "session_memory_safety"
        command = [os.environ.get("CC", "cc"), "-std=c11", "-D_POSIX_C_SOURCE=200809L",
                   "-D_DARWIN_C_SOURCE",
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
