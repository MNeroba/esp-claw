#!/usr/bin/env python3
"""Exercise production HTTP and Lua file writers with native filesystem fault hooks."""
import argparse
import ctypes.util
import os
from pathlib import Path
import re
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
HTTP = ROOT / "components/claw_capabilities/cap_http_request/src/cap_http_request.c"
LUA = ROOT / "components/lua_modules/lua_module_storage/src/lua_module_storage.c"
UTILS = ROOT / "components/claw_modules/claw_utils"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--cjson-dir", type=Path, help="SDK directory containing cJSON.c and cJSON.h")
    args = parser.parse_args()
    http = HTTP.read_text()
    start = http.index('static const char *TAG = "cap_http_request";')
    end = http.index("static const claw_cap_descriptor_t s_http_request_descriptors[]", start)
    lua = LUA.read_text()
    functions = re.findall(r"^static int lua_module_storage_write_file\(lua_State \*L\)\n\{.*?^\}\n", lua, re.M | re.S)
    if len(functions) != 1:
        raise RuntimeError("Expected exactly one storage.write_file implementation")
    # The writer now resolves relative paths and consults the attachment fence,
    # so carry the real base-path/resolver/fence helper block with it. The test
    # stubs below the HTTP include supply a permissive DATA root and no pins.
    helpers_start = lua.index("static const char *lua_module_storage_base_path(void)")
    helpers_end = lua.index("static int lua_module_storage_get_root_dir")
    write_helpers = lua[helpers_start:helpers_end]
    lua_lib = ctypes.util.find_library("lua5.4")
    if not lua_lib or not re.fullmatch(r"liblua5\.4\.so(?:\.\d+)*", lua_lib):
        parser.error("Linux Lua 5.4 shared library required")
    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror", "-fno-omit-frame-pointer"]
    if args.sanitize:
        flags += ["-fsanitize=address,undefined", "-no-pie"]
    with tempfile.TemporaryDirectory(prefix="claw-storage-stream-") as directory:
        work = Path(directory)
        (work / "http.inc").write_text(http[start:end])
        (work / "lua.inc").write_text(write_helpers + functions[0])
        (work / "esp_err.h").write_text("#pragma once\ntypedef int esp_err_t;\n"
            "enum { ESP_OK=0, ESP_FAIL=-1, ESP_ERR_NO_MEM=0x101, ESP_ERR_INVALID_ARG=0x102, "
            "ESP_ERR_INVALID_STATE=0x103, ESP_ERR_INVALID_SIZE=0x104 };\n"
            "static inline const char *esp_err_to_name(esp_err_t err) { return err == ESP_OK ? \"ESP_OK\" : \"ESP_ERROR\"; }\n")
        (work / "esp_log.h").write_text("#pragma once\n#include <stdio.h>\n"
            "#define ESP_LOGW(tag, ...) do { (void)(tag); if (0) fprintf(stderr, __VA_ARGS__); } while (0)\n"
            "#define ESP_LOGE ESP_LOGW\n#define ESP_LOGI ESP_LOGW\n")
        extra, libs = [], ["-l:" + lua_lib]
        if args.cjson_dir:
            cjson = args.cjson_dir.resolve()
            if not all((cjson / n).is_file() for n in ("cJSON.c", "cJSON.h")):
                parser.error("--cjson-dir must contain cJSON.c and cJSON.h")
            extra = ["-I", str(cjson), str(cjson / "cJSON.c")]
        else:
            library = ctypes.util.find_library("cjson")
            if not library or not re.fullmatch(r"libcjson\.so(?:\.\d+)*", library):
                parser.error("Provide --cjson-dir or an installed Linux libcjson shared library")
            # Public cJSON 1.x ABI: the production functions read public fields.
            (work / "cJSON.h").write_text("#pragma once\n"
                "typedef struct cJSON { struct cJSON *next, *prev, *child; int type; char *valuestring; "
                "int valueint; double valuedouble; char *string; } cJSON;\n"
                "cJSON *cJSON_Parse(const char *value);\nvoid cJSON_Delete(cJSON *item);\n"
                "cJSON *cJSON_GetObjectItem(const cJSON *object, const char *name);\n"
                "int cJSON_IsString(const cJSON *item);\nint cJSON_IsNumber(const cJSON *item);\nint cJSON_IsObject(const cJSON *item);\n"
                "#define cJSON_ArrayForEach(element, array) for ((element) = ((array) ? (array)->child : 0); (element); (element) = (element)->next)\n")
            libs += ["-l:" + library]
        hooks = ("calloc", "open", "fdopen", "fwrite", "fflush", "fsync", "fclose", "rename", "unlink")
        binary = work / "test"
        subprocess.run(flags + ["-I", str(work), "-I", str(UTILS / "include"),
            str(HERE / "test_storage_stream_writes.c"), str(UTILS / "src/claw_utils_file.c")] + extra +
            ["-Wl,--wrap=" + n for n in hooks] + libs + ["-lm", "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
