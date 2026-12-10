# Repository audit — 2026-12-10

Baseline: `bd4e222264ee62a60e0f9d4d9a839b7e0f8c20f9` (ESP32-S3 N16R8).
Status: incremental audit, not a release sign-off. This commit covers Memory 2.2 checkpoint mechanics and selected worker call sites only. Other subsystems and TODO reconciliation remain pending.

## Memory 2.2 — IMPLEMENTED / PARTIAL validation

Reviewed production checkpoint code, history-window header, session worker call sites, configuration assignment, checkpoint test source and existing session-summary documentation at the baseline.

- SHA-256 covers raw bytes and offset/length/type/backend index fields. Checkpoint contents have a separate digest. This establishes integrity, not semantic accuracy or authentication.
- Alternating slots preserve the active slot during normal writes; flush and fsync are checked. Corrupt/truncated slots with successful underlying I/O are covered by existing test source. FATFS power-failure atomicity remains unproven.
- The worker releases the history lock before inference and rechecks revision, checkpoint identity, raw coverage and cancellation before publication (claw_memory_session.c:2674–2707, 2743–2759). No raw history deletion is performed by checkpoint save.
- History window selection preserves turn boundaries and refuses to truncate an oversized newest turn (claw_memory_history_window.h:27–69). End-to-end error delivery remains unverified.
- Configuration assignments exist for summary budget and auto-compaction (claw_memory.c:335–337); full Smart/Manual/Off and UI persistence behavior has not been independently traced.

### MEM-01 — cumulative checkpoint hashing ceiling

P2, severity 5/10; Memory. Confirmed local algorithm limitation; device reachability depends on history retention and physical compaction.

Source: components/claw_modules/claw_memory/src/claw_history_checkpoint.c:14, 74–104; claw_memory_session.c:2696–2698.

The delta selection is capped at 24 KiB but hashing is cumulative and rejects any covered prefix exceeding 512 KiB. Selection does not account for that ceiling. If retained history permits a sufficiently long prefix, an incremental summary attempt fails before inference even with valid complete turns. A prior valid checkpoint can remain usable, but summary progress stalls until history changes. Raw history is not deleted by this failure.

Acceptance: exercise valid indexed prefixes below, at and above 512 KiB and repeated incremental advancement; determine actual reachable limits under physical compaction; define explicit bounded behavior and recovery without deleting raw history. Avoid simply removing the bound before measuring lock hold time. Depends on retention/compaction review. Resource impact of a fix is not yet measured; increasing the cap would increase worst-case flash reads and lock latency.

### MEM-02 — slot I/O error prevents use of other valid slot

P2, severity 5/10; Memory. Confirmed control-flow limitation, not a claim of data loss.

Source: components/claw_modules/claw_memory/src/claw_history_checkpoint.c:130–179; claw_memory_session.c:2681–2683, 2823–2824.

A non-ENOENT open failure, read/close I/O error or hash-read failure returns -1. The loader aborts iteration on any negative result and clears the output, including an independently verified candidate already loaded. Thus a slot-local I/O error differs from checksum corruption and prevents fallback. Reproduce with fault injection on one slot while the other contains a valid checkpoint. Consequence: summary unavailable; automatic advancement may fail. Shared raw-history I/O errors must still fail closed.

Acceptance: distinguish slot-local and shared-history errors, test both slot orders and both-slot failure, preserve raw history and avoid overwriting an inaccessible slot without explicit policy. No new task or persistent allocation required by the proposed classification; exact code-size impact unmeasured.

## Validation status

Existing test source covers turn boundaries, UTF-8, alternating generations, corrupt and truncated slot fallback, history/index mutation and clear. Prior author reports isolated ASan/UBSan success in session-summary.md; this is historical evidence, not an independent run. No host tests, Python suite, UI typecheck/build, browser tests, docs build or ESP-IDF build were executed in this audit environment. GitHub API source access is available but a local validated checkout/toolchain was not established. No device was flashed.

Next: inspect full Agent Core and memory concurrency/retention paths, then Storage, Backup, Automation, RGB, MCP, Web UI and security. Complete the original TODO status reconciliation and release-blocker assessment only after these reviews. No overall score or repository-wide issue count is assigned yet.
