#!/usr/bin/env python3
"""Run production LLM buffer/JSON ownership code with cJSON on a native host.

Transport tests reuse the endpoint harness and include the actual transport C
file so its static receive-buffer helpers can be fault-injected. Context and
tool-schema tests compile the exact production function definitions with only
the registry/lock boundary adapted; no device filesystem or network is used.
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
ENDPOINT = MODULES / "claw_endpoint/test_host"


def definitions(path: Path, names: list[str]) -> str:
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
        pieces.append(f'#line {line} "{path.as_posix()}"\n{match[0]}\n')
    return "\n".join(pieces)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cjson-dir", type=Path, required=True)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    cjson = args.cjson_dir.resolve()
    if not all((cjson / name).is_file() for name in ("cJSON.c", "cJSON.h")):
        parser.error("--cjson-dir must contain cJSON.c and cJSON.h")
    includes = [HERE / "include", ENDPOINT / "include", cjson, MODULES / "claw_core/src"]
    includes += [MODULES / name / "include" for name in
                 ("claw_endpoint", "claw_utils", "claw_http", "claw_core", "claw_cap")]
    common = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall", "-Wextra",
              "-Werror", "-Wno-unused-parameter", "-Wno-macro-redefined",
              "-fno-omit-frame-pointer",
              "-include", str(ENDPOINT / "include/host_compat.h")]
    if args.sanitize:
        common += ["-fsanitize=address,undefined"]
    common += ["-I" + str(path) for path in includes]
    with tempfile.TemporaryDirectory(prefix="claw-llm-lifetime-") as temporary:
        temp = Path(temporary)
        # Apple SDK headers deprecate sprintf(3). Suppress that third-party
        # notice only while compiling the vendored cJSON translation unit so
        # the test and production sources stay under the project's -Werror.
        cjson_object = temp / "cJSON.o"
        cjson_flags = common + (["-Wno-deprecated-declarations"] if sys.platform == "darwin" else [])
        subprocess.run(cjson_flags + ["-c", str(cjson / "cJSON.c"),
                                      "-o", str(cjson_object)], check=True)
        context = MODULES / "claw_core/src/claw_core_context.c"
        cap = MODULES / "claw_cap/src/claw_cap.c"
        backend = MODULES / "claw_core/src/llm/backends/claw_llm_backend_openai_compatible.c"
        (temp / "context_functions.inc").write_text(definitions(context, [
            "append_message_array_json", "append_tool_array_json"]))
        (temp / "cap_functions.inc").write_text(definitions(cap, [
            "claw_cap_add_capped_description", "claw_cap_build_llm_tools_json"]))
        (temp / "tool_context_functions.inc").write_text(definitions(context, [
            "truncate_message_array",
            "claw_core_append_assistant_tool_calls",
            "claw_core_append_tool_results_messages",
            "claw_core_finish_from_plain_text"]))
        (temp / "tool_utils_functions.inc").write_text(definitions(
            MODULES / "claw_core/src/claw_core_utils.c",
            ["claw_core_append_tool_summary_line"]))
        (temp / "tool_persist_functions.inc").write_text(definitions(
            MODULES / "claw_core/src/claw_core_context_persist.c", [
                "persist_context_batch_if_configured",
                "claw_core_persist_context_tool_round_if_configured",
                "claw_core_context_persistence_complete"]))
        (temp / "tool_agent_loop_functions.inc").write_text(definitions(
            MODULES / "claw_core/src/claw_core_agent_loop.c", [
                "tool_call_is_valid",
                "rollback_runtime_messages"]))
        backend_context = re.search(
            r"^typedef struct \{[^}]*\} openai_compatible_backend_ctx_t;",
            backend.read_text(), re.M)
        if not backend_context:
            raise RuntimeError("Missing production backend context")
        (temp / "backend_init_functions.inc").write_text(backend_context[0] + "\n" +
            definitions(backend, ["dup_printf", "openai_compatible_init", "openai_compatible_deinit"]))
        # Keep the production constant rather than duplicating a test value.
        description_limit = re.search(r"^#define CLAW_CAP_TOOL_DESCRIPTION_MAX .+$",
                                      cap.read_text(), re.M)
        if not description_limit:
            raise RuntimeError("Missing production description limit")
        with (temp / "cap_functions.inc").open("r+") as generated:
            code = generated.read()
            generated.seek(0)
            generated.write(description_limit[0] + "\n" + code)
        json_binary = temp / "test_json_lifetime"
        subprocess.run(common + ["-I" + str(temp), str(HERE / "test_json_lifetime.c"),
                       str(cjson_object), "-lm", "-o", str(json_binary)], check=True)
        subprocess.run([str(json_binary)], check=True)

        tool_binary = temp / "test_tool_outcome"
        subprocess.run(common + ["-I" + str(temp), str(HERE / "test_tool_outcome.c"),
                       str(cjson_object), "-lm", "-o", str(tool_binary)], check=True)
        subprocess.run([str(tool_binary)], check=True)

        sources = [HERE / "test_transport.c", ENDPOINT / "host_crypto.c",
                   ENDPOINT / "host_platform.c",
                   MODULES / "claw_endpoint/src/claw_endpoint.c",
                   MODULES / "claw_endpoint/src/claw_endpoint_static.c",
                   MODULES / "claw_utils/src/claw_utils_string.c",
                   MODULES / "claw_utils/src/claw_utils_file_pin.c",
                   MODULES / "claw_utils/src/claw_utils_attachment_manifest.c",
                   MODULES / "claw_utils/src/claw_utils_attachment_fence.c",
                   MODULES / "claw_utils/src/claw_utils_attachment_store.c",
                   MODULES / "claw_utils/src/claw_utils_file.c",
                   MODULES / "claw_utils/src/claw_utils_file_recovery.c",
                   MODULES / "claw_http/src/claw_http.c",
                   MODULES / "claw_core/src/claw_paths.c",
                   MODULES / "claw_core/src/llm/claw_llm_runtime.c",
                   MODULES / "claw_core/src/llm/media/claw_media_pipeline.c",
                   *sorted((MODULES / "claw_core/src/llm/backends").glob("*.c")),
                   cjson_object]
        transport_binary = temp / "test_transport"
        subprocess.run(common + [str(path) for path in sources] +
                       ["-lm", "-o", str(transport_binary)], check=True)
        subprocess.run([str(transport_binary)], check=True)


if __name__ == "__main__":
    main()
