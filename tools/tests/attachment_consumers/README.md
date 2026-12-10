# Durable attachment consumers host regression (STO-03 follow-up)

Focused native regression for the consumers of the bounded durable attachment
manifest: the process-wide attachment store, core media preparation, the shared
mutation fence and the read-time session-history annotation.

## Run

```bash
python3 tools/tests/attachment_consumers/run_tests.py --sanitize
```

Requires a C compiler. The runner compiles the real
`claw_utils_attachment_store.c`, `claw_utils_attachment_manifest.c`,
`claw_utils_attachment_fence.c`, `claw_utils_file_pin.c`,
`claw_media_pipeline.c` and `http_server_attachment_history.c`, plus the bundled
cJSON. ESP-IDF error/log shims, a pthread-backed FreeRTOS recursive-mutex
adapter and the mbedtls SHA-256/Base64 surface are the only host adapters.

## Covered behavior

- **Untracked media.** A local image with no manifest record keeps the legacy
  consume path and still becomes a data URL.
- **Tracked media.** Accepted bytes are consumed; a same-size replacement and a
  size-changing replacement fail with an explicit attachment-changed result
  before Base64, never with substituted bytes.
- **Missing tracked media.** An absent recorded file fails with an explicit
  attachment-unavailable result; an absent untracked path keeps the generic
  legacy error.
- **Mutation predicate.** The store's locked predicate conflicts on an exact
  tracked path, on a tracked descendant when requested, on the manifest
  self-path even with zero records, and fails closed on an unnormalizable
  target. Unrelated paths are allowed.
- **Web Chat batch.** Relative path batch tracking, acceptance promotion and
  relative verification.
- **Telegram ownership.** A photo/document recorded with `owner=telegram`
  survives store close/reopen and its changed bytes are rejected before media
  analysis.
- **History annotation.** A user-message history array is annotated in memory
  with `attachments: [{path,status}]` for available/missing/changed/invalid/
  untracked references. The original `text` is unchanged; references are
  deduplicated across the response and bounded to eight unique paths, with
  `attachments_truncated` instead of silent loss.

## Boundaries

- This is not an ESP-IDF build, target run, FATFS power-loss test or real DATA
  migration. The disposable fixture tree lives under `/tmp`.
- History annotation hashes tracked references at read time and is bounded; it
  is not a substitute for protecting the file bytes from other writers.
- Telegram tracking is bounded by the manifest object cap (1 MiB) and is
  best-effort when the manifest/store is unavailable; the existing untracked
  path remains the documented fallback.
