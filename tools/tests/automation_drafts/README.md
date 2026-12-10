# Automation draft host regressions

Native host coverage for the scheduler draft lifecycle and the HTTP Files
upload publication path. Production functions are extracted from their current
translation units; only host files, cJSON and linker fault hooks are supplied by
the harness.

## Run

From the repository root:

```bash
python3 tools/tests/automation_drafts/run_tests.py \
  --cjson-dir application/edge_agent/managed_components/espressif__cjson/cJSON \
  --sanitize
```

`--upload-only` runs just the file-publication scenarios and does not require
cJSON. `--skip-upload` skips that subtest entirely.

## Draft tests

The default suite compiles and runs the preview, list/draft JSON lifetime,
confirmation and draft-deletion regressions. It extracts the real
`claw_automation_draft.c`, `claw_automation_store.c` and
`claw_automation_cap.c` definitions and uses the real cJSON parser.

The vendored cJSON source is compiled as a separate object. On macOS only that
object gets `-Wno-deprecated-declarations`, because the SDK headers deprecate
`sprintf(3)`; project and test sources remain under `-Werror`.

## Upload test and Linux-only execution

`test_upload.c` interposes libc calls with GNU ld `--wrap` to inject
allocation, write, flush, sync, close, rename, open and stat failures while
running the real `files_upload_handler`. GNU `--wrap` is not implemented by
Apple ld, so the runner does not attempt to link this subtest on macOS.

Instead, the macOS runner compiles every upload translation unit and the
extracted handler plus its static helpers, then reports:

```text
SKIP: test_upload requires GNU ld --wrap (Linux-only); extracted upload handler compile check PASSED
```

That keeps extraction drift visible on macOS without claiming runtime coverage.
Full upload fault-injection execution remains Linux-only; it is not a macOS or
firmware pass. On a GNU ld host the runner links and executes all upload
scenarios normally.
