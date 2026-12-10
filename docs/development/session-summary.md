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

Two checkpoint files per session (.log.sum0 and .log.sum1) contain revision,
covered raw-record count, SHA-256 of raw prefix plus index fields, summary,
and SHA-256 of the checkpoint contents. The history mutex is released for
the network operation. Before publication the prefix, checkpoint identity,
and in-memory revision are rechecked. Only the inactive slot is written and
flushed. A truncated/corrupt latest checkpoint falls back to the older valid
one; when neither is valid the context uses raw history. Legacy unverified
.compact.json skip markers are no longer trusted. Explicit clear removes both
slots and the legacy marker. /compact now requires the initialized Smart
memory runtime, and returns an error when that runtime is unavailable.
Session deletion removes checkpoint slots. Physical history compaction is
unchanged and may invalidate a summary; FATFS power-failure atomicity is not
claimed. Raw history is never removed by the summarization operation itself.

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
and actual history-window header passed ASan/UBSan tests using an OpenSSL SHA-256
adapter, real temporary files, complete-turn boundaries, UTF-8 validation,
incremental generations, truncated/corrupt slots, changed raw history/index,
and clear. LeakSanitizer disabled in the restricted host environment.
The complete worker, SDK integration, timing on hardware, live summary quality
and frontend build have not been verified. Standard pnpm typecheck/build and
ESP-IDF build are required before flashing. The embedded gzip is unchanged.
