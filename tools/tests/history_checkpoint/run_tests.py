#!/usr/bin/env python3
"""Exercise the production checkpoint codec on a host filesystem."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
SRC = ROOT / "components/claw_modules/claw_memory/src"
HERE = Path(__file__).resolve().parent

# Test-only adapter; device builds use ESP-IDF mbedtls.
SHA_HEADER = r'''#pragma once
#include <openssl/sha.h>
#include <stddef.h>
typedef SHA256_CTX mbedtls_sha256_context;
static inline void mbedtls_sha256_init(mbedtls_sha256_context *c) { (void)c; }
static inline void mbedtls_sha256_free(mbedtls_sha256_context *c) { (void)c; }
static inline int mbedtls_sha256_starts(mbedtls_sha256_context *c,int is224) { return !is224 && SHA256_Init(c) ? 0 : -1; }
static inline int mbedtls_sha256_update(mbedtls_sha256_context *c,const unsigned char *p,size_t n) { return SHA256_Update(c,p,n) ? 0 : -1; }
static inline int mbedtls_sha256_finish(mbedtls_sha256_context *c,unsigned char *p) { return SHA256_Final(p,c) ? 0 : -1; }
'''

def openssl_flags():
    """Locate OpenSSL headers/libs. macOS ships none in the default include path.

    OPENSSL_PREFIX overrides discovery. Otherwise Homebrew's openssl@3 (or
    openssl) prefix is used on macOS; other hosts keep their default paths.
    """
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
    if not prefix:
        return []
    root = Path(prefix)
    return ["-I", str(root / "include"), "-L", str(root / "lib")]

with tempfile.TemporaryDirectory(prefix="claw-checkpoint-") as directory:
    work = Path(directory)
    (work / "mbedtls").mkdir()
    (work / "mbedtls/sha256.h").write_text(SHA_HEADER)
    exe = work / "test"
    subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra",
                    "-Werror", "-Wno-deprecated-declarations", "-g",
                    "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                    "-I", str(work), "-I", str(SRC)] + openssl_flags() +
                   [str(SRC / "claw_history_checkpoint.c"),
                    str(HERE / "test_checkpoint.c"), "-lcrypto", "-o", str(exe)], check=True)
    env = dict(os.environ)
    env.setdefault("ASAN_OPTIONS", "detect_leaks=0")
    if sys.platform == "darwin" and "detect_leaks=1" in env["ASAN_OPTIONS"]:
        # Apple's ASan runtime has no LeakSanitizer; keep the other options.
        print("note: LeakSanitizer is unavailable on macOS; detect_leaks disabled",
              file=sys.stderr)
        env["ASAN_OPTIONS"] = env["ASAN_OPTIONS"].replace("detect_leaks=1", "detect_leaks=0")
    subprocess.run([str(exe)], env=env, check=True)
