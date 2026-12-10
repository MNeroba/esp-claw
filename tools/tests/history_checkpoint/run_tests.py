#!/usr/bin/env python3
"""Exercise the production checkpoint codec on a host filesystem."""
import os
from pathlib import Path
import subprocess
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

with tempfile.TemporaryDirectory(prefix="claw-checkpoint-") as directory:
    work = Path(directory)
    (work / "mbedtls").mkdir()
    (work / "mbedtls/sha256.h").write_text(SHA_HEADER)
    exe = work / "test"
    subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra",
                    "-Werror", "-Wno-deprecated-declarations", "-g",
                    "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                    "-I", str(work), "-I", str(SRC), str(SRC / "claw_history_checkpoint.c"),
                    str(HERE / "test_checkpoint.c"), "-lcrypto", "-o", str(exe)], check=True)
    env = dict(os.environ)
    env.setdefault("ASAN_OPTIONS", "detect_leaks=0")
    subprocess.run([str(exe)], env=env, check=True)
