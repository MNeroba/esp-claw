#!/usr/bin/env python3
"""Host regression for the durable attachment manifest (STO-03 follow-up).

Run from the repository root:

    python3 tools/tests/attachment_manifest/run_tests.py --sanitize

The runner compiles the real `claw_utils_attachment_manifest.c` and the real
staged-file publication helper (`claw_utils_file.c`), linking OpenSSL for the
production streaming SHA-256 calls. Only ESP-IDF error/log shims and the
mbedtls SHA-256 surface are host adapters.

Covered behavior:
- atomic save/load through the shared transaction helper, including a stale
  unresolved transaction that must leave the previous manifest readable;
- corrupt and partial manifests are quarantined and never partially adopted;
- restart reconciliation retains available, missing, changed and unknown-owner
  records and never writes or deletes during reconcile;
- same-path replacement is detected at read time and never adopted;
- unknown owners are retained and never cleanup candidates;
- TTL cleanup deletes only positively owned temporary unreferenced files whose
  bytes still match, and retains referenced/permanent/changed/missing ones;
- dry-run preview and bounded deletion limits;
- the 48-record capacity budget and measured table size, unknown-owner
  retention and fail-closed overflow;
- eviction order (unreferenced temporary WebIM, then oldest accepted
  known-owner), metadata-only file retention and reload after eviction;
- worst-case manifest file size below both the derived bound and the 32 KiB
  load cap.

No ESP-IDF build, NVS, board or real DATA is involved.
"""

import ctypes.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
UTILS = ROOT / "components/claw_modules/claw_utils"
MANIFEST_SOURCE = UTILS / "src/claw_utils_attachment_manifest.c"
FILE_SOURCE = UTILS / "src/claw_utils_file.c"
FENCE_SOURCE = UTILS / "src/claw_utils_attachment_fence.c"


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
    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-O1",
             "-Wall", "-Wextra", "-Werror", "-fno-omit-frame-pointer",
             "-Wno-deprecated-declarations", "-D_GNU_SOURCE"]
    if "--sanitize" in sys.argv[1:]:
        flags += ["-fsanitize=address,undefined"]

    with tempfile.TemporaryDirectory(prefix="claw-attachment-manifest-") as temporary:
        build = Path(temporary)
        binary = build / "test_attachment_manifest"
        command = flags + [
            "-I", str(HERE / "include"),
            "-I", str(UTILS / "include"),
            "-I", str(UTILS / "src"),
            str(HERE / "test_attachment_manifest.c"),
            str(MANIFEST_SOURCE),
            str(FILE_SOURCE),
            str(FENCE_SOURCE),
        ] + openssl_flags() + ["-lcrypto", "-o", str(binary)]
        subprocess.run(command, check=True)

        env = dict(os.environ)
        if "--sanitize" in sys.argv[1:]:
            env.setdefault("ASAN_OPTIONS",
                           "detect_leaks=0" if sys.platform == "darwin"
                           else "detect_leaks=1")
            env.setdefault("UBSAN_OPTIONS", "halt_on_error=1")
        subprocess.run([str(binary)], check=True, timeout=90, env=env)
        print("PASS: attachment manifest host regression")


if __name__ == "__main__":
    main()
