#!/usr/bin/env python3
"""Build focused host regressions from the actual production function bodies."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
SCHED = ROOT / "components/claw_capabilities/cap_scheduler/src"
SCHED_INCLUDE = ROOT / "components/claw_capabilities/cap_scheduler/include"
FILES = ROOT / "application/edge_agent/components/http_server/http_server_files_api.c"
UTILS = ROOT / "components/claw_modules/claw_utils"

DRAFT_FUNCTIONS = [
    "draft_hash_update",
    "claw_automation_draft_approval",
    "claw_automation_text_prefix",
    "draft_write",
    "draft_type_string",
    "draft_channel_string",
    "draft_policy_string",
    "draft_day_name",
    "draft_format_time",
    "draft_format_cap",
    "draft_write_schedule",
    "draft_write_limits",
    "draft_write_tools",
    "draft_write_instruction",
    "claw_automation_render_draft",
]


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
    parser.add_argument("--skip-upload", action="store_true", help="Skip the GNU --wrap publication test")
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    cjson = args.cjson_dir.resolve() if args.cjson_dir else None
    if not args.upload_only and (not cjson or not all((cjson / name).is_file() for name in ("cJSON.c", "cJSON.h"))):
        parser.error("--cjson-dir must contain cJSON.c and cJSON.h (or use --upload-only)")
    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall",
             "-Wextra", "-Werror", "-fno-omit-frame-pointer"]
    if args.sanitize:
        flags.append("-fsanitize=address,undefined")
        if sys.platform != "darwin":
            flags.append("-no-pie")
    with tempfile.TemporaryDirectory(prefix="claw-automation-drafts-") as directory:
        temp = Path(directory)
        cjson_object = None
        if not args.upload_only:
            # Apple SDK headers deprecate sprintf(3). Suppress that third-party
            # notice only while compiling the vendored cJSON translation unit
            # so project and test sources remain warnings-as-errors.
            cjson_object = temp / "cJSON.o"
            cjson_flags = flags + (["-Wno-deprecated-declarations"] if sys.platform == "darwin" else [])
            subprocess.run(cjson_flags + ["-I" + str(cjson), "-c", str(cjson / "cJSON.c"),
                                          "-o", str(cjson_object)], check=True)
        (temp / "freertos").mkdir()
        (temp / "freertos/FreeRTOS.h").write_text(
            "#pragma once\ntypedef unsigned int UBaseType_t;\ntypedef int BaseType_t;\n")
        (temp / "esp_err.h").write_text(
            "#pragma once\ntypedef int esp_err_t;\n"
            "enum { ESP_OK=0, ESP_FAIL=-1, ESP_ERR_NO_MEM=0x101, ESP_ERR_INVALID_ARG=0x102, "
            "ESP_ERR_INVALID_STATE=0x103, ESP_ERR_INVALID_SIZE=0x104, "
            "ESP_ERR_INVALID_RESPONSE=0x105, ESP_ERR_NOT_FOUND=0x106, "
            "ESP_ERR_TIMEOUT=0x107 };\n")
        (temp / "esp_log.h").write_text("#pragma once\n#include <stdio.h>\n"
            "#define ESP_LOGW(tag, ...) do { (void)(tag); if (0) fprintf(stderr, __VA_ARGS__); } while (0)\n"
            "#define ESP_LOGE ESP_LOGW\n")
        fragments = {"upload.inc": (FILES, ["files_mutation_conflicts",
                                            "files_send_pinned_conflict",
                                            "files_manifest_conflicts",
                                            "files_send_manifest_conflict",
                                            "files_upload_handler"])}
        if not args.upload_only:
            fragments.update({
                "cap.inc": (SCHED / "claw_automation_cap.c",
                            ["copy_json", "execute_list", "execute_draft"]),
                "runtime.inc": (SCHED / "claw_automation.c",
                                ["claw_automation_discard_draft",
                                 "claw_automation_create_draft"]),
                "confirm.inc": (SCHED / "claw_automation.c",
                                ["draft_load_verified",
                                 "claw_automation_confirm_draft_bound",
                                 "claw_automation_confirm_draft",
                                 "claw_automation_discard_draft"]),
                "draft.inc": (SCHED / "claw_automation_draft.c", DRAFT_FUNCTIONS),
                "draft_approval.inc": (SCHED / "claw_automation_draft.c",
                                        ["draft_hash_update",
                                         "claw_automation_draft_approval"]),
                "store.inc": (SCHED / "claw_automation_store.c",
                              ["draft_id_valid", "draft_filename_id", "draft_path",
                               "draft_path_available"]),
                "store_delete.inc": (SCHED / "claw_automation_store.c",
                                     ["draft_id_valid", "draft_path",
                                      "claw_automation_store_delete_draft"]),
            })
        for file, (source, names) in fragments.items():
            (temp / file).write_text(definitions(source, names))
        tests = []
        if not args.upload_only:
            tests = [
                ("test_preview", [], ["-I" + str(SCHED_INCLUDE), "-I" + str(cjson)], []),
                ("test_drafts", [str(cjson_object)], ["-I" + str(cjson)], []),
                ("test_confirm", [str(cjson_object)], ["-I" + str(cjson)], []),
                ("test_store_delete", [], [], []),
            ]
        for test, sources, includes, linker in tests:
            executable = temp / test
            subprocess.run(flags + ["-I" + str(temp)] + includes +
                           [str(HERE / (test + ".c"))] + sources + linker +
                           ["-lm", "-o", str(executable)], check=True)
            subprocess.run([str(executable)], check=True)

        if not args.skip_upload:
            upload_sources = [HERE / "test_upload.c", UTILS / "src/claw_utils_file.c"]
            upload_flags = flags + ["-I" + str(temp), "-I" + str(UTILS / "include")]
            if sys.platform == "darwin":
                # This subtest interposes libc calls with GNU ld --wrap, which
                # Apple ld does not implement. Compile every translation unit
                # instead so extraction drift still fails the harness, then
                # report the runtime skip explicitly.
                for source in upload_sources:
                    subprocess.run(upload_flags + ["-c", str(source),
                                                   "-o", str(temp / (source.stem + ".o"))],
                                   check=True)
                print("SKIP: test_upload requires GNU ld --wrap (Linux-only); "
                      "extracted upload handler compile check PASSED", flush=True)
            else:
                linker = ["-Wl,--wrap=" + name for name in (
                    "calloc", "fwrite", "fflush", "fsync", "fclose", "rename",
                    "unlink", "stat", "open", "fdopen")]
                executable = temp / "test_upload"
                subprocess.run(upload_flags + [str(path) for path in upload_sources] +
                               linker + ["-lm", "-o", str(executable)], check=True)
                subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
