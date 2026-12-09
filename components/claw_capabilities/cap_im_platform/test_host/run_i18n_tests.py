#!/usr/bin/env python3
"""Verify the production Telegram ID lookup against the frozen c9aa25a RU/EN table."""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
COMPONENTS = HERE.parents[2]
MODULES = COMPONENTS / "claw_modules"
SHIMS = MODULES / "claw_endpoint/test_host/include"
BASELINE_SHA256 = "f26ca53cf38418ad824b48d08c353ae44c9fa0d1258b8d578e3f4b089ec6283b"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cjson-dir", type=Path, default=(
        COMPONENTS.parent / "application/edge_agent/managed_components/espressif__cjson/cJSON"))
    args = parser.parse_args()
    if not (args.cjson_dir / "cJSON.h").is_file():
        parser.error("Supply --cjson-dir containing cJSON.h for the production internal header")
    baseline = HERE / "fixtures/i18n_c9aa25a.inc"
    if hashlib.sha256(baseline.read_bytes()).hexdigest() != BASELINE_SHA256:
        raise ValueError("The c9aa25a fixture changed; do not regenerate expected strings from production")

    includes = [HERE / "include", SHIMS, args.cjson_dir,
                HERE.parent / "src", HERE.parent / "include"]
    includes += [MODULES / name / "include" for name in (
        "claw_cap", "claw_core", "claw_manager", "claw_memory", "claw_utils")]
    with tempfile.TemporaryDirectory(prefix="claw-tg-i18n-") as temporary:
        binary = Path(temporary) / "test_i18n"
        command = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-O1", "-Wall", "-Wextra",
                   "-Werror", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                   "-include", str(SHIMS / "host_compat.h")]
        command += ["-I" + str(path) for path in includes]
        command += [str(HERE / "test_i18n.c"), str(HERE.parent / "src/cap_im_tg_i18n.c"),
                    "-o", str(binary)]
        subprocess.run(command, check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
