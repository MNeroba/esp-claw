#!/usr/bin/env python3
"""Exercise production Telegram ingress helpers with host queue/session fixtures."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
COMPONENTS = HERE.parents[2]


def block(source, start, end):
    begin = source.index(start)
    return source[begin:source.index(end, begin)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cjson-dir", type=Path, default=(
        COMPONENTS.parent / "application/edge_agent/managed_components/espressif__cjson/cJSON"))
    args = parser.parse_args()
    if not (args.cjson_dir / "cJSON.c").exists():
        parser.error("Supply --cjson-dir containing cJSON.c and cJSON.h")
    source = (HERE.parent / "src/cap_im_tg.c").read_text()
    memory = (COMPONENTS / "claw_modules/claw_memory/src/claw_memory_utils.c").read_text()
    memory_types = (COMPONENTS / "claw_modules/claw_memory/src/claw_memory_internal.h").read_text()
    manager = (COMPONENTS / "claw_modules/claw_manager/include/claw_session_mgr.h").read_text()
    event = (COMPONENTS / "claw_modules/claw_event_router/include/claw_event.h").read_text()
    types = "\n".join(line for line in manager.splitlines() if line.startswith((
        "#define CLAW_SESSION_PUBLIC_ID_SIZE", "#define CLAW_SESSION_TITLE_SIZE",
        "#define CLAW_SESSION_MGR_ALIAS_MAX"))) + "\n"
    end = manager.index("} claw_session_info_t;") + len("} claw_session_info_t;")
    types += manager[manager.rfind("typedef struct {", 0, end):end] + "\n"
    types += block(event, "typedef struct {", "esp_err_t claw_event_clone")
    end = source.index("} cap_im_tg_attachment_job_t;") + len("} cap_im_tg_attachment_job_t;")
    types += source[source.rfind("typedef struct {", 0, end):end]
    types += "\n" + "\n".join(line for line in source.splitlines()
        if line.startswith("#define CAP_IM_TG_REPLY_QUOTE_MAX_BYTES"))
    types += "\n" + "\n".join(line for line in memory_types.splitlines()
        if line.startswith("#define CLAW_MEMORY_DEFAULT_MAX_MESSAGE_CHARS"))
    helpers = "\n".join([
        block(memory, "size_t utf8_sequence_len(", "void utf8_copy_chars("),
        block(memory, "size_t claw_memory_text_buffer_size(", "char *claw_memory_session_path_dup("),
        block(memory, "void claw_memory_normalize_session_text(", "claw_memory_backend_format_t claw_memory_backend_format_from_type("),
        block(source, "static bool cap_im_tg_public_session_valid(", "static void cap_im_tg_log_stack_watermark("),
        block(source, "static void cap_im_tg_free_attachment_job(", "static size_t cap_im_tg_image_storage_limit("),
        block(source, "static esp_err_t cap_im_tg_inspect_image_session(", "static bool cap_im_tg_forward_saved_attachment("),
        block(source, "static bool cap_im_tg_queue_attachment(", "static void cap_im_tg_handle_callback_query("),
        block(source, "static esp_err_t cap_im_tg_build_reply_context(", "static void cap_im_tg_handle_message("),
    ])
    with tempfile.TemporaryDirectory(prefix="claw-tg-ingress-") as temporary:
        build = Path(temporary)
        (build / "ingress_types.h").write_text(types)
        (build / "ingress_helpers.inc").write_text(helpers)
        binary = build / "test_ingress"
        command = [
            os.environ.get("CC", "cc"), "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            "-I" + str(build), "-I" + str(args.cjson_dir),
        ]
        # Suppress the Apple SDK's sprintf(3) deprecation only for the vendored
        # cJSON source; test code is still compiled with warnings-as-errors.
        cjson_object = build / "cJSON.o"
        cjson_flags = command + (["-Wno-deprecated-declarations"] if sys.platform == "darwin" else [])
        subprocess.run(cjson_flags + ["-c", str(args.cjson_dir / "cJSON.c"),
                                      "-o", str(cjson_object)], check=True)
        command += [
            str(HERE / "test_ingress.c"), str(cjson_object),
            "-lm", "-o", str(binary),
        ]
        subprocess.run(command, check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
