#!/usr/bin/env python3
"""Host regression for AUTO-04: successful automation update response ownership.

Compiles the production execute_update() body unchanged against real cJSON,
with only definition parsing and the durable update mocked. Run with
--sanitize to make the request-ID use-after-free observable instead of
depending on allocator behavior.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
SOURCE = ROOT / "components/claw_capabilities/cap_scheduler/src/claw_automation_cap.c"
HEADER = ROOT / "components/claw_capabilities/cap_scheduler/include/claw_automation.h"
FUNCTION = "execute_update"
ID_LIMIT = "CLAW_AUTOMATION_ID_LEN"


def definition(path, name):
    text = path.read_text()
    pattern = (r"^(?:static )?[\w *]+\b" + re.escape(name)
               + r"\([^;]*?\)\s*\n\{.*?^\}")
    matches = list(re.finditer(pattern, text, re.M | re.S))
    if len(matches) != 1:
        raise RuntimeError(f"Expected one definition of {name} in {path}")
    match = matches[0]
    line = text.count("\n", 0, match.start()) + 1
    return f'#line {line} "{path.as_posix()}"\n{match[0]}\n'


def production_define(path, name):
    match = re.search(rf"^#define {re.escape(name)}\s+(\d+)\s*$",
                      path.read_text(), re.M)
    if not match:
        raise RuntimeError(f"Missing numeric definition of {name} in {path}")
    return f"#define {name} {match.group(1)}\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cjson-dir", type=Path, required=True)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    cjson = args.cjson_dir.resolve()
    if not all((cjson / name).is_file() for name in ("cJSON.c", "cJSON.h")):
        parser.error("--cjson-dir must contain cJSON.c and cJSON.h")
    compiler = os.environ.get("CC", "cc")
    sanitizer = ["-fsanitize=address,undefined"] if args.sanitize else []
    test_flags = [compiler, "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror",
                  "-fno-omit-frame-pointer"] + sanitizer
    with tempfile.TemporaryDirectory(prefix="claw-automation-update-") as directory:
        work = Path(directory)
        (work / "update.inc").write_text(
            production_define(HEADER, ID_LIMIT) + "\n" +
            definition(SOURCE, FUNCTION))
        test_object = work / "test_update.o"
        cjson_object = work / "cJSON.o"
        executable = work / "test_update"
        subprocess.run(test_flags + ["-I" + str(work), "-I" + str(cjson),
                                     "-c", str(HERE / "test_update.c"),
                                     "-o", str(test_object)], check=True)
        # Vendored cJSON is not held to this project's -Werror policy; newer
        # Apple SDKs deprecate the sprintf calls it retains for portability.
        subprocess.run([compiler, "-std=gnu11", "-g", "-O2",
                        "-Wno-deprecated-declarations"] + sanitizer +
                       ["-I" + str(cjson), "-c", str(cjson / "cJSON.c"),
                        "-o", str(cjson_object)], check=True)
        subprocess.run([compiler] + sanitizer +
                       [str(test_object), str(cjson_object), "-lm",
                        "-o", str(executable)], check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
