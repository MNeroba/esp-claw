# Intelligent Memory & Context Management 2.0 — implementation notes

Baseline: `f20116c7`. This is a targeted P0 increment, not a full rewrite.

> **Historical record.** The sections below describe the 2.0–2.2 increments at
> their stated revisions. Later packages added automatic incremental summaries,
> verified checkpoint slots, bounded checkpoint windows and adaptive history
> selection; see [session-summary.md](session-summary.md) and
> [context-budget.md](context-budget.md). Statements that summarization or the
> context target were "not implemented" apply only to the historical increment
> and are not current behavior.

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

## Not implemented in this historical increment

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

---

# 2.1 stabilization and retrieval increment

## Auxiliary request priority

- Extraction is no longer queued at request start. It is scheduled only from
  `claw_memory_persist_context_callback()` after the turn is persisted, so it
  cannot take the LLM reservation before the interactive request.
- The memory worker priority was lowered from 5 to 2. Title generation remains a
  bounded one-shot low-priority task (priority 2).
- Automatic extraction is skipped when the request performed an explicit memory
  write. Manual-write state is peeked by the stage-note path and consumed after
  persistence.
- Each extraction job captures a memory generation. A manual forget/update
  increments the generation; older jobs discard their LLM result instead of
  re-saving a deleted fact.
- The stage-note path no longer waits for extraction; completed results are
  applied by the existing worker.

Limitations: there is no hard cancellation of an in-flight auxiliary HTTPS
request if a new interactive request arrives while it already owns the LLM
reservation. FreeRTOS priority and post-turn scheduling reduce, but do not
mathematically eliminate, that contention window.

## Smart filter

`claw_memory_async_extract_ensure_started()` now applies a local pre-filter:

- skips Telegram-style commands and service markers (`/`, `[`);
- skips short messages (<16 bytes) unless they contain explicit memory words;
- skips greetings/acknowledgements in RU/EN/LV;
- skips questions unless an explicit remember/update/forget instruction exists;
- skips automation/scheduler-originated requests.

Explicit memory words bypass the filter. This uses no extra LLM call.

## Title generation

The one-shot title task retries at most once with a 1 s delay. Manual titles
remain protected by the catalog claim check. The title request uses
`session_title:<session id>` and a 128-token output budget. The catalog currently
models pending/completed through the claim + generated flag; an explicit
pending/running/failed state machine and backoff schedule are not yet exposed.

## Retrieval

The long-term context provider still emits summary labels for `memory_recall`,
and now additionally ranks current, non-deleted memory records against the
current user text:

- tags/keywords/content substring matches;
- manual source and recency bonuses;
- maximum 8 records;
- maximum 1536 estimated tokens (4 chars ≈ 1 token);
- no match means no automatically injected records.

Pinned records, category weighting, recent-session-context expansion and a
dedicated selected-fact counter are not yet implemented. `memory_recall` remains
the authoritative detailed search.

## Verification

- `idf.py build` passes.
- Frontend typecheck/build passes.
- The earlier real extraction test remains the only successful live auxiliary
  LLM check; test records were removed afterwards.
- Cross-session automatic retrieval was not executed end-to-end in this
  increment, so it is not claimed as proven.
- Main-response latency and provider token usage were not instrumented.
- Memory Mode default `smart` is persisted; no automatic compaction was added.

## Build

Firmware 3 338 240 B; frontend 214 697 B gzip.

---

# 2.1 hotfix

## Retrieval correctness

- A record now receives recency/source bonuses only after at least one real
  query match (content, keyword or tag). No match means no fact is injected.
- Every active record is scanned; only a bounded Top-8 heap is retained. The old
  first-32-candidates cutoff was removed.
- RU/EN/LV UTF-8 case folding was added for Cyrillic and Latvian uppercase
  letters before normalized comparison.
- Records carrying the `pinned` tag are excluded from automatic selection to
  avoid duplicating the pinned provider.
- Summary labels are capped at 32 labels / roughly 4 KiB of catalog text.
- Limits remain 8 facts and 1536 estimated tokens; `memory_recall` is unchanged.

## Smart filter

Acknowledgement/greeting matching now compares the complete normalized message,
not arbitrary substrings. Standalone `да`, `нет`, `ок`, `hi`, `no`, `ok` etc. are
skipped, while messages such as “Я всегда предпочитаю короткие ответы” and
“I think my preferred language is Russian” pass. A question mark no longer
rejects a message by itself.

## Revision consistency

- Memory store, update and forget operations bump a shared write revision.
  Manual-request marking also bumps it.
- Extraction jobs capture the revision after the user turn is persisted.
- Before applying an extraction result, the worker takes the memory write guard,
  compares the job revision with the current revision, and only then applies the
  result. Stale jobs are discarded.
- The LLM network request itself is performed outside the write guard.
- Extraction remains scheduled only after a successful persisted user turn.

Residual limitation: not every public manual write path takes the common write
guard around its entire multi-step storage transaction yet; the revision check
closes the common stale-job race, but a fully serialized all-writer transaction
lock remains follow-up work.

## Verification

