#!/usr/bin/env python3
"""Host regression for durable attachment mutation fencing (STO-03 follow-up).

Run from the repository root:

    python3 tools/tests/attachment_mutation_fence/run_tests.py --sanitize

The runner compiles:

- the real pure predicate (`claw_utils_attachment_fence.c`);
- the real process-wide store and manifest (`claw_utils_attachment_store.c`,
  `claw_utils_attachment_manifest.c`) and their staged publication helper;
- the real transient pin registry (`claw_utils_file_pin.c`);
- the real Files API upload/delete/mkdir handlers and the real cap_files
  write/delete/copy/move handlers, extracted verbatim from their production
  translation units;
- the real `lua_module_storage.c` and the repository's vendored Lua 5.4 sources,
  driven by a host `lua_State` fixture for relative-path resolution, traversal,
  root self-path, manifest self-protection and byte preservation.

Only ESP-IDF error/log shims, FreeRTOS recursive mutexes, NVS/cap_lua stubs and
the mbedtls SHA-256 surface are host adapters. SHA-256 is OpenSSL's
implementation, so the production streaming digest path is exercised for real.

Covered behavior:
- pure predicate: exact, descendant, component-boundary, case-insensitive and
  normalized conflicts; manifest self-paths are always RESERVED; too-long
  paths are UNVERIFIABLE (fail closed); untracked paths are ALLOWED;
- missing manifest: self-paths are still fenced while ordinary writes are
  allowed (the device is not bricked);
- store predicate: exact/descendant conflicts, release after forgetting a
  record, and a closed store returning allowed;
- Files API upload/delete/recursive delete/mkdir return 409 and preserve the
  tracked bytes and the manifest bytes; untracked operations still succeed;
- cap_files write/delete/copy-destination/move-source+destination all conflict
  and preserve bytes; copy from a tracked source (read-only) still succeeds;
- corrupt manifest: the store opens degraded with zero records, the quarantine
  copy is preserved and reserved, previously tracked paths are no longer
  recognized (no global lockout), and cleanup deletes nothing.
"""

import ctypes.util
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
UTILS = ROOT / "components/claw_modules/claw_utils"
CJSON = (ROOT / "application/edge_agent/managed_components/espressif__cjson/cJSON")
FILES_API = ROOT / "application/edge_agent/components/http_server/http_server_files_api.c"
CAP_FILES = ROOT / "components/claw_capabilities/cap_files/src/cap_files.c"

FENCE_SOURCE = UTILS / "src/claw_utils_attachment_fence.c"
MANIFEST_SOURCE = UTILS / "src/claw_utils_attachment_manifest.c"
STORE_SOURCE = UTILS / "src/claw_utils_attachment_store.c"
FILE_SOURCE = UTILS / "src/claw_utils_file.c"
PIN_SOURCE = UTILS / "src/claw_utils_file_pin.c"

LUA_DIR = (ROOT / "application/edge_agent/managed_components/"
           "espressif__lua/lua")
LUA_STORAGE_SOURCE = (ROOT / "components/lua_modules/lua_module_storage/src/"
                      "lua_module_storage.c")
LUA_PATH_TEST = HERE / "test_lua_storage_paths.c"
# The Lua interpreter (lua.c), compiler, single-file distribution and upstream
# test driver are not part of the library used by this firmware.
LUA_EXCLUDED_SOURCES = {"lua.c", "luac.c", "onelua.c", "ltests.c"}

FILES_FUNCTIONS = (
    "files_mutation_conflicts",
    "files_manifest_conflicts",
    "files_send_pinned_conflict",
    "files_send_attachment_unavailable",
    "files_send_manifest_conflict",
    "mkdir_parents",
    "files_upload_handler",
    "rmdir_recursive",
    "files_delete_handler",
    "files_mkdir_handler",
)

CAP_FUNCTIONS = (
    "cap_files_utf8_is_valid",
    "cap_files_path_is_valid",
    "cap_files_path_is_writable",
    "cap_files_path_is_pinned",
    "cap_files_path_is_manifest_protected",
    "cap_files_resolve_path",
    "cap_files_ensure_dir",
    "cap_files_ensure_parent_dirs",
    "cap_files_copy_file_internal",
    "cap_files_write_file_execute",
    "cap_files_delete_file_execute",
    "cap_files_copy_file_execute",
    "cap_files_move_file_execute",
)


def extract(source: str, name: str) -> str:
    pattern = r"^static [\w *]+\b" + re.escape(name) + r"\([^;]*?\)\s*\n\{.*?^\}"
    matches = re.findall(pattern, source, re.M | re.S)
    if len(matches) != 1:
        raise RuntimeError(f"Expected exactly one definition of {name}")
    return matches[0]


def production_sources() -> tuple[str, str]:
    files = FILES_API.read_text()
    files_inc = "\n\n".join(extract(files, name) for name in FILES_FUNCTIONS) + "\n"

    cap = CAP_FILES.read_text()
    roots = cap[cap.index("/* Sandbox roots"):
                cap.index("static bool cap_files_text_contains_ci")]
    define = re.search(r"^#define CAP_FILES_COPY_BUFFER_SIZE [^\n]+$", cap, re.M)
    if not define:
        raise RuntimeError("Copy buffer definition missing")
    cap_inc = "\n\n".join([roots, define.group(0)] +
                          [extract(cap, name) for name in CAP_FUNCTIONS]) + "\n"
    return files_inc, cap_inc


