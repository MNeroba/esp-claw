# Repository audit — 2026-12-10

Baseline: `bd4e222264ee62a60e0f9d4d9a839b7e0f8c20f9` (ESP32-S3 N16R8).
Status: incremental audit, not a release sign-off. Reviewed Memory 2.2 checkpoint mechanics, Agent Core request/response and retry paths, and Storage Lifecycle entry points. Remaining subsystem reviews and TODO reconciliation are pending.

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

## Storage Lifecycle — PARTIAL

Reviewed HTTP Files API and Web Chat send path, local image validation/preparation, Telegram attachment download and photo journal handoff, generic file capabilities, Lua storage, session append/compaction, and selected DATA writers. Existing attachment-lifecycle documentation explicitly defers durable ownership, TTL and safe cleanup; their absence is not a regression of the recently implemented photo cleanup. No file was deleted, modified or restored on a device by this audit.

### STO-01 — destructive file replacement and unchecked durability

P0, severity 9/10; confirmed destructive error paths in source. No device incident is claimed.

Sources:
- `application/edge_agent/components/http_server/http_server_files_api.c:360–442`
- `components/claw_capabilities/cap_files/src/cap_files.c:369–425, 510–577, 737–766`
- `components/lua_modules/lua_module_storage/src/lua_module_storage.c:189–209`
- `components/claw_capabilities/cap_im_platform/src/cap_im_attachment.c:437–468`

HTTP upload reserves its scratch buffer before opening the destination, correctly preventing the earlier pre-open OOM failure. However, an existing file is then opened with wb. If receiving or writing a later chunk fails, or fclose fails, the handler unlinks the destination; the previous contents have already been truncated. This is a deterministic original-file loss path given an existing writable destination and an interrupted overwrite.

The capability copy/write and Lua write paths also truncate the destination before confirming the replacement and ignore fclose errors on success paths. The attachment buffer writer similarly ignores fclose. In capability move, any rename error triggers copy+delete, not just a confirmed cross-volume limitation. Because the copy helper ignores destination close errors, the move may delete the source even if the destination failed to flush. Its rollback on failed source unlink removes the new destination; it cannot restore a previous destination already overwritten.

Acceptance: overwrite an existing disposable file and inject a receive disconnect, short write, ENOSPC, close/sync failure, rename failure and interruption at each commit step. Before publication the old bytes must remain intact; after restart there must be a verified old or new version, not a silently empty file. Copy/move must not remove the source until the destination is verified and committed. Treat existence/overwrite conflicts explicitly. Use bounded streaming scratch space, exclusive staging and recoverable publication on the actual FATFS implementation; never assume rename-over-existing or fsync alone proves power-loss atomicity. Depends on STO-03 path ownership and common mutation policy. Extra Flash storage is temporary space for the staged replacement plus filesystem overhead; Flash code/RAM and write amplification require measurement on N16R8.

### STO-02 — history data/index can diverge during physical compaction

P0, severity 9/10; confirmed in-place destructive algorithm and missing multi-file recovery, conditional on I/O failure or power interruption. Already acknowledged in the existing TODO; this audit identifies the actual write sequence.

Source: `components/claw_modules/claw_memory/src/claw_memory_session.c:1066–1102, 1523–1565, 1617–1638, 1812–2035, 2069–2150`; `claw_memory_internal.h:29`.

The normal history mutex and preflight checks protect cooperating callers and avoid mid-compaction allocation failure. Physical compaction nevertheless rewrites the log in place and updates its index separately before flushing and truncating each file. If interrupted after a moved record overwrites earlier bytes or before the two truncations complete, there is no old generation to roll back to in this function. Bounds validation can detect some mismatches but cannot reconstruct overwritten originals or prove that every still-in-bounds index entry refers to its original record. The append path likewise writes raw data before the index; a partial append can leave unindexed bytes, and validation allows gaps. Preserve existing fail-closed behavior; do not treat unindexed bytes as disposable without recovery policy.

Acceptance: inject I/O failures and simulated resets at raw append, index append, each moved-record/index write, flush, truncate and generation switch. On restart select a coherent verified generation or report recoverable corruption without silently recreating/discarding the history. Check summary checkpoint validity against the recovered generation and test out-of-space behavior. Use a staged generation/commit marker or another demonstrated bounded recovery algorithm; do not automatically format DATA. Depends on safe replacement primitives (STO-01), backup capacity policy and maintenance coordination. A staged approach temporarily needs room for the compacted data/index and metadata; actual FATFS cluster usage and additional writes must be measured. No new permanent worker assumed.

