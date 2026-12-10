#!/usr/bin/env python3
"""Compile actual cap_files functions and the entire shared publication helper."""
import argparse
import ctypes.util
import os
from pathlib import Path
import re
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
CAP = ROOT / "components/claw_capabilities/cap_files/src/cap_files.c"
UTILS = ROOT / "components/claw_modules/claw_utils"


def extract(source, name):
    matches = re.findall(r"^static [\w *]+\b" + re.escape(name)
                         + r"\([^;]*?\)\s*\n\{.*?^\}", source, re.M | re.S)
    if len(matches) != 1:
        raise RuntimeError(f"Expected exactly one definition: {name}")
    return matches[0] + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cjson-dir", type=Path, help="Directory containing SDK cJSON.c and cJSON.h")
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    source = CAP.read_text()
    roots = source[source.index("/* Sandbox roots"):source.index("static bool cap_files_text_contains_ci")]
    names = ("cap_files_utf8_is_valid", "cap_files_path_is_valid", "cap_files_path_is_writable",
             "cap_files_path_is_pinned",
             "cap_files_path_is_manifest_protected",
             "cap_files_resolve_path", "cap_files_ensure_dir", "cap_files_ensure_parent_dirs",
             "cap_files_copy_file_internal", "cap_files_write_file_execute",
             "cap_files_copy_file_execute", "cap_files_move_file_execute")
    define = re.search(r"^#define CAP_FILES_COPY_BUFFER_SIZE [^\n]+$", source, re.M)
    if not define:
        raise RuntimeError("Copy buffer definition missing")
    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror",
             "-fno-omit-frame-pointer"]
    if args.sanitize:
        flags += ["-fsanitize=address,undefined", "-no-pie"]
    with tempfile.TemporaryDirectory(prefix="claw-file-capability-") as directory:
        work = Path(directory)
        (work / "cap.inc").write_text(roots + define[0] + "\n\n" + "\n".join(extract(source, n) for n in names))
        (work / "esp_err.h").write_text("#pragma once\ntypedef int esp_err_t;\n"
            "enum { ESP_OK=0, ESP_FAIL=-1, ESP_ERR_NO_MEM=0x101, ESP_ERR_INVALID_ARG=0x102, "
            "ESP_ERR_INVALID_STATE=0x103, ESP_ERR_INVALID_SIZE=0x104, ESP_ERR_NOT_FOUND=0x105 };\n")
        (work / "esp_log.h").write_text("#pragma once\n#include <stdio.h>\n"
            "#define ESP_LOGW(tag, ...) do { (void)(tag); if (0) fprintf(stderr, __VA_ARGS__); } while (0)\n"
            "#define ESP_LOGE ESP_LOGW\n")
        extra = []
        libs = []
        if args.cjson_dir:
            cjson = args.cjson_dir.resolve()
            if not all((cjson / n).is_file() for n in ("cJSON.c", "cJSON.h")):
                parser.error("--cjson-dir must contain cJSON.c and cJSON.h")
            extra = ["-I", str(cjson), str(cjson / "cJSON.c")]
        else:
            library = ctypes.util.find_library("cjson")
            if not library or not re.fullmatch(r"libcjson\.so(?:\.\d+)*", library):
                parser.error("Provide --cjson-dir or an installed Linux libcjson shared library")
            # Public cJSON functions only: no private struct layout or parser stub.
            (work / "cJSON.h").write_text("#pragma once\ntypedef struct cJSON cJSON;\n"
                "cJSON *cJSON_Parse(const char *value);\nvoid cJSON_Delete(cJSON *item);\n"
                "cJSON *cJSON_GetObjectItem(const cJSON *object, const char *name);\n"
                "char *cJSON_GetStringValue(const cJSON *item);\n")
            libs = ["-l:" + library]
            print("Using host cJSON:", library, flush=True)
        hooks = ("malloc", "calloc", "fopen", "fread", "ferror", "fwrite", "fflush", "fsync", "fclose",
                 "fstat", "stat", "rename", "unlink", "open")
        binary = work / "test"
        subprocess.run(flags + ["-I", str(work), "-I", str(UTILS / "include"),
            str(HERE / "test_file_capability_writes.c"), str(UTILS / "src/claw_utils_file.c")] + extra +
            ["-Wl,--wrap=" + n for n in hooks] + libs + ["-lm", "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
