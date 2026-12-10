# Repository audit — 2026-12-10

Baseline: `bd4e222264ee62a60e0f9d4d9a839b7e0f8c20f9` (ESP32-S3 N16R8).
Status: incremental audit, not a release sign-off. Reviewed Memory 2.2 checkpoint mechanics and Agent Core request/response, cancellation and retry paths. Backend, storage and remaining subsystem reviews and TODO reconciliation remain pending.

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

## Agent Core — request lifecycle, cancellation and retry

Reviewed the production agent loop, request/inbox and response queues, cancellation control, tool-result construction, capability dispatch, LLM runtime reservation, credential refresh path, automation run/retry path and existing interrupt/lifetime test sources. Source line references are relative to the audit baseline; no production code changed.

### CORE-01 — cancellation does not stop subsequent tools in the same round

P1, severity 8/10; confirmed missing cancellation gate in the dispatch path.

Source: `components/claw_modules/claw_core/src/claw_core_control.c:85–129`, `claw_core_agent_loop.c:512–565, 617–678`, `claw_core_context.c:244–351`, `components/claw_modules/claw_cap/src/claw_cap.c:463–519`.

Cancel sets the in-flight abort flag, and the LLM transport observes it. However, the tool execution loop calls the capability for every returned tool without testing that flag before each dispatch. Cancellation after the LLM response or during the first capability therefore does not prevent subsequent capabilities in that batch from being invoked. Individual capability implementations may have additional protections; these do not constitute a core-wide guarantee. This matters for non-idempotent tools and physical/device actions. A running synchronous capability cannot necessarily be interrupted safely.

Acceptance: with a deterministic two-tool backend, cancel while tool 1 is blocked, release it and verify tool 2 never executes; also cancel between LLM completion and tool 1. Distinguish cancellation from inbox append (which should retain its documented behavior). Preserve valid assistant/tool history for calls already dispatched; report any uncertain outcome. Avoid adding a separate permanent task.

### CORE-02 — automation retries can replay side effects

P1, severity 8/10; confirmed unsafe retry eligibility, conditional duplicate-effect outcome.

Source: `components/claw_capabilities/cap_scheduler/src/claw_automation.c:659–835, 1065–1151`; `components/claw_modules/claw_core/src/claw_core_agent_loop.c:649–705`.

An agent automation retry submits a fresh root message with the same instruction. The outer loop treats a timeout or error containing "timeout"/"transport" as transient and checks retry count and cancellation, but does not require that no capability has been dispatched. In particular, if a tool succeeds and the following LLM round encounters a transient transport error, a fresh agent run may call the same tool again. Accumulated tool/iteration/token limits reduce remaining budget but are not an idempotency guarantee. The previous successful-result baseline is also not a durable per-tool replay ledger.

Acceptance: inject a transport failure after a successful side-effecting tool; with retries enabled, prove that the effect cannot be repeated without explicit authorization or a verified idempotency key. For failures before the first tool, preserve bounded retries. Distinguish confirmed completion, failure before dispatch and uncertain outcome. Also test cancellation/drain timeout before starting any replacement run. Prefer fail-closed eligibility before introducing a persistent operation journal.

### CORE-03 — successful side effects can outlive failed result construction/persistence

P1, severity 7/10; confirmed post-dispatch failure paths.

Source: `components/claw_modules/claw_core/src/claw_core_context.c:270–351`; `claw_core_agent_loop.c:675–704, 715–733, 775–794`.

Capability execution precedes creation, duplication and serialization of the result messages. Allocation failures after dispatch can return a run error even when the external action completed. In addition, the return values of the cJSON field-insertion and array-insertion calls are not checked, and tool-round persistence failure is logged without invalidating the agent-loop context_persisted flag. The final completion observer can consequently see context_persisted=true even though a tool round failed to persist. A later request or manual retry may lack reliable evidence of the prior action. This is not proof of actual data loss on a particular device.

Acceptance: fault-inject every cJSON allocation/insertion after dispatch and fail the tool-round persistence callback. Assert no malformed tool messages are sent in the next LLM round, no successful persistence flag is published for an incomplete history, and side-effect status is never silently downgraded to "not executed". Preserve enough bounded outcome metadata to support CORE-02. Do not retry a non-idempotent capability to recover a missing result.