- ESP-IDF build passes; application slot flashed.
- Existing user data preserved: one pre-existing manual memory record remains.
- No new live LLM requests were made for this hotfix; cross-session retrieval and
  duplicate/correction tests remain unverified in this increment.
- Firmware 3 339 216 B; frontend 214 697 B gzip.

---

# 2.2 adaptive context increment

## Implemented

- Memory extraction now sets an explicit `max_output_tokens=512`.
- Normal session-history context is built from the existing history index rather
  than loading the complete session JSON:
  - validates the data/index pair;
  - applies existing compaction metadata before selecting records;
  - reads only the recent index range;
  - starts at a user-record boundary to preserve turn/tool sequences;
  - injects the existing compaction summary note when present.
- The `recent_messages` setting is wired into the history provider (default 12).
- In Web UI 2.2, **Memory → Context Management** exposes the active recent
  message setting (6, 12, or 20). Automatic compaction, the input token target
  and the summary budget retain their NVS values and have no editing controls.
- Existing memory data, profile, skills and automations were not changed.

## Not implemented in this historical revision

This increment does **not** claim the full 2.2 feature set:

- no new Context Budget Manager or token-bucket enforcement for system prompt,
  profile, pinned, memory, summary, tools and current request;
- no automatic LLM summarization/compaction and no incremental summary position;
- `auto_compaction` and `summary_budget` are persisted settings but are not yet
  consumed by a summarizer;
- the existing manual `/compact` path still loads the full history for summary
  generation (normal context reads now use the indexed range);
- no new compaction/auxiliary diagnostics or token-usage counters;
- no live long-dialog OpenCode Go test, so input-token reduction and context
  latency are not measured.

## Verification

- `idf.py build` passes; application partition flashed.
- Frontend typecheck/build passes.
- Boot passes.
- Context defaults are readable: `auto_compaction=true`,
  `context_target_tokens=16384`, `recent_messages=12`, `summary_budget=1024`.
- Existing user memory was not modified.

Firmware 3 340 704 B; frontend 215 433 B gzip.

## 2.2 completion hotfix

- Recent history now keeps the full post-summary range when its raw data is at
  most 48 KiB, rather than dropping it solely because `recent_messages` was
  reached.
- When the byte budget is exceeded, selection counts visible user/assistant
  messages, starts at a user boundary, and inserts an explicit
  `[Older conversation omitted ...]` note if a gap is not covered by summary.
- The helper holds `history_lock` across index validation and file reads, so a
  consistent data/index snapshot is used; no file I/O occurs while the index is
  being appended.
- `auto_compaction=false` continues to avoid any automatic compaction launch;
  physical byte/HTTP limits still apply.
- Memory mode and the recent message count are applied at boot. Profile,
  identity, and soul editors use the existing file API. Long-term memory is
  read-only in this view. A file write does not require a restart.

Still not implemented at that revision: the true Context Budget Manager, automatic/incremental
LLM summarization (`session_summary:<session>`), and summary diagnostics. These
are not claimed as complete.


## 2.2 context-safety integration

The candidate `0fbbce5` was prepared on `0bab0bc4` and then integrated into
`main` after `aeb3ca2`, preserving the later Vision, Web UI and memory lifetime
fixes. It does not change UI settings, NVS, partitions, stored history formats
or existing user data.

- The history selector uses the post-summary raw-record range, not the total
  file size; it enforces a 48 KiB history JSON ceiling and rejects an oversized
  newest turn instead of splitting it. Boundaries are a user record following
  a final assistant record (or the beginning of history). Invalid legacy
  summary boundaries are rejected. The existing omission note is retained.
- All public store/update/forget transactions take the existing recursive
  write lock; revision changes also invalidate in-flight extraction after a
  partially failed transaction. Recall/list use the same lock for their
  snapshots. Request manual-write state is protected by this lock.
- Persistence distinguishes completed failure traces from successful turns.
  Incomplete/cancelled turns do not enqueue automatic extraction.
- Host fixtures: compile from components/claw_modules/claw_memory with
  `cc -std=c11 -Wall -Wextra -Werror -pedantic -fsanitize=address,undefined -Isrc test_host/test_history_window.c -o /tmp/test_history_window && /tmp/test_history_window`.
  Ten assertions passed in the host environment. The existing session-history
  suite additionally checks the integrated selector, notices, I/O and allocation
  failures: 39 production functions, 117 allocation-failure positions and 400
  assertions of byte-identical history files.
- The context persistence regression exercises successful versus completed
  turns through the actual core helpers and memory callback. Its host locks and
  disk/extraction boundaries do not substitute for FreeRTOS device testing.

Outstanding: aggregate Context Budget Manager, activation of the currently
unused context target/summary budget settings, automatic/incremental LLM
summarization, revisioned summary coverage following physical compaction,
strict auxiliary request admission, and end-to-end hardware/OpenCode Go
verification. The integrated N16R8 firmware builds with ESP-IDF 5.5.3. No board
was flashed and no live provider call was made for this integration. See the
[branch consolidation follow-up](2026-12-09-preflash-review.md#branch-consolidation-follow-up)
for the final build comparison and checks.
