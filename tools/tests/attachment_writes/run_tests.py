#!/usr/bin/env python3
"""Exercise production attachment writers and the shared staged-file helper."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
ATTACH = ROOT / "components/claw_capabilities/cap_im_platform/src/cap_im_attachment.c"
UTILS = ROOT / "components/claw_modules/claw_utils"


def extract(source, pattern):
    matches = re.findall(pattern, source, re.M | re.S)
    if len(matches) != 1:
        raise RuntimeError(f"Expected exactly one definition: {pattern}")
    return matches[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    source = ATTACH.read_text()
    declarations = extract(source, r"^#define CAP_IM_ATTACHMENT_PATH_BUF_SIZE [^\n]+\n\ntypedef struct \{.*?^\} cap_im_attachment_download_t;")
    names = ("cap_im_attachment_ensure_dir", "cap_im_attachment_ensure_parent_dirs",
             "cap_im_attachment_download_event_handler", "cap_im_attachment_download_url_to_file",
             "cap_im_attachment_save_buffer_to_file")
    functions = [extract(source, r"^(?:static )?[\w *]+\b" + name + r"\([^;]*?\)\s*\n\{.*?^\}") for name in names]
    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror", "-fno-omit-frame-pointer"]
    if args.sanitize:
        flags += ["-fsanitize=address,undefined", "-no-pie"]
    with tempfile.TemporaryDirectory(prefix="claw-attachment-writes-") as directory:
        work = Path(directory)
        (work / "attachment.inc").write_text("\n\n".join([declarations] + functions) + "\n")
        (work / "esp_err.h").write_text("#pragma once\ntypedef int esp_err_t;\n"
            "enum { ESP_OK=0, ESP_FAIL=-1, ESP_ERR_NO_MEM=0x101, ESP_ERR_INVALID_ARG=0x102, "
            "ESP_ERR_INVALID_STATE=0x103, ESP_ERR_INVALID_SIZE=0x104 };\n"
            "static inline const char *esp_err_to_name(esp_err_t err) { return err == ESP_OK ? \"ESP_OK\" : \"ESP_ERROR\"; }\n")
        (work / "esp_log.h").write_text("#pragma once\n#include <stdio.h>\n"
            "#define ESP_LOGW(tag, ...) do { (void)(tag); if (0) fprintf(stderr, __VA_ARGS__); } while (0)\n"
            "#define ESP_LOGE ESP_LOGW\n")
        hooks = ("calloc", "open", "fdopen", "fwrite", "fflush", "fsync", "fclose", "rename", "unlink")
        binary = work / "test"
        subprocess.run(flags + ["-I", str(work), "-I", str(UTILS / "include"),
            str(HERE / "test_attachment_writes.c"), str(UTILS / "src/claw_utils_file.c")] +
            ["-Wl,--wrap=" + n for n in hooks] + ["-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