### CORE-04 — response retrieval can exceed timeout and silently drop an unrelated response

P2, severity 6/10; confirmed API/control-flow limitations, concurrent impact conditional on multiple receivers.

Source: `components/claw_modules/claw_core/src/claw_core_messages.c:326–364, 407–463`.

receive_for holds response_lock across the blocking queue receive loop and only starts its timeout clock after acquiring that mutex with portMAX_DELAY. A second receiver can wait beyond its requested timeout; if the first waits indefinitely for a missing ID, the second may be blocked even when its response is in the pending list. When enqueue_pending_response fails under memory pressure, the unrelated response is explicitly freed. There is also no zero-time queue poll after a pending-list miss because elapsed >= timeout_ticks immediately returns TIMEOUT. The worker's response push uses portMAX_DELAY; absence of a consumer can therefore block future runs if the response queue fills.

Acceptance: exercise two concurrent receivers, an absent ID, zero-time polling, a saturated queue and pending-node allocation failure. Bound the total receive deadline including lock acquisition; route results by request ID without losing an unrelated result silently. Preserve ownership rules and bounded memory. Check actual production caller concurrency before choosing a queue/dispatcher redesign.

### CORE-05 — incomplete model output can be classified as automation success

P2, severity 6/10; confirmed status propagation gap.

Source: `components/claw_modules/claw_core/src/claw_core_agent_loop.c:512–565, 708–733`; `components/claw_capabilities/cap_scheduler/src/claw_automation.c:805–818`.

The loop correctly refuses to execute partial tool calls and avoids persisting their raw assistant message. However, incomplete responses containing text take the success path (err=ESP_OK, response status OK), while the automation caller maps OK plus text to SUCCESS without distinguishing partial from complete output. A truncated answer can therefore be accepted as a completed automation. Partial text may remain useful in interactive chat, but automation completion requires a different contract.

Acceptance: simulate a truncated text response and a truncated tool response; verify useful interactive partial text remains available with a clear status, while an automation does not report successful completion or update its success baseline on incomplete output. Confirm behavior for cancellation and completed no-tool responses.

### Reviewed safeguards and remaining validation

- Tool-call batches are checked before dispatch; malformed/truncated responses are rejected or handled as partial text. Validation currently uses cJSON_Parse and checks name/argument presence; strict full-input/object/schema validation and duplicate tool-call identity should be tested separately before claiming a complete contract.
- The LLM runtime wraps chat/media calls in a shared heavy-operation reservation, with bounded production acquisition and nonblocking diagnostic acquisition (claw_llm_runtime.c:719–754). This is a useful memory-pressure safeguard, not proof of cancellation latency, fairness or race freedom.
- The endpoint path retries credential rejection at most once using the same request budget (claw_llm_http_transport.c:594–699). This transport-level retry is distinct from replay of an entire automation. Full redirect/reuse and backend-specific behavior still require inspection.
- Existing core interrupt test source covers inbox insertion during HTTP and tool processing; the host lifetime test documentation describes JSON ownership and transport regressions. Neither suite was executed in this audit environment.
- Recommended order: CORE-01, CORE-02/CORE-03 together at the outcome-contract boundary, CORE-05, CORE-04. Each implementation should be independently committed and tested. CORE-01 through CORE-03 are proposed release blockers pending implementation and regression validation. No board resource impact measured; proposed changes should avoid a new permanent task or unbounded replay cache.

## Validation status

Existing test source covers turn boundaries, UTF-8, alternating generations, corrupt and truncated slot fallback, history/index mutation and clear. Prior author reports isolated ASan/UBSan success in session-summary.md; this is historical evidence, not an independent run. No host tests, Python suite, UI typecheck/build, browser tests, docs build or ESP-IDF build were executed in this audit environment. GitHub API source access is available but a local validated checkout/toolchain was not established. No device was flashed.

Next: inspect Storage Lifecycle (including memory retention/compaction), then Backup, Automation, RGB, MCP, Web UI and security. Complete remaining backend/concurrency inspection and physical validation. Complete the original TODO status reconciliation and release-blocker assessment only after these reviews. No overall score or repository-wide issue count is assigned yet.
