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
UTILS = ROOT / "components/claw_modules/claw_utils"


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
    parser.add_argument("--cjson-dir", type=Path)
    parser.add_argument("--upload-only", action="store_true", help="Run file publication regressions without cJSON")
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    cjson = args.cjson_dir.resolve() if args.cjson_dir else None
    if not args.upload_only and (not cjson or not all((cjson / name).is_file() for name in ("cJSON.c", "cJSON.h"))):
        parser.error("--cjson-dir must contain cJSON.c and cJSON.h (or use --upload-only)")
    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall",
             "-Wextra", "-Werror", "-fno-omit-frame-pointer"]
    if args.sanitize:
        flags.extend(["-fsanitize=address,undefined", "-no-pie"])
    with tempfile.TemporaryDirectory(prefix="claw-automation-drafts-") as directory:
        temp = Path(directory)
        fragments = {"upload.inc": (FILES, ["files_upload_handler"])}
        if not args.upload_only:
            fragments.update({
                "cap.inc": (SCHED / "claw_automation_cap.c",
                            ["copy_json", "execute_list", "execute_draft"]),
                "runtime.inc": (SCHED / "claw_automation.c",
                                ["claw_automation_discard_draft", "claw_automation_create_draft"]),
                "store.inc": (SCHED / "claw_automation_store.c",
                              ["draft_id_valid", "draft_filename_id", "draft_path", "draft_path_available"]),
            })
        for file, (source, names) in fragments.items():
            (temp / file).write_text(definitions(source, names))
        # Host-only SDK seams; compile the real file helper, not a mock replacement.
        (temp / "esp_err.h").write_text("#pragma once\ntypedef int esp_err_t;\n"
            "enum { ESP_OK=0, ESP_FAIL=-1, ESP_ERR_NO_MEM=0x101, ESP_ERR_INVALID_ARG=0x102, "
            "ESP_ERR_INVALID_STATE=0x103, ESP_ERR_INVALID_SIZE=0x104 };\n")
        (temp / "esp_log.h").write_text("#pragma once\n#include <stdio.h>\n"
            "#define ESP_LOGW(tag, ...) do { (void)(tag); if (0) fprintf(stderr, __VA_ARGS__); } while (0)\n"
            "#define ESP_LOGE ESP_LOGW\n")
        tests = [("test_upload", [str(UTILS / "src/claw_utils_file.c")],
                  ["-I" + str(UTILS / "include")],
                  ["-Wl,--wrap=" + name for name in ("calloc", "fwrite", "fflush", "fsync", "fclose", "rename", "unlink", "stat", "open", "fdopen")])]
        if not args.upload_only:
            tests.insert(0, ("test_drafts", [str(cjson / "cJSON.c")], ["-I" + str(cjson)], []))
        for test, sources, includes, linker in tests:
            executable = temp / test
            subprocess.run(flags + ["-I" + str(temp)] + includes +
                           [str(HERE / (test + ".c"))] + sources + linker +
                           ["-lm", "-o", str(executable)], check=True)
            subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
