#!/usr/bin/env python3
"""Host regression for the transient attachment-pin slice (STO-03).

Run from the repository root:

    python3 tools/tests/attachment_pins/run_tests.py --sanitize

The runner compiles the real `claw_utils_file_pin.c`, the real cap_files
write/delete handlers and the real core release helper (both extracted verbatim
from their production translations units), plus the repository's cJSON. Only
FreeRTOS critical sections, ESP-IDF error/log shims and the mbedtls SHA-256
surface are host adapters; SHA-256 itself is OpenSSL's implementation, so the
production streaming digest path is exercised for real.

Covered behavior:
- pin acquisition of a new path, shared acquisition of identical bytes and
  reference-count release;
- SHA-256 identity matches a known FIPS 180-4 vector;
- same-path replacement while pinned conflicts on acquire and on verification
  and never adopts the replacement;
- unbounded state retains: malformed release metadata keeps the pin;
- bounded registry limit fails explicitly instead of accepting unpinned bytes;
- missing/relative/too-long paths and oversized files are rejected;
- exact, descendant and prefix-boundary mutation decisions;
- production cap_files delete/write handlers return a pinned conflict and
  leave the bytes untouched, then succeed after the terminal release;
- the core release helper drops pins for its queued request paths.

No ESP-IDF build, board, network, NVS or real DATA is involved.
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
CAP_FILES = ROOT / "components/claw_capabilities/cap_files/src/cap_files.c"
CORE_MESSAGES = ROOT / "components/claw_modules/claw_core/src/claw_core_messages.c"
CLAW_UTILS = ROOT / "components/claw_modules/claw_utils"
PIN_SOURCE = CLAW_UTILS / "src/claw_utils_file_pin.c"
CJSON = (ROOT / "application/edge_agent/managed_components/espressif__cjson/cJSON")
HTTP_SERVER = ROOT / "application/edge_agent/components/http_server"

# Modified HTTP handlers are checked with a dependency stub tree: ESP-IDF and
# the device headers are unavailable on the host, but this still catches
# syntax, brace, local-type and declaration mistakes in the edited paths.
SYNTAX_SOURCES = (
    HTTP_SERVER / "http_server_files_api.c",
    HTTP_SERVER / "http_server_webim_sessions.c",
    HTTP_SERVER / "http_server_attachment_manifest.c",
    ROOT / "components/claw_capabilities/cap_files/src/cap_files.c",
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
    "cap_files_write_file_execute",
    "cap_files_delete_file_execute",
)


def extract(source: str, name: str, allow_public: bool = False) -> str:
    prefix = r"^(?:static )?[\w *]+\b" if allow_public else r"^static [\w *]+\b"
    matches = re.findall(prefix + re.escape(name) + r"\([^;]*?\)\s*\n\{.*?^\}",
                         source, re.M | re.S)
    if len(matches) != 1:
        raise RuntimeError(f"Expected exactly one definition of {name}")
    return matches[0]


def production_sources() -> str:
    source = CAP_FILES.read_text()
    roots = source[source.index("/* Sandbox roots"):
                   source.index("static bool cap_files_text_contains_ci")]
    pieces = [roots]
    pieces += [extract(source, name) for name in CAP_FUNCTIONS]
    pieces.append(extract(CORE_MESSAGES.read_text(),
                          "claw_core_release_image_pins", allow_public=True))
    return "\n\n".join(pieces) + "\n"


def openssl_flags() -> list[str]:
    """Locate OpenSSL headers/libs for the SHA-256 host adapter."""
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


def main() -> None:
    if not (CJSON / "cJSON.c").is_file():
        raise SystemExit(f"Missing bundled cJSON at {CJSON}")

    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-O1",
             "-Wall", "-Wextra", "-Werror", "-fno-omit-frame-pointer",
             "-D_GNU_SOURCE", "-pthread"]
    if "--sanitize" in sys.argv[1:]:
        flags += ["-fsanitize=address,undefined"]

    with tempfile.TemporaryDirectory(prefix="claw-attachment-pins-") as temporary:
        build = Path(temporary)
        (build / "production.inc").write_text(production_sources())
        binary = build / "test_attachment_pins"
        # Apple SDK headers deprecate sprintf(3). Suppress that third-party
        # notice only while compiling the vendored cJSON source.
        cjson_object = build / "cJSON.o"
        cjson_flags = flags + (["-Wno-deprecated-declarations"] if sys.platform == "darwin" else [])
        subprocess.run(cjson_flags + ["-I", str(CJSON), "-c", str(CJSON / "cJSON.c"),
                                      "-o", str(cjson_object)], check=True)
        command = flags + [
            "-I", str(build),
            "-I", str(HERE / "include"),
            "-I", str(CLAW_UTILS / "include"),
            "-I", str(CJSON),
            str(HERE / "test_attachment_pins.c"),
            str(PIN_SOURCE),
            str(cjson_object),
        ] + openssl_flags() + ["-lcrypto", "-o", str(binary)]
        subprocess.run(command, check=True)

        env = dict(os.environ)
        if "--sanitize" in sys.argv[1:]:
            env.setdefault("ASAN_OPTIONS",
                           "detect_leaks=0" if sys.platform == "darwin"
                           else "detect_leaks=1")
            env.setdefault("UBSAN_OPTIONS", "halt_on_error=1")
        subprocess.run([str(binary)], check=True, timeout=60, env=env)

        syntax_flags = ["-fsyntax-only", "-D_GNU_SOURCE",
                        "-I", str(build),
                        "-I", str(HERE / "syntax/include"),
                        "-I", str(HTTP_SERVER),
                        "-I", str(HERE / "include"),
                        "-I", str(CLAW_UTILS / "include"),
                        "-I", str(CJSON),
                        "-I", str(ROOT / "components/claw_modules/claw_core/src"),
                        "-I", str(ROOT / "components/claw_modules/claw_core/include"),
                        "-I", str(ROOT / "components/claw_capabilities/cap_files/include")]
        ossl = openssl_flags()
        if len(ossl) >= 2 and ossl[0] == "-I":
            syntax_flags += ossl[:2]
        for source in SYNTAX_SOURCES:
            copy = build / source.name
            copy.write_text(source.read_text())
            subprocess.run(flags + syntax_flags + [str(copy)], check=True)
        # The terminal pin release lives in the agent loop; check it against the
        # combined core/endpoint stub trees used by the two CORE host suites.
        agent_loop_flags = ["-fsyntax-only", "-D_GNU_SOURCE", "-Wno-unused-parameter",
                            "-I", str(CJSON),
                            "-I", str(CLAW_UTILS / "include"),
                            "-I", str(ROOT / "tools/tests/core_response_dispatch/include"),
                            "-I", str(ROOT / "components/claw_modules/claw_endpoint/test_host/include"),
                            "-I", str(ROOT / "components/claw_modules/claw_core/src"),
                            "-I", str(ROOT / "components/claw_modules/claw_core/include"),
                            "-I", str(ROOT / "components/claw_modules/claw_endpoint/include"),
                            "-I", str(ROOT / "components/claw_modules/claw_http/include")]
        subprocess.run(flags + agent_loop_flags + [
            str(ROOT / "components/claw_modules/claw_core/src/claw_core_agent_loop.c")],
            check=True)
        print("PASS: firmware syntax check of modified HTTP Files/Web Chat, cap_files and agent loop")


if __name__ == "__main__":
    main()