### STO-03 — attachment references are paths rather than protected file identities

P1, severity 8/10; confirmed lack of reference protection at reviewed ingress/mutation boundaries.

Sources:
- `application/edge_agent/components/http_server/http_server_webim_sessions.c:298–365`
- `components/claw_modules/claw_core/src/llm/media/claw_media_pipeline.c:222–335`
- `application/edge_agent/components/http_server/http_server_files_api.c:403–437, 444–528`
- `application/edge_agent/components/http_server/http_server_utils.c:153–163`
- `components/claw_capabilities/cap_files/src/cap_files.c:34–40, 171–215, 555–625, 737–766`
- `components/lua_modules/lua_module_storage/src/lua_module_storage.c:189–209, 310–430`
- `components/claw_capabilities/cap_im_platform/src/cap_im_tg.c:1065–1095, 1255–1299`

Web Chat validates local image size and signature, serializes paths, queues the request and caches accepted receipts. Later media preparation reopens a path; it checks current size and signature but does not bind the bytes to the version originally accepted. Between acceptance and consumption, an authorized file writer can delete or replace the attachment. A valid replacement image can be processed instead of the original. Receipt deduplication before validation is intentional and prevents rerunning a cached accepted message, but is not a durable ownership record or a pin on the file. The generic HTTP recursive deletion and file/Lua mutations shown above have no common reference check. HTTP path resolution accepts the DATA root path itself; the recursive-delete handler has no explicit root/managed-directory exclusion. This is an authorized destructive operation gap, not an unauthenticated access claim.

Telegram's ordinary-photo path is more conservative: exclusive download creation, removal of partial downloads, a bounded journal and successful text-event handoff before deleting the newly consumed photo. Documents and unsuccessful analysis are retained. The successful text handoff is not a general lifecycle contract for other consumers or a proof of durable history persistence. Do not remove the existing narrowly scoped cleanup safeguard.

Acceptance: while an image is queued or active, attempt replacement/removal from Files API, file capability and Lua; the exact accepted content must remain available, or mutation must return a clear conflict. Cover multiple rounds, Retry/Continue, reboot, expired receipts, history references, Telegram photo/document/reply flows, same-path replacement, nested recursive deletion and protected DATA roots. Include explicit user save (promote to permanent), cleanup preview with revalidation, TTL only for positively owned temporary objects, and conservative behavior for missing/corrupt metadata. Old unknown files must not become deletion candidates by name, age or directory.

Design: maintain a bounded, versioned durable attachment identity/ownership manifest and transient pins for queued/active consumers; coordinate pin acquisition with mutation authorization. Use a generation or content verification at read time. On boot reconcile manifest, file state, history references and interrupted operations; an unknown owner or ambiguous state means retain. Keep cleanup on an existing maintenance trigger only after ownership and recovery are proven. Resource costs scale with live references and manifest records; use bounded entries and streaming checks, measure on-device and avoid copying entire images into persistent RAM merely to pin them.

### STO-04 — router rule replacement fallback removes the original before publication

P1, severity 7/10; confirmed destructive fallback, dependent on FAT rename behavior and a subsequent failure.

Source: `components/claw_modules/claw_event_router/src/claw_event_router.c:1092–1155`.

The writer creates a temporary file, verifies content, flushes and syncs it. On rename returning EEXIST or ENOTEMPTY it removes the current rules and attempts a second rename. If the second rename fails, cleanup removes the temporary file too. An interruption between removal and publication also leaves no live rules. Factory recovery can restore default rules, not necessarily the user's customized rules. The safe temporary-write preflight is valuable and should be retained; the final replacement protocol is the defect.

Acceptance: force EEXIST, then fail the second rename or restart between the two operations; recover the exact prior rules or the verified replacement without silently replacing user rules with defaults. Use the same recoverable publication primitive as STO-01. Verify route reload and rollback on a disposable rules fixture. Temporary extra space is bounded by the rules payload and metadata; exact resource impact unmeasured.

### DATA writer/consumer map — reviewed entry points

