#!/usr/bin/env python3
"""Compare Telegram export/help bytes and allocations with frozen 7ae79bc code."""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
COMPONENTS = HERE.parents[2]
MODULES = COMPONENTS / "claw_modules"
SHIMS = MODULES / "claw_endpoint/test_host/include"
BASELINE_SHA256 = "4d0d2d8a7ecc71d8efd2dd49c54f21621f01574e981d18d9f1f76c19a2e70826"


def function(source, name):
    at = source.index(name + "(")
    begin = source.rfind("\n", 0, at) + 1
    return source[begin:source.index("\n}", at) + 3]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cjson-dir", type=Path, default=(
        COMPONENTS.parent / "application/edge_agent/managed_components/espressif__cjson/cJSON"))
    args = parser.parse_args()
    if not (args.cjson_dir / "cJSON.c").is_file():
        parser.error("Supply --cjson-dir containing cJSON.c and cJSON.h")
    baseline = HERE / "fixtures/context_memory_7ae79bc.inc"
    if hashlib.sha256(baseline.read_bytes()).hexdigest() != BASELINE_SHA256:
        raise ValueError("The frozen 7ae79bc fixture changed; do not regenerate it from production")

    context = (HERE.parent / "src/cap_im_tg_cmd_context.c").read_text()
    core = (HERE.parent / "src/cap_im_tg_cmd_core.c").read_text()
    helpers = "\n".join(line for line in (context + "\n" + core).splitlines()
        if line.startswith(("#define CAP_IM_TG_EXPORT_MAX ", "#define CAP_IM_TG_EXPORT_MESSAGES ",
                            "#define CAP_IM_TG_HELP_BUF_SIZE ")))
    helpers += "\n\n" + "\n\n".join(
        function(source, name) for source, name in (
            (context, "cap_im_tg_export_sanitize"),
            (context, "cap_im_tg_export_add_size"),
            (context, "cap_im_tg_export_markdown"),
            (core, "cap_im_tg_append"),
            (core, "cap_im_tg_cmd_help")))
    includes = [HERE, HERE / "include", SHIMS, args.cjson_dir,
                HERE.parent / "src", HERE.parent / "include"]
    includes += [MODULES / name / "include" for name in (
        "claw_cap", "claw_core", "claw_manager", "claw_memory", "claw_utils")]
    with tempfile.TemporaryDirectory(prefix="claw-tg-context-") as temporary:
        build = Path(temporary)
        (build / "context_memory_helpers.inc").write_text(helpers)
        binary = build / "test_context_memory"
        command = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-O1", "-Wall", "-Wextra",
                   "-Werror", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                   "-include", str(SHIMS / "host_compat.h"), "-I" + str(build)]
        command += ["-I" + str(path) for path in includes]
        # Apple SDK headers deprecate sprintf(3); keep that third-party notice
        # out of the project's -Werror without masking warnings in test or
        # production sources.
        cjson_object = build / "cJSON.o"
        cjson_flags = command + (["-Wno-deprecated-declarations"] if sys.platform == "darwin" else [])
        subprocess.run(cjson_flags + ["-c", str(args.cjson_dir / "cJSON.c"),
                                      "-o", str(cjson_object)], check=True)
        command += [str(HERE / "test_context_memory.c"),
                    str(HERE.parent / "src/cap_im_tg_i18n.c"),
                    str(cjson_object), "-lm", "-o", str(binary)]
        subprocess.run(command, check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
