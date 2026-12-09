#!/usr/bin/env python3
"""Build focused host regressions from the actual production function bodies."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
SCHED = ROOT / "components/claw_capabilities/cap_scheduler/src"
FILES = ROOT / "application/edge_agent/components/http_server/http_server_files_api.c"


def definitions(path, names):
    text = path.read_text()
    result = []
    for name in names:
        pattern = (r"^(?:static )?[\w *]+\b" + re.escape(name)
                   + r"\([^;]*?\)\s*\n\{.*?^\}")
        matches = list(re.finditer(pattern, text, re.M | re.S))
        if len(matches) != 1:
            raise RuntimeError(f"Expected one definition of {name} in {path}")
        result.append(matches[0][0])
    return "\n\n".join(result) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cjson-dir", type=Path, required=True)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    cjson = args.cjson_dir.resolve()
    if not all((cjson / name).is_file() for name in ("cJSON.c", "cJSON.h")):
        parser.error("--cjson-dir must contain cJSON.c and cJSON.h")
    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall",
             "-Wextra", "-Werror", "-fno-omit-frame-pointer"]
    if args.sanitize:
        flags.extend(["-fsanitize=address,undefined", "-no-pie"])
    with tempfile.TemporaryDirectory(prefix="claw-automation-drafts-") as directory:
        temp = Path(directory)
        fragments = {
            "cap.inc": (SCHED / "claw_automation_cap.c",
                        ["copy_json", "execute_list", "execute_draft"]),
            "runtime.inc": (SCHED / "claw_automation.c",
                            ["claw_automation_discard_draft", "claw_automation_create_draft"]),
            "store.inc": (SCHED / "claw_automation_store.c",
                          ["draft_id_valid", "draft_filename_id", "draft_path", "draft_path_available"]),
            "upload.inc": (FILES, ["files_upload_handler"]),
        }
        for file, (source, names) in fragments.items():
            (temp / file).write_text(definitions(source, names))
        for test, sources, includes in (
            ("test_drafts", [str(cjson / "cJSON.c")], ["-I" + str(cjson)]),
            ("test_upload", [], []),
        ):
            executable = temp / test
            subprocess.run(flags + ["-I" + str(temp)] + includes +
                           [str(HERE / (test + ".c"))] + sources +
                           ["-lm", "-o", str(executable)], check=True)
            subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
