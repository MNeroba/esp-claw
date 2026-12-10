#!/usr/bin/env python3
"""Compile the real boot seed-recovery block and shared file helper on Linux."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
APP = ROOT / "application/edge_agent/main/app_fs.c"
UTILS = ROOT / "components/claw_modules/claw_utils"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    source = APP.read_text()
    start = source.index("#define APP_FS_RECOVERY_PATH_MAX")
    end = source.index("#if defined(CONFIG_ESP_BOARD_DEV_FS_FAT_SUPPORT)", start)
    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror", "-fno-omit-frame-pointer"]
    if args.sanitize:
        flags += ["-fsanitize=address,undefined", "-no-pie"]
    with tempfile.TemporaryDirectory(prefix="claw-seed-recovery-") as directory:
        work = Path(directory)
        (work / "recovery.inc").write_text(source[start:end].rstrip() + "\n")
        (work / "esp_err.h").write_text("#pragma once\ntypedef int esp_err_t;\n"
            "enum { ESP_OK=0, ESP_FAIL=-1, ESP_ERR_NO_MEM=0x101, ESP_ERR_INVALID_ARG=0x102, "
            "ESP_ERR_INVALID_STATE=0x103, ESP_ERR_INVALID_SIZE=0x104 };\n"
            "static inline const char *esp_err_to_name(esp_err_t err) { return err == ESP_OK ? \"ESP_OK\" : \"ESP_ERROR\"; }\n")
        (work / "esp_log.h").write_text("#pragma once\n#include <stdio.h>\n"
            "#define ESP_LOGW(tag, ...) do { (void)(tag); if (0) fprintf(stderr, __VA_ARGS__); } while (0)\n"
            "#define ESP_LOGE ESP_LOGW\n")
        hooks = ("malloc", "calloc", "open", "fdopen", "fopen", "fread", "ferror", "fstat", "fclose",
                 "fwrite", "fflush", "fsync", "stat", "mkdir", "opendir", "readdir", "closedir", "rename", "unlink")
        binary = work / "test"
        subprocess.run(flags + ["-I", str(work), "-I", str(UTILS / "include"),
            str(HERE / "test_boot_seed_recovery.c"), str(UTILS / "src/claw_utils_file.c")] +
            ["-Wl,--wrap=" + n for n in hooks] + ["-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
