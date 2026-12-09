#!/usr/bin/env python3
"""Build the real no-screen bindings with Lua and LVGL headers, not a Lua mock.

Needs host cc/cmake and the Lua/LVGL managed components already fetched by IDF.
Only ESP error names and cap_lua registration/job context are adapted for host.
No renderer or display service is supplied: an accidental runtime dependency
fails to link. No firmware files or build configuration are changed.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
LVGL_MODULE = ROOT / "components/lua_modules/lua_module_lvgl"
DISPLAY_MODULE = LVGL_MODULE.parent / "lua_module_display"
FULL_LVGL_SOURCES = {
    "lua_module_lvgl", "lua_lvgl_core_widgets", "lua_lvgl_image", "lua_lvgl_line",
    "lua_lvgl_complex_widgets", "lua_lvgl_demos", "lua_lvgl_events", "lua_lvgl_eaf",
    "lua_lvgl_font", "lua_lvgl_extra_widgets", "lua_lvgl_layout", "lua_lvgl_methods",
    "lua_lvgl_object", "lua_lvgl_parse", "lua_lvgl_runtime", "lua_lvgl_style",
    "lua_lvgl_symbols", "lua_lvgl_value",
}
FULL_DISPLAY_SOURCES = {
    "display_color", "display_text", "lua_module_display", "display_dirty",
    "display_core", "display_raster", "display_bitmap",
}


def run(command: list[str], **kwargs) -> subprocess.CompletedProcess:
    return subprocess.run(command, check=True, text=True, **kwargs)


def cmake_sources(directory: Path, enabled: bool, temp: Path) -> list[Path]:
    output = temp / "sources.txt"
    script = temp / "gate.cmake"
    script.write_text(
        "function(idf_component_register)\n"
        '  cmake_parse_arguments(C "" "" "SRCS;INCLUDE_DIRS;REQUIRES" ${ARGN})\n'
        f'  file(WRITE "{output.as_posix()}" "${{C_SRCS}}")\n'
        "endfunction()\n"
        f"set(CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT {'ON' if enabled else 'OFF'})\n"
        f'include("{(directory / "CMakeLists.txt").as_posix()}")\n'
    )
    run(["cmake", "-P", str(script)], capture_output=True)
    return [directory / source for source in output.read_text().split(";")]


def validate_gates(temp: Path) -> list[Path]:
    full_lvgl = cmake_sources(LVGL_MODULE, True, temp)
    full_display = cmake_sources(DISPLAY_MODULE, True, temp)
    assert {p.stem for p in full_lvgl} == FULL_LVGL_SOURCES
    assert {p.stem for p in full_display} == FULL_DISPLAY_SOURCES
    headless_lvgl = cmake_sources(LVGL_MODULE, False, temp)
    headless_display = cmake_sources(DISPLAY_MODULE, False, temp)
    assert {p.stem for p in headless_lvgl} == {
        "lua_lvgl_headless", "lua_lvgl_symbols", "lua_lvgl_demos"
    }
    assert {p.stem for p in headless_display} == {
        "lua_module_display", "display_color", "display_text"
    }
    # Derive the public function contract from the full binding's own tables.
    module_source = (LVGL_MODULE / "src/lua_module_lvgl.c").read_text()
    table_names = re.findall(r"lua_lvgl_register_funcs\(L, (\w+)\)", module_source)
    all_sources = "\n".join(p.read_text() for p in full_lvgl)
    keys = {"PANEL_IF_IO", "PANEL_IF_RGB", "PANEL_IF_MIPI_DSI", "SYMBOL"}
    for name in table_names:
        tables = re.findall(r"const luaL_Reg " + name + r"\[\] = \{(.*?)\n\};", all_sources, re.S)
        assert tables, name
        for table in tables:
            keys.update(re.findall(r'\{"([^"]+)"', table))
    assert len(keys) == 47  # 43 functions + three panel constants + SYMBOL.
    (temp / "expected_lvgl_keys.h").write_text(
        "static const char *const expected_lvgl_keys[] = {\n" +
        ",\n".join(json.dumps(key) for key in sorted(keys)) + "\n};\n"
    )
    print("CMake display/headless source selection and 43-function API: PASS", flush=True)
    return headless_lvgl + headless_display


def fixtures(temp: Path) -> tuple[Path, Path]:
    (temp / "sdkconfig.h").write_text("#pragma once\n#define CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT 0\n")
    (temp / "esp_err.h").write_text("""#pragma once
