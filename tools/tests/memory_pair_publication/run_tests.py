#!/usr/bin/env python3
"""Fault-injection regression for paired staged publication and recovery.

Compiles the complete production pair helper and recovery code. Only libc
rename/unlink/open/fsync/fwrite entry points are redirected, so stage, rename,
journal and cleanup failures are injected without replacing publication logic.
Restart boundaries are exercised with a forked child that _exit()s immediately
before/after a rename; the parent then runs the production recovery.

A second executable compiles the production memory publication seam unmodified
and verifies both live files advance together or both keep the prior bytes.

Run from the repository root:
    python3 tools/tests/memory_pair_publication/run_tests.py --sanitize
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
UTILS = ROOT / "components/claw_modules/claw_utils"
MEMORY = ROOT / "components/claw_modules/claw_memory"

PAIR = UTILS / "src/claw_utils_file_pair.c"
RECOVERY = UTILS / "src/claw_utils_file_pair_recovery.c"


def function(source: str, name: str) -> str:
    match = re.search(r"(?m)^[A-Za-z_][A-Za-z_0-9 *]*\b" + re.escape(name)
                      + r"\s*\([^;]*?\)\s*\n\{", source)
    if not match:
        raise ValueError(f"Production function not found: {name}")
    end = source.index("\n}", match.end()) + 2
    return source[match.start():end] + "\n"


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

    with tempfile.TemporaryDirectory(prefix="claw-memory-pair-") as directory:
        work = Path(directory)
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
        includes = ["-I", str(work), "-I", str(UTILS / "include"), "-I", str(UTILS / "src")]

        shared = (
            "#include <errno.h>\n"
            "#include <fcntl.h>\n"
            "#include <stdarg.h>\n"
            "#include <stdbool.h>\n"
            "#include <stddef.h>\n"
            "#include <stdint.h>\n"
            "#include <stdio.h>\n"
            "#include <stdlib.h>\n"
            "#include <string.h>\n"
            "#include <sys/stat.h>\n"
            "#include <unistd.h>\n"
            "#include \"esp_log.h\"\n"
            "#include \"claw_utils_file.h\"\n"
            "#include \"claw_utils_file_pair_journal.h\"\n")
        (work / "pair_wrapper.c").write_text(
            shared +
            "int claw_test_open(const char *path, int flags, ...);\n"
            "int claw_test_rename(const char *oldpath, const char *newpath);\n"
            "int claw_test_unlink(const char *path);\n"
            "int claw_test_fsync(int fd);\n"
            "size_t claw_test_fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream);\n"
            "#define open claw_test_open\n"
            "#define rename claw_test_rename\n"
            "#define unlink claw_test_unlink\n"
            "#define fsync claw_test_fsync\n"
            "#define fwrite claw_test_fwrite\n"
            "#include \"" + str(PAIR) + "\"\n")
        (work / "recovery_wrapper.c").write_text(
            shared +
            "int claw_test_rename(const char *oldpath, const char *newpath);\n"
            "int claw_test_unlink(const char *path);\n"
            "#define rename claw_test_rename\n"
            "#define unlink claw_test_unlink\n"
            "#include \"" + str(RECOVERY) + "\"\n")

        fault_objects = []
        for name in ("pair_wrapper", "recovery_wrapper"):
            obj = work / (name + ".o")
            subprocess.run(flags + includes + ["-c", str(work / (name + ".c")),
                                               "-o", str(obj)], check=True)
            fault_objects.append(obj)
        binary = work / "test_pair_publication"
        subprocess.run(flags + includes + [str(HERE / "test_pair_publication.c"),
                                           *map(str, fault_objects), "-o", str(binary)],
                       check=True)
        subprocess.run([str(binary)], check=True)

        plain_objects = []
        for source in (PAIR, RECOVERY):
            obj = work / (source.stem + ".plain.o")
            subprocess.run(flags + includes + ["-c", str(source), "-o", str(obj)], check=True)
            plain_objects.append(obj)

        storage = (MEMORY / "src/claw_memory_storage.c").read_text()
        (work / "memory_publish.inc").write_text(
            function(storage, "claw_memory_publish_index_markdown")
            + "\n"
            + function(storage, "claw_memory_recover_pair_publication"))

        # Source-order regression: every long-term writer goes through the
        # paired helper, and compaction rewrites the raw append log only after
        # the derived pair is durable.
        memory_source = (MEMORY / "src/claw_memory.c").read_text()
        assert memory_source.count("claw_memory_publish_index_markdown") == 2
        assert "claw_memory_save_index" not in memory_source
        assert "claw_memory_sync_markdown" not in memory_source
        compact = function(storage, "claw_memory_compact_internal")
        assert compact.count("claw_memory_publish_index_markdown") == 1
        assert compact.index("claw_memory_publish_index_markdown") < \
               compact.index("write_file_text(s_memory.records_path")
        assert "claw_memory_save_index" not in storage
        assert "claw_memory_sync_markdown" not in storage
        memory_binary = work / "test_memory_publish"
        subprocess.run(flags + includes + [str(HERE / "test_memory_publish.c"),
                                           *map(str, plain_objects), "-o", str(memory_binary)],
                       check=True)
        subprocess.run([str(memory_binary)], check=True)


if __name__ == "__main__":
    main()
