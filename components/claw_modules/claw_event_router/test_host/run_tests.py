#!/usr/bin/env python3
"""Host regression for Event Router rule publication (STO-04).

Compiles the exact production rule-writer functions from
claw_event_router.c together with the complete shared file-publication helper
(claw_utils_file.c and claw_utils_file_recovery.c). The helper is included as
its real source file; only libc rename/unlink seams are redirected so that
FAT-style non-replacing rename failures and process interruption can be
injected without rebuilding the helper logic.

Runs on macOS and Linux.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
ROUTER = ROOT / "components/claw_modules/claw_event_router/src/claw_event_router.c"
UTILS = ROOT / "components/claw_modules/claw_utils"


def extract(source, name):
    matches = re.findall(
        r"^static [\w *]+\b" + re.escape(name) + r"\([^;]*?\)\s*\n\{.*?^\}",
        source, re.M | re.S)
    if len(matches) != 1:
        raise RuntimeError(f"Expected exactly one definition of {name}")
    return matches[0] + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()

    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall", "-Wextra",
             "-Werror", "-fno-omit-frame-pointer"]
    if args.sanitize:
        flags += ["-fsanitize=address,undefined"]
        if os.uname().sysname != "Darwin":
            flags += ["-no-pie"]

    source = ROUTER.read_text()
    with tempfile.TemporaryDirectory(prefix="claw-router-publication-") as directory:
        work = Path(directory)
        (work / "router.inc").write_text(
            "/* Extracted verbatim from the production Event Router source. */\n"
            "#if defined(__linux__)\n"
            "static size_t router_host_strlcpy(char *dst, const char *src, size_t size)\n"
            "{\n"
            "    size_t len = strlen(src);\n"
            "    if (size != 0) {\n"
            "        const size_t copy = len < size - 1 ? len : size - 1;\n"
            "        memcpy(dst, src, copy);\n"
            "        dst[copy] = '\\0';\n"
            "    }\n"
            "    return len;\n"
            "}\n"
            "#define strlcpy router_host_strlcpy\n"
            "#endif\n"
            + extract(source, "claw_event_router_ensure_parent_dir")
            + "\n"
            + extract(source, "claw_event_router_write_rules_json_file"))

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
            "#define ESP_LOGE ESP_LOGW\n"
            "#define ESP_LOGI ESP_LOGW\n")

        # The helper source is included after the system headers so the rename
        # and unlink macros cannot rewrite libc declarations.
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
            "int claw_test_rename(const char *oldpath, const char *newpath);\n"
            "int claw_test_unlink(const char *path);\n"
            "#define rename claw_test_rename\n"
            "#define unlink claw_test_unlink\n"
            "#include \"" + str(UTILS / "src/claw_utils_file.c") + "\"\n")
        (work / "recovery_wrapper.c").write_text(
            "#include <dirent.h>\n"
            "#include <errno.h>\n"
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
            "int claw_test_rename(const char *oldpath, const char *newpath);\n"
            "int claw_test_unlink(const char *path);\n"
            "#define rename claw_test_rename\n"
            "#define unlink claw_test_unlink\n"
            "#include \"" + str(UTILS / "src/claw_utils_file_recovery.c") + "\"\n")

        includes = ["-I", str(work), "-I", str(UTILS / "include"), "-I", str(UTILS / "src")]
        objects = []
        for name, wrapper in (("helper.o", "helper_wrapper.c"),
                              ("recovery.o", "recovery_wrapper.c")):
            obj = work / name
            subprocess.run(flags + includes + ["-c", str(work / wrapper), "-o", str(obj)],
                           check=True)
            objects.append(str(obj))

        binary = work / "test_rule_publication"
        subprocess.run(flags + includes + [str(HERE / "test_rule_publication.c")]
                       + objects + ["-o", str(binary)], check=True)
        subprocess.run([str(binary), str(work)], check=True)


if __name__ == "__main__":
    main()
