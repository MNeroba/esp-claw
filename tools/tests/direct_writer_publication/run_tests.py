#!/usr/bin/env python3
"""Host regression for direct user-data writers converted to the shared helper.

Compiles the exact production `write_atomic` body from the automation store and
the scheduler definition writer together with the complete production staged
file helper. Only libc `fwrite`, `rename` and `unlink` entry points are
redirected, so write and publication failures are injected without replacing
helper logic.

Run from the repository root:
    python3 tools/tests/direct_writer_publication/run_tests.py --sanitize
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
AUTOMATION = ROOT / "components/claw_capabilities/cap_scheduler/src/claw_automation_store.c"
SCHEDULER = ROOT / "components/claw_capabilities/cap_scheduler/src/cap_scheduler_store.c"
UTILS = ROOT / "components/claw_modules/claw_utils"


def extract(source, name):
    pattern = (r"^static [\w *]+\b" + re.escape(name)
               + r"\([^;]*?\)\s*\n\{.*?^\}")
    matches = re.findall(pattern, source, re.M | re.S)
    if len(matches) != 1:
        raise RuntimeError(f"Expected exactly one definition of {name}")
    return matches[0] + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()

    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall",
             "-Wextra", "-Werror", "-fno-omit-frame-pointer"]
    if args.sanitize:
        flags += ["-fsanitize=address,undefined"]
        if os.uname().sysname != "Darwin":
            flags += ["-no-pie"]

    automation_source = AUTOMATION.read_text()
    scheduler_source = SCHEDULER.read_text()
    with tempfile.TemporaryDirectory(prefix="claw-direct-writers-") as directory:
        work = Path(directory)
        (work / "automation.inc").write_text(
            extract(automation_source, "write_atomic"))
        (work / "scheduler.inc").write_text(
            extract(scheduler_source, "cap_scheduler_ensure_parent_dir")
            + "\n"
            + extract(scheduler_source, "cap_scheduler_write_file"))

        (work / "esp_err.h").write_text(
            "#pragma once\n"
            "typedef int esp_err_t;\n"
            "enum { ESP_OK=0, ESP_FAIL=-1, ESP_ERR_NO_MEM=0x101, "
            "ESP_ERR_INVALID_ARG=0x102, ESP_ERR_INVALID_STATE=0x103, "
            "ESP_ERR_INVALID_SIZE=0x104, ESP_ERR_NOT_FOUND=0x105 };\n"
            "static inline const char *esp_err_to_name(esp_err_t err) "
            "{ return err == ESP_OK ? \"ESP_OK\" : \"ESP_ERROR\"; }\n")
        (work / "esp_log.h").write_text(
            "#pragma once\n"
            "#include <stdio.h>\n"
            "#define ESP_LOGW(tag, ...) do { (void)(tag); if (0) fprintf(stderr, __VA_ARGS__); } while (0)\n"
            "#define ESP_LOGE ESP_LOGW\n")

        # The helper source is included after the system headers so the macro
        # seams cannot rewrite libc declarations.
        (work / "helper_wrapper.c").write_text(
            "#include <errno.h>\n"
            "#include <fcntl.h>\n"
            "#include <stdbool.h>\n"
            "#include <stdint.h>\n"
            "#include <stdio.h>\n"
            "#include <stdlib.h>\n"
            "#include <string.h>\n"
            "#include <sys/stat.h>\n"
            "#include <unistd.h>\n"
            "#include \"esp_log.h\"\n"
            "#include \"claw_utils_file.h\"\n"
            "#include \"claw_utils_file_txn_journal.h\"\n"
            "size_t claw_test_fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream);\n"
            "int claw_test_rename(const char *oldpath, const char *newpath);\n"
            "int claw_test_unlink(const char *path);\n"
            "#define fwrite claw_test_fwrite\n"
            "#define rename claw_test_rename\n"
            "#define unlink claw_test_unlink\n"
            "#include \"" + str(UTILS / "src/claw_utils_file.c") + "\"\n")

        includes = ["-I", str(work), "-I", str(UTILS / "include"), "-I", str(UTILS / "src")]
        helper_object = work / "helper.o"
        subprocess.run(flags + includes + ["-c", str(work / "helper_wrapper.c"),
                                           "-o", str(helper_object)], check=True)
        binary = work / "test_direct_writers"
        subprocess.run(flags + includes + [str(HERE / "test_direct_writers.c"),
                                           str(helper_object), "-o", str(binary)],
                       check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
