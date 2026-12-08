# Intelligent Memory & Context Management 2.0 — implementation notes

Baseline: `f20116c7`. This is a targeted P0 increment, not a full rewrite.

## P0 compatibility fixes

### Memory extraction

`claw_memory_llm_chat_with_runtime()` now takes a source session id and passes
`memory_extract:<source-session-id>` as the LLM request session. The async
worker already carried the original session id; it is now propagated through
`claw_memory_auto_extract_prepare_with_runtime()`.

### Session title

`claw_core_generate_session_title()` now accepts the source session id and uses
`session_title:<source-session-id>` for the OpenCode Go request. The output
budget is 128 tokens and the title prompt asks for 2–5 words in the user's
language.

### Non-blocking auxiliary work

- Memory extraction results are applied by the existing async memory worker.
  `claw_memory_async_extract_take_summary_list()` no longer waits with
  `portMAX_DELAY`; if a job is not ready it returns immediately and the main
  response proceeds.
- Session title generation was removed from `app_claw_persist_context()`.
  A bounded one-shot low-priority task (`title_gen`, one at a time) performs the
  title request and writes the catalog title. The main response does not wait.
- No persistent worker was added.

## Memory mode

Persistent `memory_mode` setting: `off`, `manual`, `smart` (default `smart`).
Automatic extraction is enabled only in `smart`; explicit memory commands
remain available in all modes. Web UI exposes the setting on the Memory page.
No migration or bulk extraction of old history is performed.

## Verification

- `idf.py build` passes.
- Frontend typecheck/build passes.
- Real OpenCode Go memory extraction succeeded in an isolated test session: the
  test statement was extracted and a correction produced a superseding record.
  The test records were then removed from `memory_records.jsonl`,
  `memory_index.json` and `MEMORY.md`; the pre-existing manual memory record was
  preserved.
- Title generation was attempted asynchronously but the test request did not
  produce a model title; the shortened first-message fallback remained. The
  session-id propagation is implemented but a successful live title request was
  not observed.
- Memory mode default `smart` is readable through the config API.
- Main response latency was not instrumented; the title request is no longer in
  the persist callback and the memory stage-note path no longer waits on the
  worker.
- Test session was deleted after the check.

## Not implemented in this increment

The following requested 2.0 items remain open and are **not** claimed as done:

- Smart local pre-filter and bounded multi-message extraction batches;
- automatic relevance ranking with the 8-fact / 1536-token caps;
- adaptive context allocation across all listed buckets;
- automatic context compaction threshold and summary refresh;
- separate auxiliary token budgets/usage counters for all six purposes;
- Web UI CRUD/search/filter/pin for individual memory records and session
  summary views;
- new Telegram `/memory`, `/remember`, `/recall`, `/forget`, `/compact`
  presentation work;
- extended memory diagnostics and queue/usage metrics.

The existing `claw_memory`, `memory_recall`, compaction metadata, storage
formats and manual memory commands are preserved. No automatic user-session or
memory deletion was performed.

## Size

Firmware 3 336 544 B; frontend 214 697 B gzip.
