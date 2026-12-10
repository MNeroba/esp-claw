# Incremental session summaries (Memory 2.2)

Smart memory can now summarize old complete turns using the already configured
provider/model and existing auxiliary worker. No separate task, key or model.
The automatic path needs Smart mode and auto_compaction; it only starts after
a successful persisted interactive turn, near 75% of the bounded history window,
with a global minimum 60-second interval between automatic LLM attempts.
A new interactive request requests cancellation of auxiliary work; this is
best-effort priority, not a hard real-time guarantee. The shared LLM reservation
is acquired without waiting for an active request. Additional summary requests
can consume provider quota.

The existing summary_budget setting limits the output to 128–1024 tokens.
Each attempt processes up to 24 KiB of new complete raw turns (serialized delta
at most 28 KiB), including the previous verified summary. Backend conversion
may omit incompatible tool records. The returned summary must be nonempty,
valid UTF-8, no more than 2048 bytes, complete and without tool calls. The
semantic quality of an LLM summary is not mathematically guaranteed.

## Verified window and the 512 KiB ceiling

Two checkpoint files per session (`.log.sum0`/`.log.sum1`) contain revision,
`covered` (a complete-turn boundary: every indexed record before it is
summarized), `base` (the first record of the re-verified raw window), the
SHA-256 of that window's raw bytes plus offset/length/type/backend index
fields, the cumulative summary and a SHA-256 of the checkpoint contents. The
current layout is CSM3; CSM2 slots from earlier firmware load with `base=0`.
The history mutex is released for the network operation. Only the inactive
slot is written and flushed. A truncated/corrupt latest checkpoint falls back
to the older valid one; when neither is valid the context uses raw history.
Legacy unverified `.compact.json` skip markers are no longer trusted. Explicit
clear removes both slots and the legacy marker. `/compact` requires the
initialized Smart memory runtime, and returns an error when that runtime is
unavailable. Session deletion removes checkpoint slots. Raw history is never
removed by the summarization operation itself.

One checkpoint verification re-reads at most **512 KiB** of raw history
(`CLAW_CHECKPOINT_MAX_WINDOW_BYTES`). A normal checkpoint has `base=0` and
therefore verifies the whole summarized prefix, exactly as before. Selection
also admits at most 24 KiB of new raw bytes per request, so the previous
implementation could select a cut whose cumulative prefix crossed 512 KiB and
then fail before inference even though valid complete turns existed. The plan
API (`claw_checkpoint_plan`) now accounts for the window ceiling:

- `ADVANCE`: the next complete turns fit both the 24 KiB delta and the
  remaining window. `base` does not change.
- `REBASE`: the window has no room for another complete turn, but retained
  history can still be summarized. `base` moves forward to a recent
  complete-turn boundary that keeps at most half the ceiling (256 KiB)
  verified, and the same request then advances `covered`. The cumulative
  summary text is preserved, so context coverage does not shrink; only the
  raw bytes re-read on later loads move forward. This repeats indefinitely,
  so summary progress no longer stalls on long history.
- `NONE`: no eligible complete turn (fewer than the retained visible
  messages). This is the normal "nothing new to summarize" outcome.
- `BOUNDED`: a complete turn exists but one request cannot carry it, for
  example a single raw record larger than 24 KiB. The summary call logs an
  explicit bounded status, returns `ESP_ERR_INVALID_SIZE`, and writes
  nothing. The prior checkpoint and all raw history remain usable; automatic
  attempts fail before inference, so they consume no LLM tokens and only
  repeat when the worker runs again after a later turn, and `/compact`
  reports the failure. The oversized record is a documented residual, not
  silently truncated or deleted.
- `INVALID`: a malformed position or an already-oversized window. No write.

No path deletes raw history. Physical history compaction is unchanged and may
invalidate a summary (offsets/bytes covered by the window change, so the
window hash fails and the stale slot is ignored); FATFS power-failure
atomicity is not claimed.

Reachability: physical compaction normally keeps a session pair at or below
150 KiB (`CLAW_MEMORY_SESSION_SIZE_LIMIT`), far under the 512 KiB window, and
an over-limit pair that cannot be reduced is marked blocked and accepts no
further appends. The ceiling therefore becomes reachable only when one large
turn (for example a tool result kept by the latest completed tool turn) or
repeated compaction I/O/validation failures leave the active pair above
512 KiB. The rebase path keeps summary advancement working in that state; the
remaining hard stop is a single complete turn that cannot fit one 24 KiB
request, which reports the explicit bounded status.

## Verification scope and read bound

`load` verifies both alternating slots (the newest verified revision wins)
because a shared raw-history read failure must keep failing closed. Each slot
window is bounded, so the worst case is two windows plus two small slot files.
The window hash and the serialized delta are bounded too; the history mutex is
released for inference and re-acquired only for the recheck and the inactive
slot write. The 512 KiB ceiling is deliberately not raised. On the host
fixture at the exact ceiling, `load` read 1,024,191 bytes (two slots, bound
1,056,768) and a rebased `hash_range` read 266,240 bytes; repeated advancement
across 1.56x the ceiling stayed at or below 524,288 bytes per window and
1,032,378 bytes for `load`. Device flash latency for those reads is not
measured.

For normal, compacted history (<=150 KiB) `base` stays 0 and every load still
verifies the whole summarized prefix. For histories above the ceiling the
window alone is re-read: supported mutations are append-only writes and
physical compaction, and both change the window bytes/offsets whenever they
change the summarized prefix, so they invalidate the checkpoint. An external
in-place rewrite confined to bytes *before* a rebased window is outside this
bounded verification scope; it is not produced by a supported history writer
and is recorded as a residual rather than hidden.

The history provider uses at most min(48 KiB, 2 × configured context target)
for targets from 4096 tokens; disabled budget retains the 48 KiB ceiling.
It chooses complete turns and retains the latest turn rather than silently
truncating a tool sequence. When older history cannot fit, an explicit
omission notice is inserted. A summary that crowds out the latest turn is
discarded from the current context. The separate estimated total context
guard still checks the final request. This is not exact provider tokenization.

Settings are exposed in Memory in both languages and read at boot.
Existing configurations with auto_compaction=true will enable automatic
summaries in Smart mode. Disable that setting if no extra requests are desired.

## Validation

Run `python3 tools/tests/history_checkpoint/run_tests.py` on a host with
a C compiler and OpenSSL development headers. The production checkpoint module
and actual history-window header run under ASan/UBSan using an OpenSSL SHA-256
adapter and a test-only read-volume probe. The suite covers complete-turn
selection, UTF-8, incremental generations, verified prefixes below, at and
above the 512 KiB ceiling, repeated advancement with rebasing, the explicit
bounded outcome for an oversized turn, CSM2 compatibility, torn/corrupt slot
fallback, changed raw history/index, clear, slot-local fault isolation,
shared-history fail-closed, and a generation-style data path. The runner
prints the measured read bytes. See `tools/tests/history_checkpoint/README.md`.
The complete worker, SDK integration, timing on hardware and live summary
quality have not been verified. Standard pnpm typecheck/build and ESP-IDF build
are required before flashing. The embedded gzip was unchanged by the checkpoint
code package; the later UI bundle regeneration includes the Memory settings.