def openssl_flags() -> list[str]:
    prefix = os.environ.get("OPENSSL_PREFIX")
    if not prefix and sys.platform == "darwin":
        for formula in ("openssl@3", "openssl"):
            try:
                candidate = subprocess.check_output(
                    ["brew", "--prefix", formula], text=True,
                    stderr=subprocess.DEVNULL).strip()
            except (OSError, subprocess.CalledProcessError):
                continue
            if (Path(candidate) / "include/openssl/sha.h").is_file():
                prefix = candidate
                break
    library = ctypes.util.find_library("crypto")
    if not prefix and not library:
        raise SystemExit(
            "OpenSSL is required for the SHA-256 host adapter; set "
            "OPENSSL_PREFIX to an OpenSSL installation.")
    flags = []
    if prefix:
        root = Path(prefix)
        flags += ["-I", str(root / "include"), "-L", str(root / "lib")]
    return flags


def lua_library_sources() -> list[str]:
    if not (LUA_DIR / "lua.h").is_file():
        raise SystemExit(f"Missing vendored Lua headers at {LUA_DIR}")
    sources = [str(path) for path in sorted(LUA_DIR.glob("*.c"))
               if path.name not in LUA_EXCLUDED_SOURCES]
    if not sources:
        raise SystemExit(f"Missing vendored Lua sources at {LUA_DIR}")
    return sources


def main() -> None:
    if not (CJSON / "cJSON.c").is_file():
        raise SystemExit(f"Missing bundled cJSON at {CJSON}")

    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-O1",
             "-Wall", "-Wextra", "-Werror", "-fno-omit-frame-pointer",
             "-Wno-deprecated-declarations", "-D_GNU_SOURCE", "-pthread"]
    if "--sanitize" in sys.argv[1:]:
        flags += ["-fsanitize=address,undefined"]

    with tempfile.TemporaryDirectory(prefix="claw-attachment-fence-") as temporary:
        build = Path(temporary)
        files_inc, cap_inc = production_sources()
        (build / "files.inc").write_text(files_inc)
        (build / "cap.inc").write_text(cap_inc)
        binary = build / "test_attachment_mutation_fence"
        command = flags + [
            "-I", str(build),
            "-I", str(HERE / "include"),
            "-I", str(UTILS / "include"),
            "-I", str(UTILS / "src"),
            "-I", str(CJSON),
            str(HERE / "test_attachment_mutation_fence.c"),
            str(FENCE_SOURCE),
            str(STORE_SOURCE),
            str(MANIFEST_SOURCE),
            str(FILE_SOURCE),
            str(PIN_SOURCE),
            str(CJSON / "cJSON.c"),
        ] + openssl_flags() + ["-lcrypto", "-o", str(binary)]
        subprocess.run(command, check=True)

        env = dict(os.environ)
        if "--sanitize" in sys.argv[1:]:
            env.setdefault("ASAN_OPTIONS",
                           "detect_leaks=0" if sys.platform == "darwin"
                           else "detect_leaks=1")
            env.setdefault("UBSAN_OPTIONS", "halt_on_error=1")
        subprocess.run([str(binary)], check=True, timeout=90, env=env)

        # Run the real Lua storage module through the repository's vendored Lua
        # interpreter so relative/absolute resolution, traversal, the DATA root
        # self-path, manifest self-protection and byte preservation are exercised
        # end to end rather than only syntax-checked.
        lua_binary = build / "test_lua_storage_paths"
        lua_sources = lua_library_sources()
        lua_link = ["-lm"] + (["-ldl"] if sys.platform.startswith("linux") else [])
        subprocess.run(flags + [
            "-Wno-unused-function",
            "-DLUA_32BITS=1",
            "-I", str(HERE / "include"),
            "-I", str(LUA_DIR),
            "-I", str(ROOT / "components/lua_modules/lua_module_storage/src"),
            "-I", str(UTILS / "include"),
            "-I", str(UTILS / "src"),
            str(LUA_PATH_TEST),
            str(LUA_STORAGE_SOURCE),
            str(FENCE_SOURCE),
            str(STORE_SOURCE),
            str(MANIFEST_SOURCE),
            str(FILE_SOURCE),
            str(PIN_SOURCE),
        ] + lua_sources + openssl_flags() + [
            "-lcrypto",
        ] + lua_link + ["-o", str(lua_binary)], check=True)
        subprocess.run([str(lua_binary)], check=True, timeout=120, env=env)

        subprocess.run(flags + [
            "-fsyntax-only",
            "-I", str(HERE / "include"),
            "-I", str(LUA_DIR),
            "-I", str(ROOT / "components/lua_modules/lua_module_storage/src"),
            "-I", str(UTILS / "include"),
            str(LUA_STORAGE_SOURCE),
        ], check=True)

        print("PASS: attachment mutation fence and Files/cap_files byte preservation")
        print("PASS: Lua storage relative path resolution, fencing and byte preservation")
        print("PASS: firmware syntax check of Lua storage manifest fencing")


if __name__ == "__main__":
    main()
