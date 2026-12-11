#!/usr/bin/env python3
"""Host regression for long-term memory records/derived consistency (P0).

Compiles the complete production `claw_memory.c`, `claw_memory_storage.c`,
`claw_memory_text_buffer.c`, `claw_memory_utils.c`,
`claw_memory_lightweight.c`, the real cJSON sources and the real staged
pair/single-file helper and recovery sources. Allocation entry points and the
libc I/O entry points used by the publication helpers are redirected only as
seams so OOM, short-write, close, fsync, open, mkdir, read and rename failures
can be injected without replacing production logic. The FreeRTOS recursive
mutex is backed by a real pthread recursive mutex pool so boot/write
serialization and the concurrency case run against the production lock usage.

Run from the repository root:
    python3 tools/tests/memory_compaction/run_tests.py --sanitize
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
MEMORY = ROOT / "components/claw_modules/claw_memory"
UTILS = ROOT / "components/claw_modules/claw_utils"
DEFAULT_CJSON = ROOT / "application/edge_agent/managed_components/espressif__cjson/cJSON"

STORAGE = MEMORY / "src/claw_memory_storage.c"
TEXT_BUFFER = MEMORY / "src/claw_memory_text_buffer.c"
MEMORY_UTILS = MEMORY / "src/claw_memory_utils.c"
MEMORY_CORE = MEMORY / "src/claw_memory.c"
EXTRACT = MEMORY / "src/claw_memory_extract.c"

EXTRACT_FUNCTIONS = [
    "text_contains_token",
    "claw_memory_csv_contains_term",
    "claw_memory_term_is_grounded",
    "claw_memory_append_csv_terms",
    "claw_memory_normalize_item_metadata",
    "claw_memory_build_semantic_key",
    "claw_memory_items_semantically_match",
    "claw_memory_items_equivalent_for_update",
    "claw_memory_label_exists",
    "claw_memory_make_id",
    "claw_memory_build_item_key",
    "claw_memory_collect_summary_labels",
]

ALLOC_MACROS = (
    "#define malloc host_malloc\n"
    "#define calloc host_calloc\n"
    "#define realloc host_realloc\n"
    "#define free host_free\n")

IO_MACROS = (
    "#define fopen host_fopen\n"
    "#define fdopen host_fdopen\n"
    "#define fclose host_fclose\n"
    "#define fread host_fread\n"
    "#define fwrite host_fwrite\n"
    "#define fflush host_fflush\n"
    "#define fsync host_fsync\n"
    "#define open host_open\n"
    "#define close host_close\n"
    "#define write host_write\n"
    "#define unlink host_unlink\n"
    "#define rename host_rename\n"
    "#define mkdir host_mkdir\n")

# Every system header and project header touched by a redirected source is
# included before the macros so no declaration or inline helper is rewritten.
PRELUDE = (
    "#include <ctype.h>\n"
    "#include <errno.h>\n"
    "#include <fcntl.h>\n"
    "#include <float.h>\n"
    "#include <inttypes.h>\n"
    "#include <limits.h>\n"
    "#include <math.h>\n"
    "#include <stdarg.h>\n"
    "#include <stdbool.h>\n"
    "#include <stddef.h>\n"
    "#include <stdint.h>\n"
    "#include <stdio.h>\n"
    "#include <stdlib.h>\n"
    "#include <string.h>\n"
    "#include <sys/stat.h>\n"
    "#include <sys/time.h>\n"
    "#include <sys/types.h>\n"
    "#include <time.h>\n"
    "#include <unistd.h>\n"
    "#include \"esp_err.h\"\n"
    "#include \"esp_log.h\"\n"
    "#include \"host_faults.h\"\n")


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
    parser.add_argument("--cjson-dir", type=Path, default=DEFAULT_CJSON)
    parser.add_argument("--keep", action="store_true",
                        help="keep the temporary build directory")
    args = parser.parse_args()

    cjson = args.cjson_dir.resolve()
    if not (cjson / "cJSON.c").is_file():
        parser.error("--cjson-dir must contain cJSON.c and cJSON.h")

    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall",
             "-Wextra", "-Werror", "-fno-omit-frame-pointer", "-pthread"]
    if args.sanitize:
        flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        if sys.platform != "darwin":
            flags.append("-no-pie")

    with tempfile.TemporaryDirectory(prefix="claw-memory-compaction-",
                                     delete=not args.keep) as directory:
        work = Path(directory)
        (work / "freertos").mkdir()
        (work / "llm").mkdir()
        (work / "freertos/FreeRTOS.h").write_text(
            "#pragma once\n"
            "typedef int BaseType_t;\n"
            "typedef unsigned int UBaseType_t;\n"
            "typedef unsigned int TickType_t;\n"
            "#define portMAX_DELAY 0xffffffffu\n")
        (work / "freertos/semphr.h").write_text(
            "#pragma once\n"
            "typedef void *SemaphoreHandle_t;\n"
            "void *host_recursive_mutex_create(void);\n"
            "int host_recursive_mutex_take(void *sem);\n"
            "int host_recursive_mutex_give(void *sem);\n"
            "static inline SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void) "
            "{ return host_recursive_mutex_create(); }\n"
            "static inline int xSemaphoreTakeRecursive(SemaphoreHandle_t sem, TickType_t ticks) "
            "{ (void)ticks; return host_recursive_mutex_take(sem); }\n"
            "static inline int xSemaphoreGiveRecursive(SemaphoreHandle_t sem) "
            "{ return host_recursive_mutex_give(sem); }\n")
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
        (work / "claw_core.h").write_text(
            "#pragma once\n"
            "#include \"esp_err.h\"\n"
            "typedef enum { CLAW_CORE_CONTEXT_KIND_SYSTEM_PROMPT = 0 } "
            "claw_core_context_kind_t;\n"
            "typedef struct { claw_core_context_kind_t kind; char *content; } "
            "claw_core_context_t;\n"
            "typedef struct { const char *user_text; } claw_core_request_t;\n"
            "typedef struct { int unused; } claw_core_context_persist_batch_t;\n"
            "typedef struct { const char *name; esp_err_t (*collect)("
            "const claw_core_request_t *, claw_core_context_t *, void *); "
            "void *user_ctx; } claw_core_context_provider_t;\n")
        (work / "llm/claw_llm_runtime.h").write_text(
            "#pragma once\ntypedef struct claw_llm_runtime claw_llm_runtime_t;\n")

        includes = ["-I", str(work), "-I", str(HERE),
                    "-I", str(MEMORY / "include"),
                    "-I", str(MEMORY / "src"), "-I", str(UTILS / "include"),
                    "-I", str(UTILS / "src"), "-I", str(cjson)]

        wrappers = {}
        wrappers["cjson_wrap.c"] = (
            PRELUDE + ALLOC_MACROS + "#include \"" + str(cjson / "cJSON.c") + "\"\n")
        wrappers["storage_wrap.c"] = (
            PRELUDE + "#include \"claw_memory_internal.h\"\n" + ALLOC_MACROS
            + IO_MACROS + "#include \"" + str(STORAGE) + "\"\n")
        wrappers["text_buffer_wrap.c"] = (
            PRELUDE + "#include \"claw_memory_internal.h\"\n" + ALLOC_MACROS
            + "#include \"" + str(TEXT_BUFFER) + "\"\n")
        wrappers["utils_wrap.c"] = (
            PRELUDE + "#include \"claw_memory_internal.h\"\n" + ALLOC_MACROS
            + IO_MACROS + "#include \"" + str(MEMORY_UTILS) + "\"\n")
        wrappers["memory_core_wrap.c"] = (
            PRELUDE + "#include \"claw_memory_internal.h\"\n" + ALLOC_MACROS
            + IO_MACROS + "#include \"" + str(MEMORY_CORE) + "\"\n")
        wrappers["lightweight_wrap.c"] = (
            PRELUDE + "#include \"claw_memory_internal.h\"\n" + ALLOC_MACROS
            + IO_MACROS + "#include \"" + str(MEMORY / "src/claw_memory_lightweight.c")
            + "\"\n")
        utils_prelude = (
            PRELUDE + "#include \"claw_utils_file.h\"\n"
            + "#include \"claw_utils_file_txn_journal.h\"\n"
            + "#include \"claw_utils_file_pair_journal.h\"\n")
        wrappers["file_wrap.c"] = (
            utils_prelude + ALLOC_MACROS + IO_MACROS
            + "#include \"" + str(UTILS / "src/claw_utils_file.c") + "\"\n")
        wrappers["pair_wrap.c"] = (
            utils_prelude + ALLOC_MACROS + IO_MACROS
            + "#include \"" + str(UTILS / "src/claw_utils_file_pair.c") + "\"\n")
        wrappers["pair_recovery_wrap.c"] = (
            utils_prelude + ALLOC_MACROS + IO_MACROS
            + "#include \"" + str(UTILS / "src/claw_utils_file_pair_recovery.c") + "\"\n")

        extract_source = EXTRACT.read_text()
        (work / "extract.inc").write_text(
            "/* Extracted verbatim from the production memory module. */\n"
            + "\n".join(function(extract_source, name) for name in EXTRACT_FUNCTIONS))
        wrappers["deps_wrap.c"] = (
            PRELUDE + "#include \"claw_memory_internal.h\"\n"
            "#include \"extract.inc\"\n")
        wrappers["stubs_wrap.c"] = (
            PRELUDE + "#include \"claw_memory_internal.h\"\n"
            "esp_err_t claw_memory_profile_init_defaults(void) { return ESP_OK; }\n"
            "esp_err_t claw_memory_async_extract_init(const claw_memory_config_t *config)\n"
            "{ (void)config; return ESP_OK; }\n")

        objects = []
        for name, text in wrappers.items():
            wrapper = work / name
            wrapper.write_text(text)
            obj = work / (Path(name).stem + ".o")
            obj_flags = flags
            if sys.platform == "darwin" and name == "cjson_wrap.c":
                obj_flags = flags + ["-Wno-deprecated-declarations"]
            subprocess.run(obj_flags + includes + ["-c", str(wrapper), "-o", str(obj)],
                           check=True)
            objects.append(obj)

        binary = work / "test_memory_compaction"
        subprocess.run(flags + includes + [str(HERE / "host_faults.c"),
                                           str(HERE / "test_compaction.c"),
                                           *map(str, objects), "-o", str(binary)],
                       check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