typedef int esp_err_t;
enum { ESP_OK = 0, ESP_FAIL = -1, ESP_ERR_NO_MEM = 0x101,
       ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_SIZE, ESP_ERR_NOT_SUPPORTED, ESP_ERR_NOT_FOUND };
const char *esp_err_to_name(esp_err_t err);
""")
    (temp / "cap_lua.h").write_text("""#pragma once
#include "esp_err.h"
#include "lua.h"
typedef void (*cap_lua_exit_cleanup_fn_t)(lua_State *L);
esp_err_t cap_lua_register_module(const char *name, lua_CFunction open_fn);
esp_err_t cap_lua_register_exit_cleanup(cap_lua_exit_cleanup_fn_t cleanup);
const char *cap_lua_runtime_job_id(lua_State *L);
""")
    (temp / "esp_log.h").write_text("#pragma once\n#define ESP_LOGE(tag, ...) ((void)(tag))\n")
    # A real, valid one-glyph DFN1 font, then a truncated font for the error path.
    font = temp / "minimal.dfn"
    font.write_bytes(struct.pack("<4shhhHII", b"DFN1", 1, 0, 1, 0, 1, 65) +
                     struct.pack("<IIhhhHH", 65, 0, 1, 0, 0, 1, 1) + b"\x80")
    bad_font = temp / "truncated.dfn"
    bad_font.write_bytes(b"DFN1")
    return font, bad_font


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--managed-components", type=Path,
                        default=ROOT / "application/edge_agent/managed_components")
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    parser.add_argument("--sanitize", action="store_true", help="enable ASan + UBSan")
    args = parser.parse_args()
    lua = args.managed_components.resolve() / "espressif__lua/lua"
    lvgl = args.managed_components.resolve() / "lvgl__lvgl"
    if not (lua / "lapi.c").exists() or not (lvgl / "lvgl.h").exists():
        parser.error("fetch managed Lua/LVGL dependencies with IDF, or pass --managed-components")
    lua_sources = sorted(str(path) for path in lua.glob("*.c")
                         if path.name not in {"lua.c", "luac.c", "onelua.c", "ltests.c"})
    with tempfile.TemporaryDirectory(prefix="esp-claw-headless-") as temporary:
        temp = Path(temporary)
        sources = validate_gates(temp)
        font, bad_font = fixtures(temp)
        common = [args.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra",
                  "-Werror=implicit-function-declaration", "-ffunction-sections", "-fdata-sections",
                  "-DLUA_USE_LINUX", "-DLUA_USE_APICHECK", "-DLV_CONF_SKIP=1", "-DLV_KCONFIG_IGNORE=1",
                  "-DLV_USE_DEMO_MUSIC=0", "-DLV_USE_DEMO_STRESS=0", "-DLV_USE_DEMO_BENCHMARK=0",
                  "-DLV_USE_DEMO_KEYPAD_AND_ENCODER=0", "-DLV_USE_DEMO_VECTOR_GRAPHIC=0"]
        if args.sanitize:
            common += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie"]
        for include in (temp, lua, lvgl, LVGL_MODULE / "src", DISPLAY_MODULE / "src",
                        ROOT / "components/common/esp_painter/include"):
            common += ["-I", str(include)]
        # Exercise optional pre-init APIs both ways, including a named demo whose
        # native implementation must remain unlinked on a board without a screen.
        for tiny_ttf, chart, demo in ((1, 1, 0), (0, 0, 1)):
            executable = temp / f"contract-{tiny_ttf}-{chart}-{demo}"
            command = common + [f"-DLV_USE_TINY_TTF={tiny_ttf}", f"-DLV_USE_CHART={chart}",
                                f"-DLV_USE_DEMO_WIDGETS={demo}"]
            command += [str(path) for path in sources] + lua_sources + [str(HERE / "headless_contract.c")]
            command += ["-Wl,--gc-sections", "-lm", "-ldl", "-o", str(executable)]
            run(command)
            env = dict(os.environ)
            # Keep ASan/LSan defaults. Hosts that cannot run LeakSanitizer can
            # explicitly pass ASAN_OPTIONS=detect_leaks=0 without changing tests.
            env.setdefault("UBSAN_OPTIONS", "halt_on_error=1")
            run([str(executable), str(HERE / "headless_contract.lua"), str(font), str(bad_font)], env=env)
    print("Both headless configurations passed; no renderer/service/task implementation linked.", flush=True)


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as error:
        raise SystemExit(f"Contract command failed with exit status {error.returncode}") from None
    except OSError as error:
        raise SystemExit(f"Cannot run host contract: {error}. Check host cc/cmake and input paths.") from None
