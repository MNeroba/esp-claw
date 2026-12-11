#!/usr/bin/env python3
"""Host regression for the HTTP files listing streaming SHA-256 helper."""
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
FILES_API = ROOT / "application/edge_agent/components/http_server/http_server_files_api.c"
OPENSSL = Path("/opt/homebrew/opt/openssl@3")


def function(source: str, name: str) -> str:
    match = re.search(r"(?m)^static bool " + re.escape(name) + r"\s*\([^;]*?\)\s*\n\{",
                      source)
    if not match:
        raise SystemExit("production helper not found")
    depth = 1
    index = match.end()
    while index < len(source) and depth:
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
        index += 1
    if depth:
        raise SystemExit("unbalanced production helper")
    return source[match.start():index] + "\n"


def main() -> int:
    include = ["-I", str(HERE / "fake")]
    if OPENSSL.is_dir():
        include += ["-I", str(OPENSSL / "include")]
    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall",
             "-Wextra", "-Werror", "-Wno-deprecated-declarations", *include]
    link = ["-L", str(OPENSSL / "lib"), "-lcrypto"] if OPENSSL.is_dir() else ["-lcrypto"]

    with tempfile.TemporaryDirectory(prefix="claw-files-hash-") as directory:
        work = Path(directory)
        (work / "hash_function.inc").write_text(
            "/* Extracted verbatim from the production files API. */\n"
            + function(FILES_API.read_text(), "files_sha256_file"))
        binary = work / "test_files_hash"
        subprocess.run(flags + ["-I", str(work), str(HERE / "test_files_hash.c"),
                                "-o", str(binary), *link], check=True)

        cases = []
        for size in (0, 1, 4095, 4096, 4097, 1024 * 1024 + 1, 2 * 1024 * 1024,
                  8 * 1024 * 1024):
            path = work / f"file-{size}"
            path.write_bytes(bytes((i * 37 + 11) & 0xFF for i in range(size)))
            cases.append((path, size, size, True))
            if size > 0:
                cases.append((path, size, size - 1, False))
        path = work / "exact-budget"
        path.write_bytes(b"x" * 8192)
        cases.append((path, 8192, 8192, True))
        cases.append((path, 8192, 100, False))

        for path, size, budget, expected_ok in cases:
            result = subprocess.run([str(binary), str(path), str(budget)],
                                    capture_output=True, text=True)
            ok = result.returncode == 0
            if ok != expected_ok:
                print(f"FAIL size={size} budget={budget} rc={result.returncode}")
                return 1
            if ok:
                expected = hashlib.sha256(path.read_bytes()).hexdigest()
                if result.stdout.strip() != expected:
                    print(f"FAIL size={size} digest={result.stdout.strip()} expected={expected}")
                    return 1
        print(f"PASS: streaming SHA-256 over {len(cases)} size/budget cases")
    return 0


if __name__ == "__main__":
    sys.exit(main())
