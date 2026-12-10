#!/usr/bin/env python3
"""Test the production Telegram transport with scripted HTTP responses, without network I/O."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
SOURCE = HERE.parent / "src"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    default_cjson = Path(os.environ.get("IDF_PATH", ".")) / "components/json/cJSON"
    parser.add_argument("--cjson-dir", type=Path, default=default_cjson)
    args = parser.parse_args()
    if not (args.cjson_dir / "cJSON.c").is_file():
        parser.error("Supply --cjson-dir with cJSON.c and cJSON.h (or export IDF_PATH)")

    # Compile the complete production file. Only platform includes are replaced;
    # the transport, retry policy and chunk delivery code are not copied into tests.
    source = (SOURCE / "cap_im_tg_http.c").read_text()
    source = source.replace('#include "cap_im_tg_internal.h"', '#include "http_transport_host.h"')
    for header in ("claw_utils_string.h", "esp_http_client.h", "esp_crt_bundle.h",
                   "esp_log.h", "freertos/FreeRTOS.h", "freertos/task.h"):
        source = source.replace(f'#include "{header}"', "")
    with tempfile.TemporaryDirectory(prefix="claw-tg-http-") as temporary:
        temporary = Path(temporary)
        production = temporary / "cap_im_tg_http.c"
        production.write_text(source)
        binary = temporary / "test_http_transport"
        command = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-O1",
                   "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                   "-fno-omit-frame-pointer", "-I" + str(HERE), "-I" + str(SOURCE),
                   "-I" + str(args.cjson_dir)]
        # Suppress the Apple SDK's sprintf(3) deprecation only for the vendored
        # cJSON source; the production transport stays warnings-as-errors.
        cjson_object = temporary / "cJSON.o"
        cjson_flags = command + (["-Wno-deprecated-declarations"] if sys.platform == "darwin" else [])
        subprocess.run(cjson_flags + ["-c", str(args.cjson_dir / "cJSON.c"),
                                      "-o", str(cjson_object)], check=True)
        command += [str(production), str(SOURCE / "cap_im_tg_markdown.c"),
                    str(HERE / "test_http_transport.c"),
                    str(cjson_object), "-lm", "-o", str(binary)]
        subprocess.run(command, check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
