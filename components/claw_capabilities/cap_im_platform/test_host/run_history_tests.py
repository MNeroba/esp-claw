#!/usr/bin/env python3
"""Exercise the production Telegram history actions with host storage/transport fixtures."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
COMPONENTS = HERE.parents[2]
MODULES = COMPONENTS / "claw_modules"
SHIMS = MODULES / "claw_endpoint/test_host/include"
REPO = COMPONENTS.parent


def function(source, name):
    """Extract a real definition, ignoring braces in literals and comments."""
    match = re.search(r"(?m)^(?:static\s+)?(?:esp_err_t|void)\s+" + re.escape(name)
                      + r"\s*\([^;]*?\)\s*\{", source)
    if not match:
        raise ValueError(f"Missing production definition: {name}")
    position, depth, state = match.end() - 1, 0, "code"
    while position < len(source):
        char = source[position]
        pair = source[position:position + 2]
        if state in ('"', "'"):
            if char == "\\":
                position += 2
                continue
            if char == state:
                state = "code"
        elif state == "line":
            if char == "\n":
                state = "code"
        elif state == "block":
            if pair == "*/":
                state = "code"
                position += 2
                continue
        elif pair in ("//", "/*"):
            state = "line" if pair == "//" else "block"
            position += 2
            continue
        elif char in ('"', "'"):
            state = char
        elif char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if not depth:
                return source[match.start():position + 1]
        position += 1
    raise ValueError(f"Unterminated production definition: {name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cjson-dir", type=Path, default=(
        REPO / "application/edge_agent/managed_components/espressif__cjson/cJSON"))
    args = parser.parse_args()
    if not (args.cjson_dir / "cJSON.c").exists():
        parser.error("Supply --cjson-dir with cJSON.c and cJSON.h")
    includes = [HERE / "include", SHIMS, args.cjson_dir,
                HERE.parent / "src", HERE.parent / "include"]
    includes += [MODULES / name / "include" for name in (
        "claw_cap", "claw_core", "claw_manager", "claw_memory", "claw_utils")]
    sources = [HERE / "test_history.c",
               HERE.parent / "src/cap_im_tg_history.c",
               HERE.parent / "src/cap_im_tg_kb.c",
               HERE.parent / "src/cap_im_tg_i18n.c",
               MODULES / "claw_utils/src/claw_utils_string.c"]
    with tempfile.TemporaryDirectory(prefix="claw-tg-history-") as temporary:
        build = Path(temporary)
        registry = (HERE.parent / "src/cap_im_tg_registry.c").read_text()
        dialog = (HERE.parent / "src/cap_im_tg_cmd_dialog.c").read_text()
        (build / "registry_callbacks.inc").write_text("\n\n".join([
            function(dialog, "cap_im_tg_cmd_retry"),
            function(registry, "cap_im_tg_run_command"),
            function(registry, "cap_im_tg_cb_confirm"),
            function(registry, "cap_im_tg_registry_handle_callback"),
        ]))
        binary = build / "test_history"
        command = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall", "-Wextra",
                   "-Werror", "-Wno-unused-parameter", "-Wno-unused-const-variable",
                   "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                   "-include", str(SHIMS / "host_compat.h")]
        command += ["-I" + str(path) for path in [build, *includes]]
        # Suppress the Apple SDK's sprintf(3) deprecation only for the vendored
        # cJSON source; test and production code stay warnings-as-errors.
        cjson_object = build / "cJSON.o"
        cjson_flags = command + (["-Wno-deprecated-declarations"] if sys.platform == "darwin" else [])
        subprocess.run(cjson_flags + ["-c", str(args.cjson_dir / "cJSON.c"),
                                      "-o", str(cjson_object)], check=True)
        command += [str(path) for path in sources] + [str(cjson_object), "-lm", "-o", str(binary)]
        subprocess.run(command, check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