| Subsystem | Data and observed mutation/read boundary | Required coordination |
| --- | --- | --- |
| HTTP Files | Upload, delete, mkdir, download/list; files_api.c:291–606 | Common ownership/mutation gate, protected roots, snapshot readers |
| Web Chat / Agent Core | Inbox files, path metadata and cached receipts; webim_sessions.c:298–365; media pipeline:222–335 | Pin exact accepted file generation before enqueue, release at defined terminal boundary |
| Telegram | Attachment downloads and saved files; cap_im_attachment.c:358–468; cap_im_tg.c:811–879, 1048–1299 | Preserve existing journal behavior, separate temporary photos and permanent documents, reconcile on boot |
| Memory/session | Logs, indexes, checkpoints, session deletion and long-term records/index/digest; claw_memory_session.c:1523–2205, 2650–2835; claw_memory_storage.c:135, 478, 605, 805 | Coherent generations, history lock plus cross-subsystem mutation exclusion |
| Session catalog | catalog.json temporary replacement under catalog lock; claw_session_catalog.c:37–66 | Coordinate snapshot, deletion and reload |
| Agent file tools / Lua | Generic DATA file write/copy/move/delete; cap_files.c:369–766; lua_module_storage.c:189–430 | Route through mutation gate or deny unmanaged access to protected roots; audit other Lua I/O entry points |
| Legacy Scheduler | Rule/file persistence helpers; cap_scheduler_store.c:349–454 | Include sync/backup helpers and all scheduler writes in maintenance protocol; do not infer direct live overwrite from helper alone |
| Automations | Definitions/instructions, executions, draft claims and recovery; claw_automation_store.c:67–114, 151–182, 846–860, 1894–1918 | Existing temp/bak recovery is a useful starting point, not a multi-file snapshot guarantee |
| Event Router | Rule write/reload and recovery; claw_event_router.c:1092–1155 | Recoverable commit and runtime reload |
| Skills / Apps | Skill activation metadata and removal; claw_skill.c:1276–1355, 1554; app_registry.c:411, 592 | Coordinate all DATA changes; preserve SYSTEM read-only |
 
Logical roots are defined by app_storage_paths.h:21–36 and claw_paths, not hardcoded mount names. This is a reviewed entry-point inventory, not proof that all VFS writers are gated: remaining direct libc/Lua io, startup recovery, package installation and diagnostic writers must be enumerated before implementing maintenance mode. The Backup/Restore review will extend this inventory.

### Memory retention cross-check

The ordinary physical history threshold is 150 KiB (claw_memory_internal.h:29), not 512 KiB. Compaction is triggered after a completed persisted turn (claw_memory_session.c:2145–2147), and an over-limit history that cannot be reduced is marked blocked (1850–1861). This materially limits normal reachability of MEM-01. Its 512 KiB algorithm ceiling remains a confirmed local limitation, but classify its device impact as conditional; test oversized/incomplete histories and compaction failure before treating it as a normal-use defect or removing the hashing bound.

### Validation and implementation order

STO-01 and STO-02 are proposed release blockers for a data-safety release; STO-03 must precede any automatic TTL/cleanup and STO-04 should use the common replacement primitive. No automatic cleanup should be enabled by this audit. First establish protected DATA mutation and fault-injectable recoverable single-file publication; then history generation recovery; then durable attachment ownership and cleanup; integrate router publication and all writer coordination. Reuse existing tasks. Require host failure-injection tests plus real FATFS/ESP-IDF validation, including disposable data, storage-full and controlled power interruption. The current audit is static; no host, browser, firmware build, flash or power-interruption tests were run. No measured Flash/RAM/PSRAM delta is available.

## Validation status

Existing test source covers turn boundaries, UTF-8, alternating generations, corrupt and truncated slot fallback, history/index mutation and clear. Prior author reports isolated ASan/UBSan success in session-summary.md; this is historical evidence, not an independent run. No host tests, Python suite, UI typecheck/build, browser tests, docs build or ESP-IDF build were executed in this audit environment. GitHub API source access is available but a local validated checkout/toolchain was not established. No device was flashed.

Next: Backup & Restore, then Automation, RGB, MCP, Web UI and security. Complete the remaining writer inventory, backend/concurrency inspection and physical validation. Complete the original TODO status reconciliation and release-blocker assessment only after these reviews. No overall score or repository-wide issue count is assigned yet.
