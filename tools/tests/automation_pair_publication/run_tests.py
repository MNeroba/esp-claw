#!/usr/bin/env python3
"""Fault-injection host regression for automation definition/instruction pairs.

The production two-file helper, its recovery code and the production store
publication/recovery seams are compiled from source. Only libc entry points
used by the pair helper (open/rename/unlink/fsync/fwrite) are redirected, so
stage, rename, journal and cleanup failures are injected without replacing
publication logic. Restart boundaries are exercised with a forked child that
_exit()s immediately before/after a rename; the parent then runs the production
automation store recovery.

Run from the repository root:
    python3 tools/tests/automation_pair_publication/run_tests.py --sanitize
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
UTILS = ROOT / "components/claw_modules/claw_utils"
SCHED = ROOT / "components/claw_capabilities/cap_scheduler"
SCHED_SRC = SCHED / "src"
SCHED_INCLUDE = SCHED / "include"
DEFAULT_CJSON = ROOT / "application/edge_agent/managed_components/espressif__cjson/cJSON"

PAIR = UTILS / "src/claw_utils_file_pair.c"
RECOVERY = UTILS / "src/claw_utils_file_pair_recovery.c"
STORE = SCHED_SRC / "claw_automation_store.c"

STORE_FUNCTIONS = [
    "type_to_string",
    "schedule_kind_to_string",
    "policy_to_string",
    "channel_to_string",
    "claw_automation_def_to_json",
    "type_from_string",
    "schedule_kind_from_string",
    "policy_from_string",
    "channel_from_string",
    "copy_string",
    "json_int64",
    "json_u32",
    "claw_automation_def_from_json",
    "validate_tools_json",
    "path_join",
    "path_join3",
    "name_has_suffix",
    "recovery_name_is_safe",
    "ensure_dir",
    "ensure_layout",
    "read_file_alloc",
    "def_path",
    "instruction_path",
    "legacy_instruction_path",
    "recover_pending_pairs",
    "read_instruction_alloc",
    "publish_def_pair",
    "recover_atomic_dir",
    "claw_automation_store_init",
    "load_def_impl_locked",
    "load_def_impl",
    "claw_automation_store_load_def",
    "save_def_locked",
    "claw_automation_store_save_def",
    "remove_optional_file",
    "delete_def_locked",
    "claw_automation_store_delete_def",
]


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
    args = parser.parse_args()

    cjson = args.cjson_dir.resolve()
    if not (cjson / "cJSON.c").is_file() or not (cjson / "cJSON.h").is_file():
        parser.error("--cjson-dir must contain cJSON.c and cJSON.h")

    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall",
             "-Wextra", "-Werror", "-fno-omit-frame-pointer", "-pthread"]
    if args.sanitize:
        flags += ["-fsanitize=address,undefined"]
        if sys.platform != "darwin":
            flags.append("-no-pie")

    with tempfile.TemporaryDirectory(prefix="claw-automation-pair-") as directory:
        work = Path(directory)
        (work / "freertos").mkdir()
        (work / "freertos/FreeRTOS.h").write_text(
            "#pragma once\ntypedef unsigned int UBaseType_t;\ntypedef int BaseType_t;\n")
        (work / "esp_err.h").write_text(
            "#pragma once\n"
            "typedef int esp_err_t;\n"
            "enum { ESP_OK=0, ESP_FAIL=-1, ESP_ERR_NO_MEM=0x101, "
            "ESP_ERR_INVALID_ARG=0x102, ESP_ERR_INVALID_STATE=0x103, "
            "ESP_ERR_INVALID_SIZE=0x104, ESP_ERR_INVALID_RESPONSE=0x105, "
            "ESP_ERR_NOT_FOUND=0x106 };\n"
            "static inline const char *esp_err_to_name(esp_err_t err) "
            "{ return err == ESP_OK ? \"ESP_OK\" : \"ESP_ERROR\"; }\n")
        (work / "esp_log.h").write_text(
            "#pragma once\n"
            "#include <stdio.h>\n"
            "#define ESP_LOGW(tag, ...) do { (void)(tag); if (0) fprintf(stderr, __VA_ARGS__); } while (0)\n"
            "#define ESP_LOGE ESP_LOGW\n"
            "#define ESP_LOGI ESP_LOGW\n")

        includes = ["-I", str(work), "-I", str(UTILS / "include"), "-I", str(UTILS / "src"),
                    "-I", str(SCHED_INCLUDE), "-I", str(cjson)]

        cjson_object = work / "cJSON.o"
        cjson_flags = flags + (["-Wno-deprecated-declarations"] if sys.platform == "darwin" else [])
        subprocess.run(cjson_flags + ["-I" + str(cjson), "-c", str(cjson / "cJSON.c"),
                                      "-o", str(cjson_object)], check=True)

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

        store_source = STORE.read_text()
        (work / "store.inc").write_text(
            "\n".join(function(store_source, name) for name in STORE_FUNCTIONS))
        (work / "store_wrapper.c").write_text(
            "#define _GNU_SOURCE\n"
            "#include <dirent.h>\n"
            "#include <errno.h>\n"
            "#include <stdbool.h>\n"
            "#include <stddef.h>\n"
            "#include <stdint.h>\n"
            "#include <pthread.h>\n"
            "#include <stdio.h>\n"
            "#include <stdlib.h>\n"
            "#include <string.h>\n"
            "#include <sys/stat.h>\n"
            "#include <unistd.h>\n"
            "#include \"cJSON.h\"\n"
            "#include \"claw_automation.h\"\n"
            "#include \"claw_utils_file.h\"\n"
            "#include \"claw_utils_file_pair_journal.h\"\n"
            "#include \"esp_err.h\"\n"
            "#include \"esp_log.h\"\n"
            "#define CLAW_AUTOMATION_PATH_MAX 256\n"
            "#define CLAW_AUTOMATION_ROOT_MAX 160\n"
            "typedef struct { bool initialized; char root_dir[CLAW_AUTOMATION_ROOT_MAX]; } "
            "automation_runtime_stub_t;\n"
            "static automation_runtime_stub_t s_automation;\n"
            "static bool s_recovery_name_warned;\n"
            "static const char *TAG = \"test_automation_store\";\n"
            "struct dirent *test_readdir(DIR *dir);\n"
            "#define readdir test_readdir\n"
            "static pthread_mutex_t s_test_lock = PTHREAD_MUTEX_INITIALIZER;\n"
            "static bool s_test_lock_ready;\n"
            "static esp_err_t store_lock_init(void)\n"
            "{\n"
            "    if (!s_test_lock_ready) {\n"
            "        pthread_mutexattr_t attr;\n"
            "        if (pthread_mutexattr_init(&attr) != 0 ||\n"
            "                pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE) != 0 ||\n"
            "                pthread_mutex_init(&s_test_lock, &attr) != 0) {\n"
            "            return ESP_ERR_NO_MEM;\n"
            "        }\n"
            "        pthread_mutexattr_destroy(&attr);\n"
            "        s_test_lock_ready = true;\n"
            "    }\n"
            "    return ESP_OK;\n"
            "}\n"
            "static void store_lock(void)\n"
            "{\n"
            "    if (s_test_lock_ready) (void)pthread_mutex_lock(&s_test_lock);\n"
            "}\n"
            "static void store_unlock(void)\n"
            "{\n"
            "    if (s_test_lock_ready) (void)pthread_mutex_unlock(&s_test_lock);\n"
            "}\n"
            "static size_t test_strlcpy(char *dst, const char *src, size_t size);\n"
            "static size_t test_strlcat(char *dst, const char *src, size_t size);\n"
            "#ifdef strlcpy\n"
            "#undef strlcpy\n"
            "#endif\n"
            "#ifdef strlcat\n"
            "#undef strlcat\n"
            "#endif\n"
            "#define strlcpy test_strlcpy\n"
            "#define strlcat test_strlcat\n"
            "#include \"store.inc\"\n"
            "static size_t test_strlcpy(char *dst, const char *src, size_t size)\n"
            "{\n"
            "    const size_t len = strlen(src);\n"
            "    if (size) {\n"
            "        const size_t copy = len < size - 1 ? len : size - 1;\n"
            "        memcpy(dst, src, copy);\n"
            "        dst[copy] = '\\0';\n"
            "    }\n"
            "    return len;\n"
            "}\n"
            "static size_t test_strlcat(char *dst, const char *src, size_t size)\n"
            "{\n"
            "    const size_t used = strlen(dst);\n"
            "    const size_t len = strlen(src);\n"
            "    if (used >= size) return used + len;\n"
            "    const size_t room = size - used - 1;\n"
            "    const size_t copy = len < room ? len : room;\n"
            "    memcpy(dst + used, src, copy);\n"
            "    dst[used + copy] = '\\0';\n"
            "    return used + len;\n"
            "}\n"
            "void test_store_set_root(const char *root)\n"
            "{\n"
            "    test_strlcpy(s_automation.root_dir, root, sizeof(s_automation.root_dir));\n"
            "}\n"
            "esp_err_t test_store_init(const char *root)\n"
            "{\n"
            "    return claw_automation_store_init(root);\n"
            "}\n"
            "bool test_store_initialized(void)\n"
            "{\n"
            "    return s_automation.initialized;\n"
            "}\n"
            "esp_err_t test_store_load_def(const char *id, claw_automation_def_t *out,\n"
            "                              char **instruction)\n"
            "{\n"
            "    return claw_automation_store_load_def(id, out, instruction);\n"
            "}\n"
            "esp_err_t test_store_save_def(const claw_automation_def_t *def, const char *instruction)\n"
            "{\n"
            "    return claw_automation_store_save_def(def, instruction);\n"
            "}\n"
            "esp_err_t test_publish_pair(const char *id, const char *json, const char *instruction)\n"
            "{\n"
            "    return publish_def_pair(id, json, instruction);\n"
            "}\n"
            "esp_err_t test_recover_pending(void)\n"
            "{\n"
            "    return recover_pending_pairs();\n"
            "}\n"
            "esp_err_t test_read_instruction(const char *id, char **out)\n"
            "{\n"
            "    return read_instruction_alloc(id, out);\n"
            "}\n"
            "bool test_recovery_name_is_safe(const char *name)\n"
            "{\n"
            "    return recovery_name_is_safe(name);\n"
            "}\n"
            "esp_err_t test_recover_legacy_dir(const char *dir)\n"
            "{\n"
            "    return recover_atomic_dir(dir);\n"
            "}\n")

        objects = []
        for name in ("pair_wrapper", "recovery_wrapper", "store_wrapper"):
            obj = work / (name + ".o")
            subprocess.run(flags + includes + ["-c", str(work / (name + ".c")),
                                               "-o", str(obj)], check=True)
            objects.append(obj)

        binary = work / "test_automation_pair"
        subprocess.run(flags + includes + [str(HERE / "test_automation_pair.c"),
                                           *map(str, objects), str(cjson_object),
                                           "-lm", "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)

        # Source-order contract: create/update/rollback all save through the
        # pair seam; the existing txn/<id>.json journal and legacy .new/.bak
        # recovery remain in place.
        save_def = function(store_source, "save_def_locked")
        assert "publish_def_pair" in save_def
        assert "write_atomic" not in save_def
        assert "claw_utils_file_pair_publish" not in save_def
        publish = function(store_source, "publish_def_pair")
        assert publish.index("def_path(") < publish.index("instruction_path(")
        assert "claw_utils_file_pair_publish" in publish
        init = function(store_source, "claw_automation_store_init")
        assert "recover_atomic_dir(path)" in init
        assert "recover_pending_pairs()" in init
        assert "store_lock_init()" in init
        assert '"instructions"' in init
        # Read errors must not be reported as normal recovery completion.
        pending = function(store_source, "recover_pending_pairs")
        assert "errno = 0" in pending
        assert "readdir(handle)" in pending
        assert "errno != 0" in pending
        assert "result = ESP_FAIL" in pending
        legacy_walk = function(store_source, "recover_atomic_dir")
        assert legacy_walk.startswith("static esp_err_t")
        assert "errno = 0" in legacy_walk
        assert "errno != 0" in legacy_walk
        assert "stat(child, &child_st)" in legacy_walk
        assert "S_ISDIR(child_st.st_mode)" in legacy_walk
        safe_name = function(store_source, "recovery_name_is_safe")
        assert "0x20U" in safe_name and "'?'" in safe_name
        assert "return result" in legacy_walk
        begin = function(store_source, "claw_automation_store_begin_txn")
        assert "write_atomic(path" in begin
        load = function(store_source, "load_def_impl_locked")
        assert "read_instruction_alloc(id, out_instruction)" in load
        load_lock = function(store_source, "load_def_impl")
        assert "store_lock()" in load_lock and "store_unlock()" in load_lock
        delete = function(store_source, "delete_def_locked")
        assert "instruction_path(path" in delete
        assert "legacy_instruction_path(path" in delete
        instruction = function(store_source, "instruction_path")
        assert '"defs"' in instruction
        legacy = function(store_source, "legacy_instruction_path")
        assert '"instructions"' in legacy

        automation = (SCHED_SRC / "claw_automation.c").read_text()
        assert automation.count("claw_automation_store_save_def") >= 1
        assert "return claw_automation_store_save_def(def, instruction);" in automation
        assert "claw_automation_create(def, instruction_buf" in automation
        execute = function(automation, "execute_item")
        assert execute.index("automation_lock()") < \
               execute.index("claw_automation_store_load_def")
        assert execute.index("claw_automation_store_load_def") < \
               execute.index("automation_unlock()")
        link = (SCHED_SRC / "claw_automation_link.c").read_text()
        mutate = function(link, "claw_automation_link_mutate")
        assert "ops->save_def(ctx, target" in mutate
        assert "ops->sync_scheduler(ctx, target)" in mutate
        assert mutate.index("ops->save_def(ctx, target") < \
               mutate.index("ops->sync_scheduler(ctx, target)")

        session_source = (ROOT / "components/claw_modules/claw_manager/src/claw_session_mgr.c").read_text()
        session_recover = function(session_source, "recover_session_files")
        assert "errno = 0" in session_recover
        assert "readdir(dir)" in session_recover
        assert "errno != 0" in session_recover
        assert "closedir(dir)" in session_recover
        session_visit = function(session_source, "claw_session_mgr_visit")
        assert "errno = 0" in session_visit
        assert "readdir(dir)" in session_visit
        assert "errno != 0" in session_visit
        assert "closedir(dir)" in session_visit

        print("PASS: source contract (pair save, fail-closed walks, boot recovery, "
              "legacy/txn journal and locked execution load)")


if __name__ == "__main__":
    main()
