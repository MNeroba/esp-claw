#!/usr/bin/env python3
"""Exercise production progress/Stop code and router session-binding helpers without a board."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
SOURCE = HERE.parent / "src"
REPO = HERE.parents[3]


def function(source, name):
    # These selected functions contain no brace characters inside string literals.
    match = re.search(r"^(?:static\s+)?[A-Za-z_][A-Za-z0-9_ *]*\b" + name +
                      r"\s*\([^;{}]*\)\s*\{", source, re.MULTILINE)
    if not match:
        raise ValueError(f"Production function not found: {name}")
    start = match.start()
    opening = match.end() - 1
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end] + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cjson-dir", type=Path, default=Path(os.environ.get("IDF_PATH", ".")) / "components/json/cJSON")
    args = parser.parse_args()
    if not (args.cjson_dir / "cJSON.c").is_file():
        parser.error("Supply --cjson-dir with cJSON.c and cJSON.h")
    progress = (SOURCE / "cap_im_tg_progress.c").read_text()
    progress = progress.replace('#include "cap_im_tg_internal.h"', '#include "progress_session_host.h"')
    for header in ("claw_agent_mgr.h", "claw_core.h", "claw_task.h", "esp_log.h", "esp_timer.h",
                   "freertos/FreeRTOS.h", "freertos/semphr.h", "freertos/task.h"):
        progress = progress.replace(f'#include "{header}"', "")
    helpers = []
    selections = {
        SOURCE / "cap_im_tg_util.c": ("cap_im_tg_trim", "cap_im_tg_parse_u32"),
        SOURCE / "cap_im_tg_cmd_dialog.c": ("cap_im_tg_cmd_stop",),
        SOURCE / "cap_im_tg.c": ("cap_im_tg_send_message_execute",),
        REPO / "components/claw_modules/claw_manager/src/claw_session_mgr.c":
            ("claw_session_mgr_is_alias_char", "claw_session_mgr_alias_is_valid"),
        REPO / "components/claw_modules/claw_event_router/src/claw_event_router.c":
            ("claw_event_router_bound_session", "claw_event_router_prepare_session_id"),
    }
    for path, names in selections.items():
        source = path.read_text()
        helpers += [function(source, name) for name in names]
    with tempfile.TemporaryDirectory(prefix="claw-tg-progress-") as temporary:
        temporary = Path(temporary)
        (temporary / "progress_production.c").write_text(progress + "\n" + "\n".join(helpers))
        binary = temporary / "test_progress_session"
        command = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
                   "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-I" + str(HERE),
                   "-I" + str(temporary), "-I" + str(args.cjson_dir)]
        # Suppress the Apple SDK's sprintf(3) deprecation only for the vendored
        # cJSON source; test and production code stay warnings-as-errors.
        cjson_object = temporary / "cJSON.o"
        cjson_flags = command + (["-Wno-deprecated-declarations"] if sys.platform == "darwin" else [])
        subprocess.run(cjson_flags + ["-c", str(args.cjson_dir / "cJSON.c"),
                                      "-o", str(cjson_object)], check=True)
        command += [str(HERE / "test_progress_session.c"), str(cjson_object),
                    "-lm", "-o", str(binary)]
        subprocess.run(command, check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
