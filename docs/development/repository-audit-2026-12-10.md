# Repository audit — 2026-12-10

Baseline: `bd4e222264ee62a60e0f9d4d9a839b7e0f8c20f9` (ESP32-S3 N16R8).
Status: incremental audit, not a release sign-off. Reviewed Memory 2.2 checkpoint mechanics, Agent Core request/response and retry paths, Storage Lifecycle entry points, Backup & Restore, Automation Integration, RGB Status Indicator, MCP Management, Web UI / UX, Security source contracts, and Performance & Hardware source/resource contracts. A1–A4 source/host audit and prioritized TODO reconciliation complete in the available evidence scope; production fixes, integration validation, exhaustive writer coverage and release approval remain pending.

## Memory 2.2 — IMPLEMENTED / PARTIAL validation

Reviewed production checkpoint code, history-window header, session worker call sites, configuration assignment, checkpoint test source and existing session-summary documentation at the baseline.

- SHA-256 covers raw bytes and offset/length/type/backend index fields. Checkpoint contents have a separate digest. This establishes integrity, not semantic accuracy or authentication.
- Alternating slots preserve the active slot during normal writes; flush and fsync are checked. Corrupt/truncated slots with successful underlying I/O are covered by existing test source. FATFS power-failure atomicity remains unproven.
- The worker releases the history lock before inference and rechecks revision, checkpoint identity, raw coverage and cancellation before publication (claw_memory_session.c:2674–2707, 2743–2759). No raw history deletion is performed by checkpoint save.
- History window selection preserves turn boundaries and refuses to truncate an oversized newest turn (claw_memory_history_window.h:27–69). End-to-end error delivery remains unverified.
- Configuration assignments exist for summary budget and auto-compaction (claw_memory.c:335–337); full Smart/Manual/Off and UI persistence behavior has not been independently traced.

### MEM-01 — cumulative checkpoint hashing ceiling

P2, severity 5/10; Memory. Confirmed local algorithm limitation, independently reproduced at the hash boundary in A3; device reachability depends on history retention and physical compaction.

Source: components/claw_modules/claw_memory/src/claw_history_checkpoint.c:14, 74–104; claw_memory_session.c:2696–2698.

The delta selection is capped at 24 KiB but hashing is cumulative and rejects any covered prefix exceeding 512 KiB. Selection does not account for that ceiling. If retained history permits a sufficiently long prefix, an incremental summary attempt fails before inference even with valid complete turns. A prior valid checkpoint can remain usable, but summary progress stalls until history changes. Raw history is not deleted by this failure.

Acceptance: exercise valid indexed prefixes below, at and above 512 KiB and repeated incremental advancement; determine actual reachable limits under physical compaction; define explicit bounded behavior and recovery without deleting raw history. Avoid simply removing the bound before measuring lock hold time. Depends on retention/compaction review. Resource impact of a fix is not yet measured; increasing the cap would increase worst-case flash reads and lock latency.

### MEM-02 — slot I/O error prevents use of other valid slot

P2, severity 5/10; Memory. Confirmed control-flow limitation, independently reproduced in both slot orders in A3; not a claim of data loss.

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

## Backup & Restore — IMPLEMENTED offline / BLOCKED device restore

Reviewed both Python tools, their 33 existing unit tests, the documented backup/recovery workflow, firmware file listing/download and status contracts, frontend folder TAR export and the N16R8 partition profile. The offline implementation is materially useful and should be retained; it does not claim a live transactional restore.

### Verified existing implementation

- `tools/data_backup.py:43–103, 161–225, 231–350, 369–391`: strict path and collision checks, bounded tree/manifest size, explicit scope, double read with SHA-256, exact expected ZIP members, exclusive output creation and complete verification before local extraction. Archive integrity is not authenticity or application-level consistency.
- `tools/data_restore.py:36–142, 145–225, 228–250`: explicitly replaces selected top-level entries or all DATA, preserves other entries from a full current backup, reports adds/removals/replacements, binds preparation to the reviewed plan ID, verifies the materialized tree, and creates a completion record outside DATA. Inventory is read-only and authorizes no deletion.
- `http_server_status_api.c:530–542, 962–1012` exposes the mounted volume's usable total/free bytes, agent phase, queue and completed-run counters; the backup client uses compatible fields. The status snapshot is not a storage-writer fence.
- Both tools run on the host. No configuration API or NVS backup/restore is included. This is appropriate for the current stage. Credentials, device configuration and any raw Flash disaster-recovery backup must be treated separately.
- The backup manifest records schema, consistency label, scope and source boot ID, but no firmware or per-subsystem data-format compatibility contract. Whole-root merging is not a reference-integrity validator; `docs/development/data-backup.md` already acknowledges this limitation.

### BKP-01 — Web UI folder export silently produces incomplete or ambiguous archives

P1, severity 8/10; independently reproduced with production TypeScript functions and a mocked file API. This is a defect in the current folder-download feature, not in the host ZIP backup.

Source: `application/edge_agent/components/http_server/frontend_source/src/api/client.ts:6–10, 1069–1158`; `src/pages/FilesPage.tsx:491–529`.

The browser TAR builder silently caps collection at 50 files and three directory levels, omits empty directories, ignores the list response's invalid/inaccessible counts, and treats incomplete traversal as success. The TAR header copies at most 100 UTF-8 bytes of a relative name without long-name support or rejection. Different names may therefore map to one archive member name. The download uses the received byte length instead of comparing it with the collected file size. The page shows success when a Blob is returned.

Independent reproductions on Node.js 22.16.0 and Python 3.13.5 tarfile:
- 51 accessible files produce a valid TAR with 50 members and reported progress 50/50.
- A fixture with a shallow file, an empty directory, a deeper file and invalid_count=1 returns success; only the shallow file is present.
- Two 101-byte names with the same first 100 bytes become two members with identical names.
- A listed size of 9 and downloaded length of 1 produces a successful one-byte member.

The tested TypeScript excerpt (client.ts:1069–1158) matches the GitHub text fingerprint (3079 characters, FNV-1a 4124307425). The original production functions were executed using Node type stripping, with injected listing/download fixtures; Python parsed the actual generated TARs. No browser/device validation is claimed.

Acceptance: never report complete export when a limit, list failure, invalid entry or size mismatch prevents it. Preserve all supported paths and empty directories, use an appropriate TAR long-name format or fail before download, percent-encode path segments for actual HTTP retrieval, and verify pagination completeness. Add explicit partial-export semantics only if separately requested. Add tests for 51+ files, depth >3, non-ASCII and long colliding names, empty directories, mismatched sizes, damaged entries and interrupted transfer. Do not market the folder TAR as a verified DATA backup. Prefer client-side packaging to avoid extra firmware allocation; measure browser memory for large folders. Firmware RAM/Flash impact of client changes is not measured; embedded bundle size still requires a normal frontend build.

### BKP-02 — directory iterator failure is not distinguishable from successful EOF

P1, severity 7/10; confirmed missing error-handling boundary in the firmware, with device manifestation conditional on actual FATFS/VFS error signaling.

Source: `application/edge_agent/components/http_server/http_server_files_api.c:114–208`; `tools/data_backup.py:174–225, 263–295`.

The listing loop terminates when readdir returns NULL and emits total/has_more from entries observed so far. It does not distinguish an iteration error from clean EOF (nor check closedir). invalid_count/inaccessible_count cover observed invalid paths and stat failures, not an interrupted enumeration. If FATFS/VFS reports a stable premature termination as NULL, every backup pass can receive the same apparently complete but partial listing; ZIP verification then cannot detect files absent from the manifest. The Python client's strict page checks are useful but depend on an honest backend completeness contract. Actual SDK errno behavior and damaged-media reachability remain unverified.

Acceptance: fault-inject directory enumeration failure after valid entries, including root and selected subtree, and verify the backend explicitly reports incomplete/error and the Python backup refuses publication. Check ESP-IDF FATFS VFS return/errno semantics rather than assuming POSIX behavior; fail closed if the interface cannot prove enumeration completeness. Preserve read-only diagnostic access for damaged DATA. No new task required; measure any code/heap delta.

### Existing release gates for live Backup & Restore (not additional counted defects)

**BKP-G1 — Consistent snapshot and Maintenance Mode.** The current tool documents its live-double-read limitation. Executing the exact checked-in backup function with a deterministic fake device whose two files change between reads produced a SHA-256-verified archive (A=0,B=1) even though the only live states were (0,0), (1,0) and (1,1). This demonstrates why a second pass and unchanged agent counters cannot prove a common snapshot. It is not a new regression in the documented host tool. Do not advertise atomic backup or permit live restore without a real writer barrier.

Implement a shared storage coordinator with a defined RUNNING → QUIESCING → MAINTENANCE → RECOVERING → RUNNING transition and explicit failure/locked state. First stop new Web/Telegram/automation/Lua ingress and schedule dispatch, then cooperatively drain existing operations and flush/close handles. Cancellation is not proof that a side effect completed; require terminal acknowledgements. Gate every DATA mutator, including direct libc/Lua io, attachment jobs, session/catalog/Memory, rules, scheduler/automation, skills/apps, startup recovery and diagnostics; extend the Storage Lifecycle inventory before implementation. Preserve read-only access for export and recovery diagnostics. On failure to quiesce, do not start a mutation. No independent permanent background task is required.

**BKP-G2 — Real capacity, staging and recovery.** The selected 16 MiB profile has a raw 3 MiB storage partition (partitions_16MB.csv:5–8; boards/community/esp32_s3_n16r8/sdkconfig.defaults.board:2–9). The usable FATFS volume is smaller. `capacity_estimate` accounts for rounded file clusters, directory entries and long-name overhead for the *final tree*, not the peak additional storage while retaining current data and rollback material; this is correctly documented as an offline estimate. The real allocation unit and root-directory constraints must be read from target geometry, not assumed from the 4096-byte default. A host calculation using the actual function gives 2,101,248 bytes for a single 2 MiB file and root allocation with 3,145,728 bytes nominal capacity at 4096-byte clusters: the final tree fits the estimate, but a second complete copy does not. This is an illustration, not a measured board capacity.

Preflight both the final tree and the maximum simultaneous allocations for verified staging, old generations/rollback, directory growth and recovery metadata. Establish a protected transaction record outside the replaced roots and validate its boot recovery semantics on the actual FATFS/ESP-IDF profile. Publish only verified files/generations; preserve the rollback source until commit and verification. If sufficient space cannot be proven, refuse an on-device transactional restore. An explicitly approved offline recovery procedure using an externally verified backup may be designed separately; do not silently format, erase, alter partitions or reset NVS. A raw Flash partition size or final-tree estimate is not permission to overwrite live DATA.

**BKP-G3 — Application compatibility and reload.** Extend the manifest with versioned firmware/data schemas and required capabilities, validate dependency groups (session catalog/log/index/checkpoints, referenced attachments, Memory, scheduler/router/automations, skills/apps), and plan migrations explicitly. Verify the current target generation and backup/plan identity again under the writer barrier immediately before commit. Bind the preview to the target, scope, source manifest and actual space requirement. On recovery or successful publication, reopen/reload the runtime components or perform a controlled restart with a recovery marker before normal writers start. Do not import NVS, bot tokens or provider credentials implicitly; preserve independent user authorization and provisioning for a different board.

Recommended order: fix STO-01/STO-02 and establish STO-03 cross-subsystem ownership/mutation coordination; address BKP-02 enumeration completeness and BKP-01 archive export; then implement and test the maintenance protocol, compatibility and capacity-aware device restore. Reuse the host archive/plan format rather than duplicate it blindly in firmware. Measure Flash, internal RAM, PSRAM, peak allocation, write amplification and recovery latency on N16R8. Archive generation should be streamed/bounded where practical; do not hold the entire DATA volume in device RAM.

### Independent validation — 2026-12-10

Direct git checkout was blocked by DNS resolution in the audit container. The four exact Python blobs were reconstructed locally from authenticated GitHub source responses and verified with git hash-object before execution:
- tools/data_backup.py: 639bacf8ea99b0823cddb69ca13207e7c22a2e8a
- tools/data_restore.py: 6415c210395153da6c5fb605f95ac51a664150ca
- tools/tests/test_data_backup.py: 811a79fbd225767366061000b95f5847698facfc
- tools/tests/test_data_restore.py: 005fca33998f77597ee52f4b3a3484ad75f78ae1

`python3 -m unittest discover -s tools/tests -p 'test_data_*.py' -v`: **33/33 PASS** (17 backup + 16 restore; Python 3.13.5, 7.554 s). Also executed the four focused TAR reproductions above and the independent double-read/capacity fixtures. These fixtures demonstrate limitations; they do not constitute a complete browser/firmware regression. No full pnpm/ESP-IDF build, documentation build, board flash, live restore or power-failure simulation was performed. No production code was changed.

## Automation Integration — IMPLEMENTED / PARTIAL validation

Reviewed Automation Manager CRUD, draft creation/claim/confirmation, persistent definition and execution store, scheduler bridge, asynchronous Event Router, Lua capability dispatch, Telegram/Web draft UI, delivery/baseline handling and skill registration. Existing queue reservation, owner comparison, random draft IDs, exclusive claims, revision checks and bounded history are valuable safeguards. They do not prove end-to-end durability or authorization. No live schedules or user Skills were changed.

### AUTO-01 — scheduler acknowledges publication, not accepted execution

P1, severity 8/10; confirmed asynchronous acknowledgement gap and volatile accepted queue.

Source: `components/claw_capabilities/cap_scheduler/src/cap_scheduler.c:419–552`; `components/claw_modules/claw_event_router/src/claw_event_router.c:2498–2554, 2557–2582, 2824–2845`; `components/claw_capabilities/cap_scheduler/src/claw_automation_cap.c:323–342`; `claw_automation.c:261–291, 1587–1678, 994–1063, 2343–2437`.

Scheduler increments run_count and marks a once entry COMPLETED after the event router accepts a cloned event into its RAM queue. This occurs before the router invokes automation_dispatch. Manager queue reservation can subsequently fail (capacity eight or same automation already queued/running); the router logs action errors and releases the event, without returning a durable acceptance outcome to Scheduler. A one-shot reminder can therefore be counted as fired and never executed. Accepted Run Now and scheduled jobs are also held only in RAM until the worker pops them. The initial running-record write is ignored on failure, so reboot recovery cannot report every accepted/interrupted occurrence. Misfire processing can store its seen marker after volatile enqueue but before durable execution acceptance. Existing active-run drain and duplicate reservation are useful but do not close this boundary.

Acceptance: saturate the manager queue, schedule a once reminder, inject router/dispatch errors and reboot at each handoff boundary. Every accepted occurrence must have a durable identity and observable terminal/uncertain state, not a silently lost success. Persist or explicitly reject acceptance before advancing the schedule; use the stable schedule ID plus planned occurrence time rather than transient queue order. Verify max_runs semantics, misfire skip/run_once, manual run and duplicate event handling. Do not automatically replay uncertain side effects (CORE-02/03). Depend on recoverable publication (STO-01) and storage budget policy. Bound the acceptance journal and reuse existing workers; measure flash writes and RAM/PSRAM peaks.

### AUTO-02 — definition and scheduler state can diverge after successful API actions

P1, severity 7/10; confirmed ignored errors and incomplete reconciliation coverage.

Source: `components/claw_capabilities/cap_scheduler/src/claw_automation.c:1385–1580, 2172–2322`; `claw_automation_schedule.c:289–321`; `cap_scheduler.c:934–1015, 1049–1102`.

Create/update use transaction journals; enable, pause and resume persist the definition/instruction without opening such a journal and discard scheduler operation errors. Sync itself ignores the result of the final pause/resume. The dirty flag triggers reconciliation of existing transaction files, not a complete scan of all definitions and scheduler entries, so marking it does not ensure repair of these unjournaled changes. Delete also discards scheduler-remove errors. Reproduce by forcing scheduler runtime-state save failure during resume: the manager can report success and persist enabled/unpaused while the scheduler stays paused. A failed remove can retain an orphan scheduler entry. Scheduled dispatch checks the current definition's enabled/paused state, which mitigates some unintended executions but does not restore missing runs or scheduler consistency.

Acceptance: inject errors at definition, instruction, schedule definition and runtime-state writes for create/update/enable/disable/pause/resume/delete. Verify an API success corresponds to consistent durable state, or an explicit recoverable pending transaction. Reconcile missing/orphan/mismatched managed entries at startup, preserve run/missed counters and keep legacy entries untouched. Compare paused runtime status as well as definitions. Include revision conflicts and interrupted rollback. Depends on STO-01 and AUTO-01. Prefer bounded journals and targeted reconciliation over a new permanent task; resource and timing impact unmeasured.

### AUTO-03 — automation authorization is not consistently enforced across capabilities and Lua

P1, severity 9/10; confirmed authorization gaps in the reviewed call paths. Actual exposure depends on enabled groups/modules and caller permissions; not an assertion of unauthenticated device access.

Source: `components/claw_capabilities/cap_scheduler/src/claw_automation.c:35–129`; `claw_automation_store.c:524–546`; `claw_automation_schedule.c:149–286`; `components/claw_capabilities/cap_files/src/cap_files.c:821–883`; `claw_automation_cap.c:479–577`; `components/claw_capabilities/cap_lua/src/cap_lua.c:258–322, 702–736`; `components/lua_modules/lua_module_call_capability/src/lua_module_capability.c:249–335`; `components/claw_modules/claw_cap/src/claw_cap.c:627–662, 1860–1912`.

The automation authorizer discards group_id and hard-denies string prefixes on descriptor IDs. The actual file capability IDs include write_file, delete_file, copy_file and move_file rather than files_*. Thus, when otherwise exposed to the agent, an explicit per-task tool list can admit these destructive file capabilities despite the documented hard denial of file operations. Other effectful IDs require systematic classification, not a prefix guess. The explicit list is exclusive, but the definition parser does not validate it against an immutable safe-tool policy. If loading the current automation definition fails, the authorizer falls back to default safe tools instead of denying the unidentified run.

Direct automation_create/confirm are correctly marked non-LLM-callable. However, the Lua script capability discards the original call context, and the Lua capability bridge constructs a SYSTEM caller with script-provided context fields. The generic dispatcher enforces the LLM authorizer/visibility/flags only for agent callers. This means the confirmation and direct tool gates are not transitive across an agent-launched Lua script when that bridge is available. The retained legacy scheduler controls also remain LLM-callable under their own group rules; the new skill's ordinary-user confirmation workflow is a prompt convention rather than an enforced boundary. Do not remove explicit owner/admin low-level administration or trusted system scripts indiscriminately.

Acceptance: audit all registered capability IDs, groups and actual side effects; use deny-by-default typed policy for autonomous execution with explicit approved safe exceptions. Fail closed if automation identity/policy cannot be loaded. Preserve trusted caller provenance and authorization through Lua, event routing and any delegated execution rather than accepting script-supplied SYSTEM authority. Test direct and delegated confirmation/creation, allowed read-only calls, denied file mutations, group visibility, caller-controlled context, and legacy administration with explicit approval. Use disposable fixtures, not real user schedules/files. This supplies a concrete conditional path to the side-effect replay risk in CORE-02. Coordinate with Security and MCP audits. No additional permanent worker; code/data footprint and performance impact unmeasured.

### AUTO-04 — use-after-free when returning a successful capability update

P1, severity 7/10; independently reproduced with ASan.

Source: `components/claw_capabilities/cap_scheduler/src/claw_automation_cap.c:133–172` (especially 145, 165, 170).

execute_update obtains id from the parsed cJSON root, passes it to the update operation, deletes root, then interpolates the freed string into a successful response. This may produce malformed output, an invalid memory read or a crash after a successful durable update. This is separate from the previously fixed draft-instruction lifetime issue. The capability is not directly LLM-callable; non-agent/trusted capability paths remain relevant. The Web update handler is a separate implementation and is not implicated by this finding.

Independent reproduction: exact function excerpt at baseline, 1413 ASCII bytes including trailing newline, FNV-1a 1726035812; source blob 6d345d72dd77d85a9d1de186bac26017feb950ec. Compiled a host harness with the installed real libcjson.so.1 and stubbed only definition parsing/update and ESP-IDF error helpers; `cc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer`, `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1`. Successful mocked update of a valid ID exited 1 with AddressSanitizer heap-use-after-free at snprintf, with allocation and free in cJSON. No board or persistent files were touched.

Acceptance: keep root alive until all uses of borrowed strings finish or copy/validate a bounded identifier before release. Verify success/error response JSON with ASan/UBSan, including maximum valid ID and output buffer bounds. Audit adjacent borrowed cJSON pointers. Independent, minimal fix; negligible expected RAM and flash change but not measured.

### AUTO-05 — notification delivery retries and recovery lack an uncertain-outcome contract

P1, severity 7/10; confirmed blind retry at the Automation Manager boundary and incomplete delivery recovery. Duplicate or missing notifications depend on transport outcome.

Source: `components/claw_capabilities/cap_scheduler/src/claw_automation.c:425–472, 474–545, 930–991`; `claw_automation_store.c:1743–1799`; `components/common/app_claw/app_claw.c:917–928`; `components/claw_capabilities/cap_im_platform/src/cap_im_tg_http.c:126–150, 230–238, 299–363`.

Manager writes execution result with delivery=pending before sending, suppressing delivery when result persistence fails. This is useful. But deliver_result calls the delivery callback again after any error; a transport failure after Telegram accepts the first send may duplicate the notification. This outer retry reintroduces ambiguous replay even though the lower-level Telegram API client limits its own retry to explicit short 429 rejection. A crash or final save error between successful send and status publication leaves pending; boot mark_interrupted handles running/queued execution states, not terminal executions with pending delivery. In addition, the comparison baseline advances after successful execution even when notification delivery fails, so a subsequent unchanged on_change result may suppress the missed alert. Define whether this behavior is desired separately for observed state and delivered state.

Acceptance: inject explicit rejection, ambiguous send failure, successful send followed by persistence failure and restart with pending delivery. Expose confirmed delivered, not sent, failed and unknown outcomes; do not blindly resend unknown deliveries. Keep execution success independent of delivery success and make missed change alerts visible without replaying the agent. Verify cancel/skip notification policy and stored Web delivery. Use bounded outcome metadata/explicit user retry rather than unbounded history. Depends on CORE-02/03 and STO-01; measure write amplification and delivery latency.

### AUTO-06 — Telegram confirmation preview can omit material task details

P2, severity 6/10; confirmed preview truncation, not a claim that Web Chat loses the full draft.

Source: `components/claw_capabilities/cap_scheduler/src/claw_automation.c:1750–1805, 1807–1886, 1913–1925`; `claw_automation_cap.c:378–399`; `components/claw_capabilities/cap_im_platform/src/cap_im_tg_cmd_automation.c:20–60, 92–95`; `include/claw_automation.h:33`; `application/edge_agent/components/http_server/frontend_source/src/components/automations/AutomationDraftCards.tsx:134–199`.

The draft may store up to 16 KiB of instruction, but the capability supplies a 512-byte summary buffer, and draft_summary emits instruction before delivery/limits/tools (with an additional 600-byte instruction cap). A long instruction can therefore consume the summary and hide the target, limits and tools while Telegram still displays Confirm/Cancel. The Telegram callback also reports cancelled without checking discard_draft's result. Web draft cards render the stored instruction and more structured fields, so do not equate that UI with the truncated Telegram summary.

Acceptance: always show destination, schedule, effective limits and tool permissions before confirmation; make full instruction available through a bounded review workflow, clearly mark truncation and bind approval to the exact normalized draft. Test long UTF-8 content, failed/expired discard and owner mismatch; do not activate on incomplete authorization. A bounded preview with paging is preferable to a permanently larger buffer. Check the exact 16 KiB boundary (confirmation copies into a buffer of that size); ensure the saved and confirmed instruction are identical. RAM/Flash changes not measured.

### Legacy migration and skill priority — pending device-specific work

The bundled `application/edge_agent/fatfs_image/storage/skills/scheduled_task/SKILL.md:20–54` explicitly chooses automation_draft for ordinary tasks, preserves legacy schedules and forbids fallback to raw Scheduler/Router. But `components/common/app_claw/app_claw.c:778–779` registers DATA Skills before SYSTEM, and `components/claw_modules/claw_skill/src/claw_skill.c:954–1004` intentionally resolves duplicate IDs in favor of the earlier writable root. Consequently an existing valid DATA copy of scheduled_task can shadow the new bundled policy. No actual user DATA was inspected, so presence of that old copy is unknown. Preserve general user-Skill overrides; propose an explicit audit/migration for this system policy skill, with checksum/version identification and user approval rather than blanket deletion or overwriting.

Migration proposal (design only):
1. Read-only inventory of legacy scheduler definitions, runtime counters, event rules and managed automations, preserving IDs, schedules, timezone, max_runs/remaining runs, event parameters, targets, owner and enabled/paused state. Match managed entries by verified definition linkage, not merely event_type or name; the current legacy endpoint filters all automation_run events (http_server_automation_api.c:751–799).
2. Produce a dry-run plan mapping supported fixed reminders and ordinary agent tasks to managed equivalents; identify ambiguous duplicates and custom router/Lua scripts that cannot be translated without semantic change. Leave unsupported schedules unchanged. Reserve capacity within the actual 32 shared scheduler slots (app_claw.c:986–996).
3. Require explicit plan approval and a verified DATA backup. Under the scheduler/automation writer barrier, stage disabled replacements, verify definitions and next-fire/runtime semantics, then disable original and activate replacement as one recoverable transition. Keep the original definition and migration journal until verified; rollback must never leave both active or neither without a reported recovery state. Coordinate with AUTO-01/02 and Backup & Restore.
4. Validate unchanged legacy schedules and test first occurrence, reboot, timezone/DST, cancellation, delivery, deduplication and rollback before any deletion. Report conflicts, unsupported tasks and the exact migration outcome; never replay an uncertain past occurrence.

### Validation and remaining work

- The existing draft host test source and historical reports are not independent integration verification. This stage ran the focused ASan/UBSan update reproducer above, not the complete draft suite or ESP-IDF build.
- The current docs/development/automations.md has contradictory historical limitations at lines 380 onward versus corrective implementation notes at 310–375. Reconcile in the final TODO/docs pass; misfire run_once has historically failed a board catch-up test, and no new hardware result is asserted.
- The existing worker/task allocation is retained. Before maintenance integration, prove cooperative worker shutdown (claw_automation.c:2439–2486 currently creates the worker before marking interrupted records and stop deletes it directly), recovery ordering and the full writer inventory.
- Proposed implementation order: AUTO-04 as a small isolated fix; AUTO-03 policy and caller provenance before claiming confirmation/permissions; AUTO-01/02 durable scheduling and consistent state, in coordination with CORE and Storage; AUTO-05 delivery outcomes; AUTO-06 preview and migration. These are separate implementation tasks, not firmware changes made by this audit.

## RGB Status Indicator — IMPLEMENTED / host-validated, hardware pending

Reviewed the actual controller, C/TypeScript config codecs, NVS integration, status collector, board profile, GPIO registry and Lua LED lifecycle. The feature reuses the N16R8 WS2812 on GPIO38 and creates no permanent task or timer of its own.

### Verified behavior and limits

- Off is the additive NVS default, with no controller-owned driver or lease on a normal Off startup. Automatic and Manual use one handle; Manual black/zero brightness intentionally retains ownership. Validated RGB scaling and suppression of unchanged writes. Driver deletion precedes lease release; this protects cooperating owners from racing a known live driver (app_status_indicator.c:26–98, 101–146).
- The board device definition has init_skip=true; its declared RMT peripheral uses GPIO38. The controller and Lua led_strip module request the same gpio:38 registry resource, registered as exclusive by app_claw_hw_bridge. Claims are serialized by the registry mutex (claw_hw_registry.c:279–372, 449–452; cap_lua_hw.c:29–51; lua_module_led_strip.c:189–229). Actual generated board-manager behavior and driver allocation have not been independently built or tested.
- HTTP validates the versioned setting before saving (http_server_config_api.c:474–480). The existing config schema registers led_indicator with APP_INDICATOR_DEFAULT (app_config.c:116). SystemPage uses the indicator group, requests a restart dialog only for a timezone change, and shows the sampled color/status rather than claiming that a draft is already applied (SystemPage.tsx:17–35, 54–62; IndicatorSettings.tsx:47–69).
- The boot call runs after registry and board manager initialization; subsequent updates are owned by the existing status collector (main.c:415–428, 442–454). The sampler maps Wi-Fi station disconnection, core phases, queue and last failed run; when the core is idle, available running production/diagnostic LLM state also selects the LLM color (http_server_status_collect.c:1093–1127). This is advisory sampled feedback, not a complete record of every execution phase.
- STATUS_SAMPLE_INTERVAL_MS=5000 (http_server_status_priv.h:21); the collector delays after finishing each sample (http_server_status_collect.c:1129–1177), so interval is nominally five seconds plus collection/scheduling time. Allocation failure can skip samples; short phases can be missed as documented. Conflict/driver retry uses 30 seconds; configuration changes clear that backoff. Do not promise hard real-time indication. Measure latency on a real device before proposing event-driven changes.

### RGB-01 — persistent RMT refresh failure has no driver-recovery transition

P2, severity 6/10; independently reproduced with the production controller and injected driver failures. Real ESP-IDF fault reachability remains unverified.

Source: `application/edge_agent/main/app_status_indicator.c:34–90, 118–138`.

ensure_strip immediately succeeds for an existing handle; write_rgb marks color unknown when refresh fails. Subsequent samples after backoff retry writing the same handle. In Off, turn_off first requires a successful black refresh before attempting led_strip_del. Consequently a persistent refresh error, even if deleting/recreating the driver would otherwise work, leaves the handle and GPIO lease retained indefinitely. Changing Auto to Manual or Off clears the backoff but does not recover the handle. Keeping ownership on uncertainty is safer than silently releasing a live driver; the missing recovery transition is the issue, not that conservative ownership rule.

Independent fixture: compiled unchanged production sources against the existing test fakes under ASan/UBSan. After successful Auto creation, injected persistent refresh errors, advanced sampled time through retry intervals, changed to Manual and Off, and observed creates=1, deletes=0, releases=0, owned=true, live=true. After clearing the injected failure the next eligible Off sample cleared, deleted and released normally. The existing transient-error behavior is preserved. No hardware failure is claimed.

Acceptance: establish the actual LED Strip/RMT SDK's recoverable versus permanent errors and blocking/timeout contract. Inject persistent set_pixel/refresh errors and driver-delete errors. Define a bounded recovery sequence that either restores a working handle or reports a stable unavailable state; never release an uncertain live driver or acknowledge a successful blackout without evidence. A successful driver deletion may permit safe recreation/blackout with the lease still held, subject to SDK semantics. Verify Off eventually releases a recoverable lease, and Lua can reclaim it. Avoid a new permanent task or automatic board restart. Expected steady-state memory impact small; measure actual RMT allocations, heap, retry duration and status-collector latency on N16R8.

### RGB-02 — Lua finalizer can lose the last reference to an unreleased driver/lease

P2, severity 6/10; confirmed cleanup gap in source, conditional on actual SDK deletion or registry release failure.

Source: `components/lua_modules/lua_module_led_strip/src/lua_module_led_strip.c:19–22, 106–121, 181–229`; `components/claw_capabilities/cap_lua/src/cap_lua_hw.c:38–43`; `cap_lua_runtime.c:667–676`; `application/edge_agent/fatfs_image/storage/skills/light_switch/scripts/led_strip_switch.lua:43–49, 87–93`.

Explicit close correctly keeps the handle/lease for retry if deleting the driver fails, and keeps the lease ID if releasing it fails. But __gc discards the return value; if the failure persists through lua_close, the userdata owning the remaining handle/lease is gone. The reviewed runtime cleanup unregisters the Lua job owner after lua_close and has no independent recovery record for this LED userdata. The bundled light_switch cleanup also discards pcall(strip.close, strip)'s outcome. Thus a failed finalization can strand GPIO38/RMT and cause subsequent indicator claims to remain in conflict. Do not infer this failure occurs in normal execution; registry release on a valid live claim is straightforward and the real driver failure modes need testing.

Acceptance: use a real Lua/registry integration fixture with injected delete/release failure during explicit close, GC and script exit, and verify any still-live handle has a durable runtime owner able to finish cleanup. Surface cleanup failure to the job/diagnostic layer. Prevent reacquisition until the driver is actually safe to release; test ordinary light_switch completion, Lua errors, timeout, conflict in both acquisition orders and recovery after Off. A bounded cleanup mechanism integrated into existing lifecycle management is preferable to a dedicated task. Actual resource delta unmeasured.

### RGB-03 — optional indicator setting can block boot before controller fallback

P1, severity 7/10; confirmed error propagation path, conditional on an invalid NVS type/length or storage read failure for the added key. Valid HTTP saves do not create this condition.

Source: `application/edge_agent/components/app_config/app_config.c:116, 195–226`; `components/common/settings/settings_store.c:57–97`; `application/edge_agent/main/main.c:415–427`; `application/edge_agent/components/http_server/http_server_status_collect.c:714–725, 1119–1127, 1203–1209`.

The parser handles invalid in-buffer configuration text and defaults to Off, but the settings loader returns any NVS read error other than NOT_FOUND. A wrong-type or oversized persisted led_indicator value therefore causes app_config_load to return before the controller receives any text; app_main checks that result with ESP_ERROR_CHECK. The optional indicator's safe fallback does not cover this path. At runtime a failure loading any app-config field also yields a NULL settings snapshot; the controller intentionally retains the current driver/color. An initial failure to allocate both PSRAM and internal status configuration buffers is logged, but the running collector has no allocation retry in its sample loop. Together these make the optional control dependent on the full configuration snapshot's availability, including ability to apply Off. No actual corrupted NVS or OOM boot incident was observed.

Acceptance: inject missing key, syntactically invalid text, wrong NVS type, oversized value and transient read/OOM failures. The optional indicator must not prevent startup or silently change unrelated settings. Distinguish invalid optional data from genuinely inaccessible NVS; report a recoverable error and preserve evidence rather than erasing NVS or rewriting user settings automatically. Retry transient snapshot allocation with bounded backoff or use a narrow validated configuration snapshot. Verify that valid Off can be applied after recovery and that known live ownership is never falsely reported released. Coordinate this with the broader settings/security review; no extra worker. Resource and boot-time impact unmeasured.

### Independent validation — 2026-12-10

Direct git access was independently checked with git ls-remote; github.com DNS resolution failed. Reconstructed the following exact GitHub source/test files in an isolated host tree and checked each with git hash-object before execution:

| Source / test | Git blob SHA |
| --- | --- |
| app_status_indicator.c | 34f94f31b1f0c67ed5565f0314b3c367a383a3dc |
| app_status_indicator.h | f1e985c113c637dcc8a3163f9d54684dd0d0a49e |
| app_indicator.c | c70af51104bdfc91754d7bf29eee7dec907d8144 |
| app_indicator.h | 1c371d40d6f22f7b4f94585e8ec9cedd02e93d19 |
| tools/tests/status_indicator/run_tests.py | 0fc8ca5d6bcd6bc0d0b2fdb75aa9d025e0db1726 |
| tools/tests/status_indicator/test_indicator.c | bfa93c95b8ff925324e001e46b3ef5945735cb89 |
| src/utils/indicator.ts | 539b7339e2ca128ddf067484156a1ab741b4ebbb |
| tools/visual-check/indicator-contract.mjs | fcce7de2f70324d7e99a7282e46948d69be4a7a2 |

- `CC=clang python3 tools/tests/status_indicator/run_tests.py`: both production-controller regression and module-disabled profile **PASS**; Clang 17.0.0, ASan/UBSan, -Werror, existing SDK/registry fakes, runner default detect_leaks=0.
- `node tools/visual-check/indicator-contract.mjs`: **PASS**, including all default-string truncations and 15 mode/brightness round trips; Node 22.16.0 and locally installed TypeScript 5.8.3 (not a lockfile install).
- `tsc --strict --noEmit --target ES2020 src/utils/indicator.ts`: **PASS**. This is the isolated codec, not the full frontend typecheck.
- Additional persistent-refresh fixture: **reproduced RGB-01** and verified normal release after the fake error was removed, with ASan/UBSan. RGB-02 and RGB-03 remain static/conditional.
- pnpm and idf.py were not available in the container; no full frontend, generated board configuration, ESP-IDF build, embedded gzip comparison, documentation build or physical LED validation performed. No firmware or DATA was changed. Do not add a separate LED task merely to make short stages visible.

Hardware acceptance: verify default Off with no indicator claim, all automatic colors, actual refresh/set/delete error recovery if safely injectable, Manual and zero brightness, Off/Lua ownership transfer in both directions, settings persistence through restart, Wi-Fi reconnect and boot feedback, actual sample intervals under concurrent Vision/automation/Memory work, minimum internal heap/largest block/PSRAM, RMT channel counts and no additional task. Check the generated N16R8 board-manager RMT initialization and current embedded frontend before flashing separately.


## MCP Management — IMPLEMENTED phase 1 / PARTIAL transport validation

The firmware declares `espressif/mcp-c-sdk: "^2.0.0"` (cap_mcp_client/idf_component.yml:1–4), not a resolved SDK version. The reviewed repository tree does not contain its implementation or a dependency lockfile for this component. The only client transport selected by production code is `esp_mcp_transport_http_client`; each list/call operation creates a manager, registers an endpoint, initializes a remote session, executes the operation and destroys the manager (cap_mcp_client_core.c:149–238, 259–365). mDNS is a discovery mechanism, not a second MCP transport. No stdio, OAuth, bearer-token configuration or generic SSE/Streamable HTTP compatibility is established by this source. Do not promise these features until the resolved SDK is available and tested.

Verified source behavior:

- The policy is a bounded 319-byte ASCII rule list and is immutable after boot. An empty policy denies remote calls; exact origin/endpoint/tool matching and list-only rules are enforced in the common input parser before manager creation. Both list and call use this parser, not only the LLM visibility filter (cap_mcp_policy.c:67–116; cap_mcp_client_core.c:22–92, 274–288, 325–346).
- MCP is compiled by default in Kconfig but the group is disabled by default (components/common/app_claw/Kconfig:109–114; app_capabilities.c:631–644, 778–780). Invalid policy text that has already been loaded into the configuration is replaced with an empty runtime policy, without overwriting the stored value. The shared optional-NVS-read issue described in RGB-03 applies to this setting as well; do not conflate invalid text with a storage-level read failure.
- The authenticated configuration API validates policy text before saving it (http_server_config_api.c:83, 441–446). The WebReq page exposes a 319-character field when the capability exists and localized instructions in EN/RU (WebReqPage.tsx:15–37, 73–88; i18n/en.ts:760–762; i18n/ru.ts:755–757). Save/restart is documented; browser, NVS and reboot behavior are not independently validated.
- HTTP transport configuration requests a 20-second timeout, 4096-byte receive buffer, no automatic redirect and no keep-alive; HTTPS uses the certificate bundle when compiled and is rejected otherwise (cap_mcp_client_core.c:19, 173–201). These settings are requests to the SDK; the actual certificate/hostname checks, redirect behavior, request retries and cumulative memory/time bounds remain unverified. A receive buffer size is not a response-size limit.
- LAN discovery bounds its timeout to 100–5000 ms and mDNS asks for at most 20 results (cap_mcp_discover_core.c:30–40; components/common/mcp_mdns/src/mcp_mdns.c:241–266). Discovery does not grant authorization. The documented policy governs these MCP operations, not general-purpose network code. No external server or device was contacted during this review.

### MCP-01 — incomplete response objects reported as successful

P1, severity 7/10; confirmed by an isolated host fixture using the production capability wrappers and synthetic response objects. The actual SDK response envelope and reachability on real transport are still unverified.

Source: components/claw_capabilities/cap_mcp_client/src/cap_mcp_client_core.c:115–147, 164–168, 240–257; cap_mcp_client.c:64–103, 105–169.

The response callback accepts a parsed JSON object, but does not establish a method-specific result schema. The list wrapper reports success and '(no tools)' when the tools array is absent, indistinguishable from a legitimate empty list. The call wrapper reports success and '(empty)' for an object with no content. Explicit isError=true is correctly reported as failure. These paths make a future Test Connection misleading unless it verifies both initialization and a valid tools/list result. In addition, the text-only adapter does not represent every potentially supported result type; actual structured-result support must be checked against the resolved SDK.

Acceptance: after resolving the SDK contract, require the expected initialization/list/call result shape; distinguish successful empty results, supported non-text results, unsupported result types and malformed responses. Add synthetic response and SDK integration regressions, including a valid empty tools list and explicit application error. Test Connection must use initialization plus tools/list only, never tools/call. Reuse existing transport and worker; no additional task or persistent cache needed. Code-size and peak heap effects are unmeasured.

### MCP-02 — bounded presentation silently loses output completeness

P2, severity 5/10; confirmed in host fixture for text UTF-8 clipping, with list pagination limitation confirmed by source.

Source: components/claw_capabilities/cap_mcp_client/src/cap_mcp_client.c:19–62, 94–102, 136–169.

The text wrapper clips to available bytes and reports success, potentially splitting a multibyte character. List formatting stops when the output buffer is full; the nextCursor can be omitted or truncated, and there is no explicit incomplete-list status. The user/model cannot reliably distinguish a complete result from a partial one.

Acceptance: retain valid UTF-8, mark output truncation explicitly, preserve a complete usable pagination cursor or return a bounded structured continuation error. Cover exact-fit and oversized RU/EN text, multiple content blocks, empty/non-text results, long tool names/descriptions and pagination boundaries. Preserve the existing bounded output allocation rather than increasing it by default. Measure Flash and largest block before/after any change.

### MCP-03 — discovery input validation differs from list/call

P2, severity 4/10; confirmed in host fixture.

Source: components/claw_capabilities/cap_mcp_client/src/cap_mcp_discover_core.c:10–49.

Discovery rejects an out-of-range or fractional timeout, but silently uses the default for a non-boolean include_self and uses the permissive JSON parser rather than the full-input parser used by list/call. Thus invalid discovery requests may be accepted with different semantics from the caller's intent.

Acceptance: strict complete JSON object, explicit default only when absent, reject present wrong types; test timeout boundaries, invalid types, valid false, and trailing data. Keep the existing timeout and result limits. No new task or persistent allocation; exact size impact unmeasured.

### MCP-04 — transport and credential lifecycle are not verified

P1 integration blocker for MCP phase 2; severity 7/10 if exposed as a supported production remote integration. This is a confirmed validation/feature gap, not a demonstrated SDK security defect.

Source: components/claw_capabilities/cap_mcp_client/idf_component.yml:1–4; cap_mcp_client_core.c:94–170, 173–238, 259–365; docs/development/mcp-management.md:3–7, 23–24, 55–68.

The wrapper passes stack-local configuration and callback contexts to the SDK; ownership, completion timing and callback lifetime depend on the resolved SDK contract. The wrapper parses a complete response string into a JSON tree with no explicit byte cap at that layer, and the 20-second transport timeout does not establish an end-to-end deadline for the initialize-plus-operation sequence. The repository does not establish the SDK's own limits. Credentials and a dedicated Test Connection interface are deliberately not implemented. The policy field is non-secret and must remain so.

Acceptance: obtain and record the actual managed component version, inspect its supported transports/authentication and callback lifetime contract, and run controlled integration tests with an owned disposable MCP endpoint. Verify certificate and hostname validation, handling of redirects and ambiguous transport failures, bounded response size and total deadline, cleanup and concurrent use. Verify exact origin/endpoint/tool enforcement and the distinction between discovery and approval; never send credentials to an unapproved target. Design credential storage and redaction only for auth supported by that SDK; no secrets in URL, policy, logs or ordinary settings response. Maintain the existing default-disabled group and default-deny policy. No new persistent task or broad transport dependency without measured justification. Measure internal RAM, PSRAM, largest block, stack and Flash on the actual N16R8 build. Dependency: Agent Core cancellation/error contract and the common configuration lifecycle review.

### Independent validation — 2026-12-10

Reconstructed the five complete files below from GitHub and verified their Git blob hashes before execution. The existing runner extracts only the policy/request-parser portion of the production core; the extracted ASCII region was independently compared to GitHub by length (3167 bytes) and FNV-1a32 (2743402684). This was not a full checkout or firmware compilation.

| File | Git blob SHA |
| --- | --- |
| cap_mcp_policy.c | fe4dbb4348075bc965ebfc2c8a8b113a7042ce6f |
| cap_mcp_policy.h | f3605c11de6468ab6f08a530b346784d4f723a47 |
| tools/tests/mcp_policy/run_tests.py | 0fe0b3697e1f963021c02cfec2314ae2e309bd32 |
| tools/tests/mcp_policy/test_mcp_policy.c | 2abff18222a39fccf6174bd11dc9c0876d5622a7 |
| tools/tests/mcp_policy/test_mcp_input.c | eff6c7b9e55b0390e197bd5bc732c0a0e673b9d9 |

- `CC=clang python3 tools/tests/mcp_policy/run_tests.py`: both existing host binaries **PASS**; Clang 17, -Werror, ASan/UBSan, system libcjson, runner default detect_leaks=0. This verifies the actual policy implementation and extracted request parser; the SDK and libcjson library itself were not built with sanitizers.
- Additional isolated fixture compiled the actual response-wrapper region (5208 bytes, FNV-1a32 483074208) and discovery-parser region (1249 bytes, FNV-1a32 2629117345), both checked against GitHub source. It reproduced missing-list and missing-content success (MCP-01), UTF-8 splitting (MCP-02) and inconsistent discovery JSON validation (MCP-03). Positive control: explicit application error correctly failed; valid discovery options and timeout rejection behaved as expected. The transport was replaced with local synthetic result objects, not a real MCP server. ASan/UBSan reported no error in the harness.
- SDK, full firmware/UI builds, browser connection workflow, NVS, HTTP/TLS/mDNS and measured device resources remain **BLOCKED** in this environment. No live MCP request, credential change, flash or DATA mutation was performed. No production code was changed. Do not classify phase 2 as DONE.


## Web UI / UX — PARTIAL; embedded bundle demonstrably stale

Reviewed the current source and the actual tracked gzip at `3f832f7df9a32ab3c4d58df6482d629691c3da44` (audit-only changes since the production baseline). Frontend paths below are relative to `application/edge_agent/components/http_server/frontend_source/`, unless specified otherwise.

**Implementation sequencing (owner decision, 2026-12-10):** defer gzip regeneration, bundle-freshness/build-process changes and publication of the generated asset to the final implementation package, after all other firmware and frontend fixes and enhancements. Source-level tests and code reviews may run earlier. Intermediate commits are development candidates, not flash-ready releases. The final package must verify the generated UI against the completed firmware, run the browser regression, build firmware and check partition margin. No intermediate audit/fix commit should regenerate the gzip merely to address UI-01.

### Source-level coverage and contract checks

| Check | Independently observed result |
| --- | --- |
| Route identifiers | All 13 TabId values appear in LEAF_IDS and App rendering conditions; all 11 legacy alias destinations are valid. Login and Setup Wizard are separate views. |
| Navigation grouping | Agent: webim, automations, memory, skillcatalog. Device: status, files. Settings: basic, llm, im, webreq, system, capabilities, skills (skills is the second Developer subview). |
| Locale dictionaries | 1257 literal properties in each EN and RU dictionary; no missing, extra or duplicate keys; all named brace-placeholder multisets match. |
| Configuration field contract | 45 group/field pairs on each side; exact set equality between GROUP_FIELDS in src/api/client.ts and CONFIG_FIELD entries in http_server_config_api.c. This checks names and groups, not all semantic validation. |
| Dirty form lifecycle | DraftPage keeps dirty editors mounted when navigating; beforeunload and explicit navigation confirmations exist; configTab rebases only unchanged fields and acknowledges the submitted snapshot. Source behavior only. |
| Browser regression coverage | Existing review-ui.mjs has the 13-route EN/RU shared-workspace matrix at 320, 768, 1280 and 1920 px, a seven-route 390 px check, mobile menu, aliases, dirty drafts and Back/Forward cases. It serves the gzip, not current TSX directly. |
| Memory, RGB, MCP and storage UI | Current source contains the respective added settings or presentation fields. Runtime and bundle availability differ; see UI-01 and UI-05. |

Sources: src/App.tsx:82–125, 227–309, 415–523; src/state/dirty.ts:5–34, 53–91; src/state/configTab.ts:63–129; src/components/layout/Sidebar.tsx:13–46; src/i18n/en.ts and ru.ts; src/api/client.ts:60–120; http_server_config_api.c configuration field table; tools/visual-check/review-ui.mjs:1–44, 405–558. Prior documented geometry passes do not establish that the current source passes a new browser run. The existing browser script's main 390 px subset does not cover every route; expand the current matrix rather than interpreting it as complete.

### UI-01 — embedded gzip does not contain current frontend changes

P1, severity 8/10; confirmed release blocker, reproduced from the exact tracked binary. Implementation intentionally deferred to the final package by the repository owner.

Source: http_server/CMakeLists.txt:1–13, 71–84; http_server_assets.c:8–9, 22–29; frontend_source/package.json:8–14; vite.config.ts:7–33.

The last commit that changed dist/index.html.gz is `15a8d1593065c97c45ec88bc81b61c10296898af` (2026-12-09 16:55 UTC). Compared with that commit, eleven production frontend files differ: api/client.ts, components/status/StorageSection.tsx, components/system/IndicatorSettings.tsx, both i18n dictionaries, pages/MemoryPage.tsx, StatusPage.tsx, SystemPage.tsx, WebReqPage.tsx, state/config.ts, and utils/indicator.ts. Nine were modified and two added; two additional host contract scripts are new. No frontend paths were deleted.

The tracked gzip blob SHA is `0a81c3950387bd5dd4c37f976b2265d051594b7a`. Independent byte-level decoding of the GitHub base64 blob and DEFLATE decompression produced 804043 bytes from 218372 compressed bytes; the gzip footer size and CRC32 (6232184a) both matched. All 45 EN dictionary keys added since the last bundle commit were absent from the actual decompressed HTML. The MCP and LED field names mcp_policy and led_indicator and the MCP settings heading were absent; older memory fields (auto_compaction, summary_budget, context_target_tokens) were present, but the new Memory 2.2 presentation keys were absent. This is a semantic source/binary mismatch, not evidence that the gzip itself is corrupt.

CMake checks existence and embeds the tracked file, but does not check correspondence with source or lockfile. A successful firmware build can therefore ship an older UI despite the newer firmware APIs. Do not manually patch minified assets.

Acceptance (final implementation package only): complete other source changes first; perform the normal frozen-lockfile installation, full pnpm typecheck and production build; run all host contracts and browser regression against the freshly generated gzip, with new Memory/RGB/MCP/storage settings exercised. Commit the generated asset from that build. Add a reproducible build/input-freshness check to the release workflow, so changes to relevant frontend inputs cannot silently retain an old asset. Record the rebuilt gzip byte size and verify app partition margin on N16R8. The observed current gzip size is 218372 bytes, not a forecast of the new size. No new runtime tasks or dependencies required.

### UI-02 — restart completion is inferred from HTTP success rather than a new server lifetime

P1, severity 7/10; confirmed source-level control-flow gap; actual timing-dependent device manifestation not tested.

Source: src/App.tsx:328–411, 413; src/state/config.ts:44–79, 88–110, 165–207; src/api/client.ts:692–694, 1160–1166; http_server_core.c:59–60.

The normal restart overlay accepts the first successful status request following cooldown. It does not record the pre-restart boot_id or require a different boot_id before closing/reloading/navigating. The regular configuration state already uses boot_id to invalidate settings on a new server lifetime. A delayed or unsuccessful reboot can therefore look complete to the overlay even when boot-initialized settings have not changed. The 30-second deadline is checked before scheduling the next poll; a pending status fetch in this particular flow has no explicit per-attempt timer and can exceed that deadline. The normal shared reloadStatus path has a four-second timeout, but the restart precheck calls fetchStatus directly.

Acceptance: capture the prior nonempty boot_id before requesting restart; require a different nonempty ID and a fresh usable status before displaying success or automatically reloading. A changed server lifetime is necessary for this confirmation, not by itself proof of a physical reboot. Use bounded per-attempt fetches and the remaining overall deadline; distinguish request failure, still-old server, unavailable device, new authenticated session needed, and verified recovery. Mock an old boot returning HTTP 200 repeatedly, a late transition, connection reset, hung request and missing boot ID; verify pending restart indicators and dirty draft behavior. Confirm real restart on the board only in the designated hardware validation stage. No extra permanent polling loop; reuse existing flow.

### UI-03 — ordinary file URLs do not preserve the requested filename

P1, severity 7/10; reproduced URL identity mismatch in an isolated Node fixture. Wrong-file retrieval/editing is conditional on the corresponding decoded path existing; no DATA was accessed.

Source: src/pages/FilesPage.tsx:49–51, 449–455, 548–555, 894–902; src/api/client.ts:1016–1042, 1144; src/utils/webimAttachments.ts:16–18; http_server_files_api.c:63–69, 291–304; http_server_utils.c:124–127.

The generic file editor/read/download path concatenates an unencoded DATA path to /files, while upload/save correctly encode the query value. The Web Chat attachment helper already encodes each path component. Ordinary filenames containing reserved URL characters or literal percent sequences do not necessarily survive the raw URL construction and server decoding unchanged. The UI can request a different file than the selected entry, or fail to read it; the save operation can then target the originally selected file. This compounds the destructive-write problem STO-01. The folder-export completeness problem BKP-01 is tracked separately.

Acceptance: use a shared path-component URL builder for all generic file reads, links, downloads and archive reads while retaining slash separators and existing validated DATA-relative paths. Round-trip spaces, Unicode and literal percent/fragment characters in disposable fixtures; verify read/edit/save identity, missing-file handling, and a consistent encoded-URI length limit. Preserve Web Chat's existing attachment validation. No broader path access or additional dependencies. Resource impact negligible in design; no measured build delta.

### UI-04 — authentication/status polling and settings mutations lack consistent request bounds

P2, severity 6/10; confirmed source-level timeout coverage gap.

Source: src/App.tsx:157–174, 176–209, 271–291; src/api/client.ts:541–542, 673–694, 844–879, 1160–1166; src/state/config.ts:88–110; src/state/configTab.ts:104–129.

The five-second top-level poll waits for fetchAuthStatus before reloadStatus. The authentication status request uses the generic request helper without a timeout; a pending request keeps polling=true and prevents subsequent status polling. Configuration GET and ordinary status have explicit bounds, but the configuration POST and restart POST do not. This makes the visible busy/offline state inconsistent under stalled network or server conditions. A timed-out write must not be interpreted as a definitive failed write, because NVS persistence may already have occurred.

Acceptance: bound authentication status, login and configuration/restart requests appropriately; release busy/guard flags on errors and cancellation, and allow recovery on reconnection. For a mutation with uncertain outcome, refresh status/configuration and compare the actual persisted values before allowing an explicit retry. Do not automatically replay mutations. Test with delayed and non-completing mock responses, auth expiry, recovery, and a write that succeeds server-side but loses its acknowledgement. Retain the single shared status fetch and avoid additional device polling load.

### UI-05 — Memory auto_compaction '0' is displayed as enabled

P2, severity 5/10; confirmed cross-layer contract mismatch, reproduced by a focused truth-table fixture.

Source: src/pages/MemoryPage.tsx:55–63, 250–259; http_server_config_api.c:177–184, 299–305, 461–465, 555–557; components/common/app_claw/app_claw.c:702–705, 731–737.

The configuration API accepts both true/false and 1/0 strings and returns raw non-secret values. The runtime treats '0' as false. MemoryPage treats only the exact string 'false' as disabled; a persisted API-valid '0' is displayed as enabled, despite automatic summarization being off at runtime. The dirty baseline uses the same conversion, so the UI may not recognize the user's intended correction as a change.

Acceptance: normalize every supported boolean representation consistently at the UI/API boundary, preserve valid legacy configuration, and test true, false, 1, 0 and missing/default values. Verify that UI reflects effective behavior and that changing an unrelated field does not silently enable extra LLM requests. No extra task or persistence schema. Coordinate with Memory 2.2 and configuration lifecycle fixes.

### Independent validation — 2026-12-10

- Read the actual current GitHub tree, compared the frontend paths against the last gzip-changing commit, decoded the exact tracked gzip and checked its CRC32 and uncompressed length. UI-01 confirmed. Neither a stale report nor a source-only assumption was used as the binary evidence.
- Executed static source extraction/checks directly against fetched files: 13/13 route identifiers and all alias destinations; 1257/1257 EN/RU literal keys with zero differences/duplicates and zero placeholder mismatches; 45/45 frontend/backend configuration group/field pairs. These are bounded contract checks, not a full TypeScript compilation or browser run.
- Node 22.16.0 isolated fixture reproduced generic file URL identity mismatches and verified the existing component-encoding approach with a Unicode control case (UI-03). The four-value boolean truth table reproduced UI-05. The fixture evaluates the relevant production expressions copied from the inspected source; it does not mount SolidJS or execute ESP-IDF.
- Node 22.16.0, TypeScript 5.8.3 and Chromium 144.0.7559.96 are installed locally; pnpm and idf.py are not. Direct git ls-remote still failed github.com DNS resolution. A full checkout with the exact dependency lockfile installation was not established. Therefore full typecheck, pnpm build, all contract scripts, real browser tests, current Login/Setup Wizard layouts, interactive error/recovery tests, and firmware/hardware validation remain BLOCKED or not run here. Existing review-ui.mjs coverage was inspected, not rerun. Do not report the previous 129 checks as a fresh result.
- No production code, gzip, firmware, settings, NVS or DATA was changed. Do not mark the Web UI release-ready until UI-01 is resolved and the new artifact is verified. Per owner decision, carry UI-01 forward as the final implementation package after other fixes and enhancements; no premature bundle regeneration.

## Security — reviewed source contracts / PARTIAL integration validation

Scope: authorization and data-handling review against main at `e9482d68efe6f086c112002cd35319158a7568da`. Read AGENTS.md and the design, docs and gotchas guidance. This is a defensive review of the firmware's own local contracts, using synthetic data and no live device or external service. No changes to authentication policy, production firmware, user configuration, DATA, or embedded assets. Existing AUTO-03, STO-01/03, UI-03 and MCP-04 findings retain their IDs; the following additions concern separate contracts.

### Reviewed safeguards and remaining validation

| Area | Source-level evidence | Remaining verification |
| --- | --- | --- |
| HTTP authorization | 58 literal URI registrations in the HTTP server source, including 3 conditional Lua routes. Three embedded asset registrations and five authentication lifecycle registrations are separate from 50 protected application registrations. The latter reach the common auth guard (48 directly, two via file-list implementation wrappers). Auth status reports configured/authenticated state; setup checks origin and refuses replacement of an existing configured administrator; login has bounded attempts; logout revokes the selected session. See http_server_core.c:77–119; http_server_auth.c:181–219, 287–323, 353–408, 461–479, 542–564, 620–649; http_server_files_api.c:114–116, 211–213, 570–593. | Exercise all route methods, wildcard dispatch, configured/unconfigured states, valid/expired/logged-out sessions, origin checks, and registration failure on the real HTTP server. The two file-list wrappers reserve the heavy-operation guard before authorization and may report busy before the auth decision; verify a consistent error contract without touching storage. Static registration coverage is not a runtime authorization test. |
| Telegram | Inbound ordinary messages and callbacks require numeric identity fields and the common admin/private-chat identity check before dispatch; the current-session capture also checks catalog agent, channel, chat and session identity. See cap_im_tg.c:160–185, 340–366, 1425–1468, 1616–1656, 2610–2626. | Verify actual update handling, strict integral/range validation, chat type, stale callbacks, reply/session association, pending dialogs and in-flight work across configuration/lifecycle changes using a mock Telegram provider. Helper tests alone do not prove callback, command or attachment lifecycle safety. |
| DATA and SYSTEM | HTTP relative path validation rejects invalid UTF-8/control characters, parent references and backslashes; the resolver joins the configured DATA base and checks destination length. Decoded NUL is rejected by path validation. File capabilities resolve configured logical roots, distinguish DATA writable from SYSTEM read-only, and require a complete root component match (http_server_utils.c:21–63, 65–127, 153–163; cap_files.c:29–71, 171–216). | Exercise actual VFS/SD/FATFS boundary semantics, ordinary filenames, managed directories, root operations, and Lua/package/attachment writers; preserve STO-01/03 and UI-03. No claim that every filesystem caller is covered by these two helpers. |
| Configuration and JSON | Auth and ordinary JSON readers bound request sizes and receive complete declared bodies; some fields already have specific value validation, including summary budget, context budget, indicator and MCP policy. See http_server_auth.c:82–115; http_server_json.c:92–124; http_server_config_api.c:400–598. | SEC-01/02/03 below; test invalid requests against a disposable settings store, including rejection with no persistent changes. Keep explicit legacy migration separate from request parsing. |
| Sensitive data | Six configuration fields are marked sensitive; normal GET output applies masking. Status collection checks bounded provider-error text against configured secret values and credential-bearing URLs before emitting it, and clears its config copy (http_server_config_api.c:199–272, 279–305; http_server_status_collect.c:683–735). Existing offline backup does not export NVS; it can still contain private DATA and must be treated as sensitive. | SEC-04; verify redaction end-to-end using sentinel credentials in mock diagnostics/errors, setup and config responses, browser logs, and archive metadata. No repository-wide guarantee about logs, generated user content or credential storage has been established. |
| Model/tool trust boundary | Core builds capability caller context from request metadata; the registry checks the runtime caller and authorization before executing agent calls, not just when exposing tool descriptors (claw_cap.c:463–519, 627–663, 1860–1910). Local capability selection is configured by app_capabilities.c:922–958. | Test external text and tool results as untrusted data with mock side-effect counters; check denied, disabled and unauthorized operations across agent, Lua, event and automation callers. Existing AUTO-03 is the cross-entry-point policy finding, not duplicated here. Model instructions are not an authorization boundary. |
| Network and MCP | The HTTP request capability requires a locally allowed host and configures the certificate bundle and disables automatic redirects (cap_http_request.c:343–382, 424–459, 583–591); LLM HTTP and Telegram HTTP also configure the certificate bundle (claw_llm_http_transport.c:483; cap_im_tg_http.c:117). MCP uses local policy and a fresh non-pooled client, disables automatic redirects and conditionally requires a certificate bundle for HTTPS (cap_mcp_client_core.c:173–229). | Verify actual resolved SDK behavior, hostname/certificate failures, redirect decisions, request bounds and cancellation with controlled endpoints. Keep MCP-04 as the existing integration gate. Explicit HTTP support is not proof of confidential transport. The device settings service starts ordinary HTTP on port 80 (http_server_core.c:77–101); treat it as trusted-local-only unless a separately reviewed confidential transport is provided. Do not equate origin checking or a login cookie with transport encryption. |

### SEC-01 — HTTP JSON readers do not require complete documents

P2, severity 6/10; confirmed parser-contract limitation, independently reproduced with host libcjson on ordinary synthetic documents.

Source: `application/edge_agent/components/http_server/http_server_json.c:92–124`; `http_server_auth.c:82–115`; `http_server_config_api.c:419–434`.

Both readers receive the declared body but use the permissive cJSON_Parse entry point rather than requiring complete input. Successful receipt of bytes therefore does not establish that the entire request is a valid, unambiguous JSON document. The common parser also does not enforce an object root; individual handlers may supply additional validation. A malformed settings document must not be treated as a successful partial update. This is distinct from the existing MCP discovery finding; no claim of an authentication bypass.

Acceptance: validate the entire received byte range, required root type and unique recognized keys before invoking a mutation. Reject incomplete, trailing, embedded-NUL and ambiguous documents consistently; preserve existing legitimate whitespace and bounded request sizes. Verify valid objects, malformed documents, empty/scalar/array roots, duplicate fields and rejection without a write or queued action. Use the actual SDK's JSON library and request fixtures in integration tests. Coordinate with CORE tool-input validation and SEC-02. No new parser dependency or permanent task required; resource delta unmeasured.

### SEC-02 — configuration input validation is inconsistent with effective settings

P1, severity 7/10; confirmed source-level validation mismatch, not a live device reproduction.

Source: `http_server_config_api.c:27–91, 400–598`; `components/claw_capabilities/cap_im_platform/src/cap_im_tg.c:160–185, 2610–2626`; `components/common/app_claw/app_capabilities.c:545–557`.

The config POST applies recognized string fields to a temporary config and runs selected validators before save. However, the common loop skips many recognized fields of the wrong type and does not consistently reject values longer than the corresponding fixed-size field before copying. The final applied count can thus report success for a request with an unapplied or truncated field. Telegram Admin User ID is checked at runtime initialization rather than with the equivalent validation before Web configuration persistence; an invalid saved ID can leave Telegram disabled on the next startup. This is a configuration availability and integrity issue, not a claim that the runtime authorizes an invalid identity.

Acceptance: centralize per-field type, byte-length and domain validation with the runtime contract; reject invalid recognized fields before saving any part of the submitted update, with a field-specific bounded error that does not repeat secrets. Preserve valid partial updates, intentional clears and compatible boolean spellings. Validate numeric Telegram IDs consistently with the supported provider representation. Exercise mixed valid/invalid fields, exact buffer boundaries, UTF-8 boundaries, unsupported enum values and malformed IDs, confirming persisted configuration and effective runtime settings remain consistent. Do not relax runtime identity validation. Dependencies: SEC-01 and SEC-03; UI-04 for save outcome and UI-05 for boolean presentation. Resource delta unmeasured.

### SEC-03 — configuration save is not an all-or-nothing publication

P1, severity 8/10; confirmed source-level persistence contract gap, actual NVS failure behavior remains untested.

Source: `application/edge_agent/components/app_config/app_config.c:280–295`; `components/common/settings/settings_store.c:132–159, 218–221`; `http_server_config_api.c:568–598`.

app_config_save loops over settings and stops at the first returned error. Each settings_store_set_string opens NVS, sets an individual key, commits and closes it. The final settings_store_commit returns ESP_OK without grouping the preceding commits into a transaction. Consequently, a later write error can leave earlier successfully committed settings published even when the API reports save failure. The separate configuration load path also performs legacy provider and missing-default migrations (app_config.c:228–275); distinguish those intentional migrations from user-requested mutations when specifying a no-write-on-validation-failure contract. This is separate from DATA file publication under STO-01.

Acceptance: define recoverable config publication and an explicit uncertain/partial failure contract if true atomic multi-key storage is unavailable. Fault-inject every save boundary using mock NVS and verify that after restart the reader observes a complete prior or complete new consistent configuration, or a clearly diagnosed recoverable state, never silently mixed effective settings. Verify concurrent writers, migration and preservation of existing credentials; do not reset NVS or silently introduce incompatible schema. A change to persistence layout requires measured space budget and an upgrade/recovery design. Coordinate with UI-04 and restart lifecycle; no automatic replay of a failed or uncertain write. No measured NVS/RAM/Flash delta yet.

### SEC-04 — secret presentation is not uniformly fail-closed

P2, severity 5/10; confirmed local redaction limitation, independently reproduced with synthetic short values.

Source: `http_server_config_api.c:199–272, 299–305`.

The configuration GET has an explicit sensitivity list and normal masking. The masking helper nevertheless has a short-value path and fallback behavior that can return input characters unredacted. Consequently the presentation contract is not uniformly confidential for all possible stored values, even though the endpoint requires administrator authentication. No real credential was read or used in the test. This is distinct from provider error redaction, which already has its own safeguards.

Acceptance: use a consistent non-secret configured/unconfigured representation or a fully redacted placeholder for every sensitive field and every output-capacity/error case. Preserve the ability to keep, replace or deliberately clear existing secrets without resubmitting a presentation placeholder. Exercise empty, short, normal, boundary-length and insufficient-capacity synthetic values; assert response, error, logs and UI never return the original secret. Audit new secret fields and keep policy strings non-secret. Treat status/backup/log coverage as separate tests, not implied by this helper fix. No new dependency; measured resource impact pending.

### SEC-05 — WebSocket subscription lifetime is not bound to the authentication lifetime

P2, severity 4/10; confirmed application-level lifecycle gap, actual SDK WebSocket lifecycle unverified.

Source: `http_server_auth.c:353–395, 620–632`; `http_server_webim_api.c:19–62, 70–88, 204–243`.

The application checks the auth guard on the handler and protects queued notifications against stale socket generations. Subscription records are keyed by connection/generation; the outbound notification path checks connection validity, not the associated login lifetime. Logout invalidates the HTTP auth session, while the application subscription lifecycle has no explicit association with that session's revocation/expiry. The reviewed outbound notification is only a catalog-change signal, not chat content; protected HTTP endpoints independently require authentication. Do not infer access to messages or successful unauthorized WebSocket upgrades from this source review.

Acceptance: ensure a subscription can only be established and maintained for a valid authenticated session; revoke its connection/subscription on logout or expiry, including already queued notifications. Test valid subscription, expiry, logout, malformed and unauthenticated upgrade, frame handling, reconnect and FD reuse with the resolved ESP-IDF WebSocket implementation. Preserve the existing bounded client/work counts and avoid a new permanent polling task. No measured resource impact.

### Independent validation — 2026-12-10

- Read current GitHub tree at the stated commit and repository guidance. Source-extracted 58 route registrations; inspected the two wrapper paths and both status-handler definitions separately. The 50 protected registrations reach the auth guard in source; this is not a request-driven test of all routes or a claim that every runtime dispatch is correct.
- Clang 17.0.0, ASan/UBSan, host libc: isolated production helper excerpts passed 8/8 path syntax, 13/13 Telegram identity helper, and 7/7 boolean string assertions. Masking control case passed; short-value confidentiality limitation reproduced with a synthetic value. The first fixture compile found an unnecessary duplicate host strlcpy shim; removed it and reran successfully with the host libc implementation. No production modification.
- Exact text fingerprints of the copied helper excerpts were independently matched against the pinned GitHub source (FNV-1a 32-bit, including final newline): http_server_utils.c:21–63 (1302 bytes, d19fee16), cap_im_tg.c:160–185 (735 bytes, 6ba2cd95), http_server_config_api.c:177–184 (235 bytes, 0ee90996), and :221–272 (1174 bytes, 2ca05683). These are excerpt consistency checks, not cryptographic source authentication. No real files were modified by path tests; the Telegram state is a synthetic fixture.
- Python 3.13.5 ctypes against system libcjson: three completeness cases (valid, incomplete, trailing text) matched the expected distinction between permissive and strict parse APIs. SEC-01 is reproduced at the parser-library level; the full HTTP handlers and the resolved ESP-IDF cJSON version were not executed.
- SEC-02, SEC-03 and SEC-05 are static findings with acceptance tests still pending. Full route, WebSocket, Telegram update/callback, configuration fault injection, trust-boundary and TLS/SDK regression remain PARTIAL/BLOCKED as specified above. No actual NVS, session state, device or credentials were accessed or modified. Direct git ls-remote still failed github.com DNS; pnpm and idf.py absent. No full checkout, firmware/docs build, browser tests or live hardware validation. No resource deltas measured.
- Carry five new IDs forward (two P1, three P2), with no duplicate count for existing Storage, Automation, UI or MCP entries. The source review is complete for the bounded contracts documented here, not a comprehensive security certification. The unresolved integration scenarios remain explicit gates in the final validation matrix.

## Performance & Hardware — N16R8 geometry verified / runtime validation PARTIAL

Reviewed the pinned source tree at `a5883223279f658309220a17bb7801795e3ad889`. This is a resource-contract review, not a fresh ESP-IDF build or a device benchmark. Keep the existing N16R8 profile, XIP, GPIO38/RMT, incoming images, Wi-Fi/BLE, logical DATA/SYSTEM separation and partition sizes. No flash, erase, settings or filesystem operation on a device.

### Board profile and Flash geometry

The actual board ID is `esp32_s3_n16r8` (`application/edge_agent/boards/community/esp32_s3_n16r8/board_info.yaml`), not generic DevKitC. Its board defaults specify ESP32-S3 at 240 MHz, 16 MiB QIO Flash at 80 MHz, 8 MiB Octal PSRAM at 80 MHz (capacity from board metadata), partition-table offset 0x9000, and a headless software/network module selection. Native RMT drives the single WS2812 on GPIO38; its board device has init_skip=true. Board defaults explicitly keep LED strip, button, BLE, software image processing and selected software modules. Disabling camera/display peripheral wrappers does not imply removal of incoming-image processing. Verify the generated board configuration and registration/catalog lists before interpreting a build as the target profile.

Common `sdkconfig.defaults` sets SPIRAM_XIP_FROM_PSRAM, external BSS/noinit, external-stack support, Wi-Fi/LwIP external allocation preference and mbedTLS external-memory allocation. These are configuration inputs, not evidence that every allocation uses PSRAM. The common file names partitions_8MB.csv; `tools/cmake/flash_partition_defaults.cmake` derives a partition defaults fragment from the generated board_manager.defaults and attempts to remove stale filenames in an existing sdkconfig. See PERF-01 below. No target generated sdkconfig, sdkconfig.h, partition binary, ELF or map is available in this audit checkout/API view.

Independently parsed the exact pinned `application/edge_agent/partitions_16MB.csv` (blob cccacb6d4d52dc88d6a78ab0ca53d1d09001fcfd) using 64 KiB app-offset and 4 KiB data-offset alignment. The following is the **expected geometric layout**, not a readback of device Flash or the ESP-IDF partition generator output. End offsets are exclusive.

| Partition | Start | End | Raw size |
| --- | ---: | ---: | ---: |
| nvs | 0xA000 | 0x10000 | 24 KiB |
| otadata | 0x10000 | 0x12000 | 8 KiB |
| phy_init | 0x12000 | 0x13000 | 4 KiB |
| ota_0 | 0x20000 | 0x520000 | 5120 KiB |
| ota_1 | 0x520000 | 0xA20000 | 5120 KiB |
| system | 0xA20000 | 0xCAA000 | 2600 KiB |
| storage | 0xCAA000 | 0xFAA000 | 3072 KiB |
| Unpartitioned tail | 0xFAA000 | 0x1000000 | 344 KiB |

Geometry checks: all seven partition entries are aligned, non-overlapping and within 16,777,216 bytes. There is also a 52 KiB alignment gap after phy_init. The two app slots each have 5,242,880 bytes, not a combined 10 MiB application budget; OTA compatibility with the actual installed layout requires independent verification. SYSTEM has 2,662,400 raw bytes and DATA has 3,145,728 raw bytes. FATFS metadata and wear levelling reduce the usable DATA capacity. The 344 KiB tail is not free DATA space; no proposal to change the partition table. CMake stages SYSTEM and DATA separately, with the read-only SYSTEM raw image and wear-levelled DATA image built by distinct targets (application/edge_agent/CMakeLists.txt). Their sizes and usable space require the generated artifacts and mounted-volume readings. Keep BKP-G2 and the restore staging budget as existing gates.

### Comparable build and XIP accounting

Historical evidence only: `docs/development/memory-optimization-runtime-stability.md:910–949` records a clean matched build pair dated 2026-12-09, baseline 7ae79bcaff0826cfe4f2677993ddb9bb524cd48e, using patched ESP-IDF 5.5.3, Xtensa GCC esp-14.2.0_20251107, CMake 3.30.2 and Ninja 1.13.2. The report identifies the two ELF and application-binary hashes. Artifacts have not been independently recovered or rebuilt in this audit. Preserve the reported pairs without combining them with later unmatched measurements.

| Quantity (bytes) | Fresh historical baseline | Historical updated | Delta |
| --- | ---: | ---: | ---: |
| Application binary | 2,863,824 | 2,740,064 | -123,760 |
| Embedded UI gzip | 217,270 | 217,270 | 0 |
| .flash.text | 1,937,842 | 1,853,370 | -84,472 |
| .flash.rodata | 780,824 | 744,532 | -36,292 |
| .dram0.data | 27,500 | 27,268 | -232 |
| .dram0.bss | 45,368 | 44,896 | -472 |
| Sum .iram0.* | 117,504 | 114,688 | -2,816 |
| .ext_ram.bss | 24,712 | 24,712 | 0 |
| Whole-page XIP reservation | 2,752,512 | 2,686,976 | -65,536 |
| Main geometric PSRAM region | 5,611,384 | 5,676,920 | +65,536 |
| Reclaimable rodata tail pool | 5,320 | 41,612 | +36,292 |
| Combined geometric PSRAM budget | 5,616,704 | 5,718,532 | +101,828 |

The historical updated binary would leave 2,502,816 bytes (47.74%) of one 5 MiB OTA slot. That is not current firmware headroom. The geometric PSRAM budget is not registered heap, free heap, a measured largest block or available memory for one allocation; separate pools cannot simply be treated as contiguous. Earlier A/B/C XIP experiment builds (same historical source) show different placement but only A was run on hardware. B/C have no measured runtime benefit or cache-disabled storage compatibility validation. Keep production XIP unchanged; do not infer free RAM from ELF section sizes. The pinned current tracked gzip is 218,372 bytes (blob 0a81c3950387bd5dd4c37f976b2265d051594b7a), 1,102 bytes larger than the historical 217,270-byte bundle. This is a tracked-artifact size comparison only. UI-01 already establishes that this gzip is stale; neither the latest source's firmware size nor a newly generated UI size is known.

For the next matched build, pin the exact source SHA, IDF patches/version, compiler, dependency lock/hashes, board-manager generated files, sdkconfig and linker map. Check the production XIP child options in generated sdkconfig.h; build isolated variants only if justified. Run idf.py size/size-components and tools/xip_footprint.py on the matched ELF/map pairs with --psram-bytes 8388608. Archive the exact app/SYSTEM/DATA/partition binaries and gzip hashes, report Flash segment sizes, aligned XIP pages and separately mounted-volume geometry. Do not mix the historical A/B/C or later board-only runs with a new unrelated toolchain or UI artifact. Existing xip_footprint host tests were inspected as available in the tree but not executed here; the script and ELF integration remain to be verified in the final build matrix.

### Peak allocations and ownership review

| Stage | Existing bounds and ownership | Remaining peak/overlap risk |
| --- | --- | --- |
| Agent context and multiple tools | The loop releases the completed iteration's system prompt, tool schema and messages before assembling tool results. The runtime has a separate token heuristic and a physical memory preflight, and frees previous response ownership between iterations. See claw_core_agent_loop.c:324–371, 438–498, 649–705, 805–808; claw_context_budget.c; claw_core_context.c:265–351. | Context is constructed before runtime admission. Tool results accumulate in runtime_messages and a persistence array, with duplication and serialization before the next iteration preflight; per-call output buffer is 32 KiB (claw_cap.c:30–31, 472–481). Measure peak by batch and round, including error paths; coordinate with CORE-01/03 rather than duplicate their side-effect findings. |
| Vision | WebIM attachment policy is at most four images and 512 KiB aggregate, also at most 512 KiB per image (claw_web_image_path.h:8–12, claw_media_pipeline.c:222–263). For 512 KiB raw input the Base64 bytes alone are 699,052; raw plus Base64 is 1,223,340 bytes before prefixes, JSON copies, allocator overhead or TLS. Local raw bytes are freed after encoding; provider backends release prepared and serialized temporary objects at their respective ownership boundaries. | A 512 KiB compressed source is not a bound on decoded pixel buffers or the whole request. Include valid one/multiple image fixtures, supported provider-specific paths, repeated rounds and errors. Verify aggregate limits again at consumption; STO-03 covers file identity/reopen. No claim that all backends or Telegram use the same media contract. |
| LLM transport and response | Runtime preflight uses a 4 MiB estimate limit, twice estimated bytes plus 192 KiB total headroom, and estimate plus 128 KiB largest-block headroom (claw_llm_runtime.c:436–509). Transport rejects already-serialized requests above 4 MiB; response buffer cap 512 KiB including terminating NUL, starts at 4 KiB, grows past 16 KiB in PSRAM, trims when appropriate (claw_llm_http_transport.c:36–40, 213–287, 434–459, 552–579). | This is not a complete allocation bound (PERF-02). JSON serialization, retained trees, provider-specific reasoning/tool replay and response parse must be measured together. Test exact limits and allocation failures at each ownership boundary. |
| Shared heavy-operation admission | Public LLM runtime calls acquire a recursive lease (diagnostic zero wait; production 2 s) and release on return; Files list/problems use the same lease. Memory summary acquires nonblocking before inference and releases history lock before it (claw_llm_runtime.c:719–754; claw_llm_reservation.c:16–51; http_server_files_api.c:570–593; claw_memory_session.c:2674–2736). | The lease covers the runtime call, not every allocation in context construction, automation, diagnostic setup, Memory preparation, HTTP/status collection, upload or the whole multi-round run. Do not describe this as global allocator admission. Test concurrent callers and same-task recursion, init allocation failure, cancellation and ownership release. Review lock ordering before expanding scope; no new permanent task. |
| Memory background worker | Existing queue length four, 6 KiB preferred-PSRAM stack, job-owned strings and completion semaphore, 60 s completed-job sweep triggered at relevant entry points; summary delta selected at 24 KiB, serialized check at 28 KiB, and no history lock held during LLM. See claw_memory_session.c:29–32, 293–329, 331–410, 413–475, 556–579, 631–703, 2674–2769. | Completed-job retention is not bounded solely by queue length; measure backlog and retained strings across rapid interactive jobs and idle periods. Verify cooperative teardown/reinitialization and ownership with in-flight jobs; current deinit frees linked jobs before deleting the worker (477–505), but live reinit reachability is not established. Carry the lifecycle check into A3, not an asserted device UAF. Preserve MEM-01/02 and existing preemption semantics. |
| Automation | Existing bounded queue, worker and core dispatch; automation has its own persistent execution/history and retry lifecycle. See claw_automation.c:151, 228–307, 561–835, 1190–1245, 2457–2473. | Measure scheduler bursts, queued payloads, response collection, simultaneous Memory/diagnostics and delayed I/O. Verify stop/drain behavior and lock ownership as already required in Automation Integration; no extra worker or automatic side-effect replay. |
| HTTP/status/diagnostics | JSON uses persistent 64 KiB PSRAM buffer and temporary 256 KiB + 8 byte allocation for larger serialization, with the tree still resident until print completes (http_server_json.c:16–17, 46–89). HTTP stack is 12 KiB, main 8 KiB, diagnostic worker 8 KiB, status collector 8 KiB; the latter samples every 5 s with explicit staleness. Diagnostic jobs are single-active; worker frees runtime, response and image resources on completion. See http_server_core.c:77–96; http_server_llm_api.c:27, 753–779, 897–972, 1100–1175; http_server_status_priv.h:21–27, http_server_status_collect.c:1159–1219. | Diagnostic preparation and task creation precede the runtime lease; status polling allocates/copies snapshots and JSON even while LLM is running. Distinguish internal vs external stack placement and actual peak largest blocks. Check repeated status/profiling/Files requests during Vision and storage errors, stale snapshots and all cancellation/failure paths. |

Runtime metrics already exist: status collector separately reads registered physical-capability heaps, free/minimum/largest internal and PSRAM blocks; physical PSRAM is reported separately (http_server_status_collect.c:825–857). Task list is bounded to 64 and samples stack high-water marks; status labels fragmentation as a heuristic using (free-largest)/free, not a direct measure of all allocator holes (http_server_status_api.c:98–106, 275–350, 394). Runtime diagnostic breadcrumbs record DMA free/largest and allocation-failure counters (http_server_runtime_diag.c:18–29, 48–115). Allocation-hook registration currently discards its return status; verify hook availability in target tests before interpreting zero failures as evidence of no failures. Snapshot minima and sampled largest-block values are not simultaneous peak allocation traces. Existing profiling reports instant values; don't use them alone to prove absence of transient peaks.

### PERF-01 — partition auto-selection does not remove stale sdkconfig filenames

P1, severity 7/10; independently reproduced build-helper contract failure on host CMake; effective ESP-IDF partition selection and device reachability unverified.

Source: `application/edge_agent/tools/cmake/flash_partition_defaults.cmake:1–27`; `application/edge_agent/CMakeLists.txt:3–7`; `application/edge_agent/sdkconfig.defaults`; `boards/community/esp32_s3_n16r8/sdkconfig.defaults.board`.

The script reads the generated board defaults and creates a 16 MiB partition defaults fragment. It also tries to strip the existing partition filename settings so defaults can take effect. On CMake 3.31.6, the exact production script does not remove either stale filename from ordinary newline-separated sdkconfig fixtures; its generated fragment and status message nevertheless name partitions_16MB.csv. Consequently the logged/defaults selection is not sufficient evidence that the final generated sdkconfig selects the intended partition file when reusing an existing build configuration. This is a build-profile safety issue, not an observation of a changed device partition table.

Independent test: reconstructed the complete production CMake script with matching Git blob SHA 0177c99968ea3ad4596dd8323a42febb2e7a7b78. In a disposable directory, fresh synthetic board_manager.defaults produced the expected 16MB fragment. Two stale sdkconfig fixtures (one starts with the stale setting; one starts with a comment) retained both partitions_8MB.csv filename lines and the unrelated XIP setting. The second fixture remained byte-identical before/after (SHA-256 2e2f67d00f83517ed408015abc6a42c80bf7020a0106b79de3fecf03e5330a86). The original assertion requiring stale-line removal failed; subsequent inspection and independent rerun confirmed the source behavior. No ESP-IDF configuration was generated or device touched.

Acceptance: make partition selection deterministic and check the actual generated SDK configuration against selected board flash size and partition-table artifact. Add host regression for fresh and reused config, stale filenames, beginning/middle/end of file, newline handling and preservation of unrelated settings. Verify with the project's pinned CMake/IDF and real N16R8 board generation. Reject mismatches before packaging/OTA, without changing the existing intended partition geometry, deleting user data or silently applying a different board profile. No firmware RAM cost expected from a build-only fix; generated images and update compatibility must be validated before release.

### PERF-02 — physical memory preflight is a heuristic, not the claimed upper bound

P2, severity 6/10; independently reproduced production estimator undercount in synthetic host JSON; end-to-end admission/OOM impact conditional.

Source: `components/claw_modules/claw_core/src/llm/claw_llm_runtime.c:436–509, 540–557, 639–641`; `llm/backends/claw_llm_backend_openai_compatible.c:430–541`; `llm/claw_llm_http_transport.c:434–452`; `claw_context_budget.c:25–71`.

The physical request estimator is described as an upper-bound estimate of the JSON tree. It does not charge object member names, escaping expansion, or descendants beyond depth 16; the size charge per node also does not establish actual allocator cost. Thus it can underestimate even serialized bytes, before duplication and serialization growth. The later transport limit is useful but runs only after a backend has built the request. The optional token-budget heuristic is separate and deliberately charges escaped text and names and rejects excessive nesting; it is not a proof of physical memory safety. Whether a particular large/deep object reaches the production path depends on provider/history/tool contracts and configured limits. No board OOM or unauthorized behavior is claimed.

Independent reproduction using the exact `size_add_sat` and `cjson_estimate` production excerpt (lines 440–461, 839 bytes, FNV-1a 32-bit fd3890ef, verified against pinned source), Clang 17.0.0, ASan/UBSan and host libcjson:

| Synthetic fixture | Tree estimate (B) | Actual cJSON unformatted output (B) |
| --- | ---: | ---: |
| Small ordinary object (control) | 43 | 11 |
| Object with long property name | 41 | 1031 |
| String with escaped quotation characters | 536 | 1026 |
| Nested array/string | 288 | 1066 |

All four fixture assertions passed, including three undercount cases. These are comparisons of the helper's estimate against serialized size, not actual ESP heap allocation measurements or a full runtime admission test. Fixed envelope and headroom may compensate for small discrepancies.

Acceptance: define the intended admission guarantee explicitly; account for key names, escaping, bounded depth, saturation, provider transformations and simultaneously live allocations before large duplication/serialization. Refuse an over-budget context with a clear error without silently deleting history or reducing user limits. Test boundary cases for all three backend builders, multiple tool rounds, Vision and partial/cancelled responses with allocation fault injection and mock transport; distinguish estimated serialized size, reserved heap budget and measured allocation peak. Preserve the existing optional token budget semantics and valid ordinary requests. Coordinate with CORE-03, SEC-01 and existing lifetime regressions. Use bounded allocation-aware changes, not increased arbitrary caps or extra background tasks; measure internal/PSRAM/Flash delta.

### Independent validation — 2026-12-10

- Current main/source inventory and all geometry calculations above were read from pinned GitHub blobs. The partition geometry calculation passed alignment, overlap and 16 MiB bounds; it is not a generated partition binary check. CMake helper fresh selection passed and reused-config contract failed (PERF-01), with the exact source SHA checked locally.
- Independently executed the existing `CC=clang ASAN_OPTIONS=detect_leaks=1 python3 tools/tests/context_budget/run_tests.py` from a disposable partial tree using host system libcjson. All four reconstructed files matched their Git blob hashes: claw_context_budget.c af8b7795645a2097c5baaf4720ef3e9055786e8b; claw_context_budget.h 6a1cf239111d98cf23b4ea092cde31e347f0b045; run_tests.py 54e3ed3b9db47cdd44f8597911aa2d9aa7fa389c; test_context_budget.c c15df6cae8e0a60a856a57b1246fc569c88a90b7. Result PASS: target validation, output reserve, text/tool/image estimation, oversized/deep rejection and unchanged messages, with ASan/UBSan. This is the token-context budget suite, not a test of the separate physical estimator.
- Executed the four isolated libcjson estimator fixtures with ASan/UBSan and leak checking; reproduced PERF-02, excerpt identity checked. The base64 size arithmetic and expected partition layout are calculations, not measured memory/Flash use.
- Direct git ls-remote still failed github.com DNS; IDF_PATH unset, idf.py and pnpm unavailable. Clang 17.0.0, Python 3.13.5, Node 22.16.0 and CMake 3.31.6 available. No complete checkout, resolved target dependencies, generated sdkconfig, xip_footprint suite, ESP-IDF or docs build, current ELF/map, firmware or SYSTEM image, hardware regression or current runtime measurements. Prior matched-build results remain historical only. No production files or devices changed.
- Two nonduplicating findings: one P1 (build-helper contract), one P2 (physical estimator). Existing CORE, MEM, STO, AUTO, UI and MCP findings retain IDs. Do not infer either fresh resource improvements or release readiness.

### N16R8 acceptance matrix for final validation

Use only a controlled board and disposable DATA/mock providers, never production histories, live user credentials or real automation side effects. Preserve storage and NVS; take a verified backup before any separately approved device work.

| Scenario | Required evidence / acceptance |
| --- | --- |
| Reproducible clean build and reused config | Correct board ID, SDK/lock/compiler, generated sdkconfig.h and partition binary match; app fits each OTA slot; SYSTEM/DATA images fit their own partitions; gzip matches intended source. Record sections, XIP pages, binary hashes and exact margins. |
| Cold boot, two software restarts, Wi-Fi reconnect, BLE and LED | No unexpected panic/reset, no watchdog, no leaked task/lease, stable GPIO38/RMT ownership and expected services. Record per-task stack high-water marks and actual internal/PSRAM stack location, heap minima and DMA largest block. |
| Vision and provider responses | Real supported mock responses at 128/256/400 KiB and response-limit boundary; synthetic valid images at 128/256/512 KiB, one and several within aggregate cap. Repeat supported OpenAI-compatible/Anthropic/Responses paths, timeout/cancel and reject over-limit safely. Verify no truncated successful result or silent history deletion. |
| Multiple rounds and overlap | Small and large bounded tool results, 1 and multiple rounds, simultaneous Memory extraction/summary, automation, status/files/diagnostics and reconnect. Record request/build/parse/cleanup checkpoints, min heap/largest blocks, per-task HWM, operation outcomes, queue depths and post-run recovery; no unexplained monotonic memory loss or extra tasks. Compare the same controlled workload against a matched baseline. |
| Memory and storage failures | Fail allocation at each relevant boundary with host injection; repeat on disposable target fixtures as appropriate. Confirm no task/lock/lease leaks, preserved prior DATA/NVS and explicit errors; do not induce power loss or fill a live user volume. Apply STO/BKP/SEC release gates. |
| Sustained run | Repeat workload and idle/reconnect cycles over an agreed duration; sample before/during/after and inspect failed-allocation counters, largest-block trend, fragmentation estimate, stack HWM, task count, latency and storage free/health. Establish measured resource regression thresholds from reproducible baseline, not fabricated numeric free-heap targets. |

Next phase carries the cross-component writer inventory, backend contracts, lifecycle and test gaps into one validation matrix. The profile/geometry review is complete for available source; target build and hardware sign-off remain BLOCKED.

## Cross-component review — A3 / evidence reconciliation

Source snapshot: `bdb28dd47463d672f72c77859a8ea1985b246f01`. Read repository guidance and the existing TODO and audit; no production-code, generated asset, settings or DATA changes. This step closes the independently accessible source/host review gaps and records the remaining validation gates. It does not certify complete runtime coverage, the actual installed firmware, or safe live restore.

### DATA writer inventory — extended, maintenance gate still open

The earlier DATA writer/consumer map remains authoritative for the reviewed HTTP Files, Telegram attachment, Memory, catalog, Scheduler, Automation, Router and Skills/Apps entry points. The following extensions cover additional concrete mutation surfaces identified in the pinned source. Paths below are repository-relative or refer to the unambiguous production filename within its component; writable paths must still resolve through the registered DATA root.

| Additional surface | Source evidence and ownership | Required maintenance/recovery contract |
| --- | --- | --- |
| Boot recovery and mount | application/edge_agent/main/app_fs.c:75–95, 97–158, 228–256. SYSTEM is mounted read-only; Flash DATA mount sets format_if_mount_failed=false. Recovery enumerates missing destination entries and writes directly into DATA; existing entries are retained, even corrupt ones. A failed/interrupted initial copy is not necessarily a recoverable publication. The comment at 228–229 describing format/remount is inconsistent with the actual setting. | Recover verified defaults only when genuinely missing, preserve prior user files and distinguish absence from I/O failure. Publish recovered files with the common STO-01 mechanism; report incomplete recovery explicitly. Do not enable formatting. Coordinate boot repair with any future restore journal and startup order. |
| Logical root initialization | components/common/app_claw/app_claw.c:884–911, 973, 988; claw_memory.c:302–383. Runtime computes the registered roots; initialization ensures session/memory directories and default documents exist. | Treat initialization and migrations as writers, not a read-only boot. Complete recovery before runtime services can acquire paths; verify SD/Flash root and DATA/SYSTEM boundaries. |
| Session map and titles | claw_session_mgr.c:33–64, 342–374, 780–818, 1540–1574. The subagent map uses a direct final-file write; other session metadata uses temporary/backup replacement. | Include map allocation/deletion, alias changes, title and catalog updates in the same consistency scope. Direct map writes and replacement helper belong to STO-01; validate references before reclaiming files. |
| Shared atomic-file helper | components/claw_modules/claw_utils/src/claw_utils_file.c:26–74; claw_skill.c:1276–1355. The common helper syncs a temporary file but has a remove-and-retry replacement fallback. | Migrate all callers to recoverable publication rather than fix each writer independently. The helper name alone is not an atomicity guarantee. Preserve STO-01/STO-04. |
| Network download | cap_http_request.c:112, 489–569, 634–676. The optional file destination is a genuine writer with temporary-file staging and a replacement fallback. | Carry the existing local authorization policy and registered roots into file publication, hold the destination identity/lease through completion, and verify close/sync/error handling. Cover this call path in STO-01/STO-03/AUTO-03; do not broaden network or file privileges. |
| Direct Lua I/O and native Lua modules | cap_lua_runtime.c:622–647 invokes luaL_openlibs and loads registered modules. lua_module_storage.c:181–430 exposes directory creation/write/delete/recursive remove/rename. lua_image.c:950–955 writes an image file directly. | A maintenance lock used only by HTTP or cap_files cannot cover Lua standard-library I/O, native module writers, asynchronous scripts or delegated capabilities. Introduce a verified common gate at the actual mutation boundary or stop/drain and exclude these writers; account for already-open handles. Preserve current authorized functionality and SYSTEM read-only. |
| Package downloads and App Store | components/claw_capabilities/cap_skill_mgr/skills/skills_lab_downloader/scripts/download_package.lua:185–194 validates the file list and writes package files before publication. application/edge_agent/fatfs_image/system/apps/app_store/scripts/store_worker.lua:6–24, 43–63, 89–91, 107–136, 168–186 writes cache, staging, Apps and result; app_store.lua:90–94, 247, 368–370, 646 mutates settings/cache. app_registry.c:411–423 removes runtime app files. | Include package staging, publication, cleanup, cancellation, app settings and uninstall. Distinguish NVS-backed settings from DATA; do not overwrite user Skills or SYSTEM. Prevent a restore while a package worker owns a staging tree; verify interruption preserves existing installed packages. |
| Generated fonts/media and conditional peripherals | bdf_to_dfn.lua:173–191 writes temporary font output and replaces the target; take_picture.lua:69–82, 145–147 uses image.save_file; audio_recorder.c:234–324, 424–489 writes recorded media. | These paths are conditional on modules/board selections. Audio and camera are disabled by N16R8 board defaults; do not treat that as a proof of effective generated configuration. The still-enabled Image/software paths must remain in the inventory. Test other board profiles separately if supported. |
| Settings, status and diagnostics | settings_store.c:132–159 persists individual NVS keys; app_config.c:228–275 may migrate during load. Status collects configuration and reads filesystem/partition information; RTC diagnostics are not DATA files. | Keep NVS separate from a DATA-only restore. During maintenance freeze relevant config migration/reload interactions as required, retain diagnostics and report unavailable/stale snapshots accurately. SEC-03 is the settings publication finding; no duplicate DATA issue. |
| Arbitrary user content and resolved dependencies | Repository sources contain bundled Lua scripts, a module registry and managed SDK components; arbitrary user-installed Skills/Apps are not in Git. | Enumerate runtime-selected native modules, registered capability writers, standard-library calls and already-open handles. Include user scripts through a verified runtime enforcement mechanism; source-only filename enumeration cannot prove absence of additional writers. |

Coverage boundary: the recursive tree is complete at the pinned commit. A source-name inventory found 267 C/C++ candidates under application/edge_agent main/components and components/{claw_modules,claw_capabilities,common,lua_modules}, excluding test paths, frontend and font arrays, and 29 bundled Lua files in the selected FATFS/skills/lib/fs_image directories excluding tests. Targeted high-risk production files and scripts were fetched and searched for mutation call sites, and the concrete paths above were traced. Two attempted larger fetch/scan batches exceeded the connector's per-invocation call limit; there is no complete checkout, resolved SDK tree, compile database or actual runtime module set. Do not claim every one of the 267/29 candidates has been read or all VFS/SDK mutation paths exhaustively enumerated. Existing BKP-G2 and the maintenance writer-fence gate remain BLOCKED. This is not a new numbered defect: additional destructive publication paths extend STO-01/STO-03/STO-04 rather than inflate the count.

Acceptance before live restore: establish an auditable registry of every writer class and gate entry, prevent new mutations, drain/close active handles and producers, reconcile pending outcomes, then snapshot/stage/verify/commit/recover/reload. Exercise each writer concurrently against the maintenance boundary using disposable data; no writes may cross the accepted fence. Check error paths, SD/Flash behavior, boot recovery and storage-space preflight. If raw Lua I/O or native module mutation cannot be gated, exclude or cooperatively stop those runtimes during explicitly authorized maintenance. Do not implement live restore simply by reusing the ordinary upload endpoint.

### Memory modes and context lifecycle

| Mode / operation | Effective source behavior | Validation state |
| --- | --- | --- |
| Smart | app_claw.c:710–745 enables the existing full-memory auxiliary runtime when mode is empty/default or neither off nor manual. Worker initialization also needs complete LLM configuration (claw_memory_session.c:507–581). Fact candidates exclude scheduler/automation sources and trivial messages (592–629); job enqueue is after successful persisted completed turns without a same-request manual write (2475–2489). | STATIC; mode, provider quota, trigger, preemption, successful/failed turn and worker integration tests still required. |
| Manual | Disables auxiliary extraction startup, not the memory data store, manual memory operations or history providers. | STATIC; verify explicit manual store/delete/recall, no background fact or summary requests and unchanged history. |
| Off | The same auxiliary enable predicate is false. Memory initialization and base profile/pinned/long-term/history context providers remain configured (app_claw.c:710–745, 1026–1033; claw_memory.c:302–383). The frontend explicitly says manual commands remain available in all modes (en.ts:805–809). Off is not implemented as deletion, complete context suppression or a privacy isolation guarantee. | STATIC; the intended distinction between Manual and Off needs explicit product semantics before changing behavior. Do not discard existing memory. |
| Smart + auto_compaction | Worker permits incremental summaries on eligible interactive work; auto_compaction is distinct from physical history compaction. Summary preflight, complete-turn delta, global 60 s automatic attempt spacing, nonblocking LLM lease, revalidation under history lock and alternating checkpoints are present (claw_memory_session.c:631–643, 2674–2769). | Checkpoint codec verified on host in this step; worker timing and actual model semantics remain unverified. UI-05 concerns the boolean representation. |
| Explicit /compact and read/clear summary | Compact requires the initialized auxiliary runtime and exclusive auxiliary admission; documentation explicitly states Smart runtime is required (session-summary.md:28–29, claw_memory_session.c:2773–2786). Read/clear are distinct operations (2789–2836). | STATIC; test all three modes, clear during a pending summary, stale generation and resource failure. Do not conflate summary clear with raw history deletion. |
| New request / explicit memory edit | Request-start hook advances the auxiliary epoch and sets abort; worker checks epoch, write revision and abort before applying facts, and rechecks history revision/prefix/checkpoint before publishing a summary (claw_memory_session.c:88–103, 348–386, 2257–2270, 2743–2759). | STATIC; cancellation is best-effort, not a hard real-time barrier. Concurrent root/subagent/runtime identities, cancellation/publication boundary and stale stage-note behavior need actual integration tests. |

Existing auxiliary queue is length four and completed jobs have a 60-second sweep policy; the sweep occurs on subsequent access rather than a dedicated cleanup task. Bound retained result/job memory independently of queue depth. The deinit path frees the linked job list before deleting the worker (claw_memory_session.c:477–505), and claw_memory_init resets state before auxiliary initialization (claw_memory.c:315–337, 374–381). Live reinitialization with active work is not established by the reviewed boot/config paths, so treat this as a conditional lifecycle gate rather than a proven new running-device UAF. Before supporting live config reload or restore, require cooperative stop, reject new jobs, wait for a positive termination acknowledgement, then release job/list/queue/semaphore/runtime ownership. Verify write/history/auxiliary lock ordering and no stale publication after a configuration epoch change.

### Backend and manager lifecycle contracts

The built-in backend registry enumerates OpenAI-compatible, OpenAI Responses and Anthropic (claw_llm_backend_custom.c:24–45); custom registration is separate (48–104), not a claim that arbitrary providers are supported. The same core runtime holds its llm_lock during request preparation/call and configuration replacement uses that lock (claw_core_llm.c:257–285; claw_core.c:216–232); the shared heavy reservation serializes the admitted runtime call, not the complete agent/worker lifecycle (PERF-02 and A2 overlap review). Verify lifetime against actual request ownership and manager handles, including pending responses and closing agents.

| Backend | Source contract | Outstanding verification |
| --- | --- | --- |
| OpenAI-compatible | Chat parser recognizes finish_reason=length as incomplete and clears incomplete tool calls, preserving required raw replay fields. Direct Web Chat image attachment is explicitly gated to this backend by the runtime; separate infer_media checks incomplete, cancelled, tool calls and nonempty text. Source: claw_llm_backend_openai_compatible.c:185–354, 366–541, 607–639, 803–817; claw_llm_runtime.c:534–557. | Test supported provider variants, valid tool calls, incomplete output and reasoning replay, OpenCode session identity/headers, image count/aggregate and media response/error propagation. Preserve the configured OpenCode model. |
| Anthropic | Message/content conversion, stop_reason=max_tokens incomplete classification, no incomplete tool dispatch, provider-specific tool/reasoning replay; separate media wrapper only requires nonempty text (claw_llm_backend_anthropic.c:498–710, 717–773, 847–858, 996–1024). | LLM-01. Use mock provider responses and history conversion in both directions. Separate media inference currently uses the first asset; do not advertise direct Web Chat image-chat parity. |
| OpenAI Responses | Builds Responses input/output, maps status=incomplete and suppresses incomplete functions, retains provider state for tool replay. Explicit failed status/error handling exists; the parser does not establish a general allowlist of every terminal state. Separate media wrapper can build multiple assets but its final-text guard ignores incomplete/cancelled (claw_llm_backend_openai_responses.c:119–139, 483–557, 691–815, 936–960, 974–1029). | LLM-01. Mock completed/incomplete/failed/nonterminal/unknown statuses, missing/malformed result fields and response-size boundaries. Require no tool dispatch for nonterminal/unsupported responses; actual provider envelope and terminal-status reachability are not established by static review. |
| Common | Backend-specific serialization, bounded transport and response parsing, credential-refresh budget, physical preflight and optional token-context guard. | Existing CORE-01/02/03/05, SEC-01, PERF-02 and LLM-01. Full response document validation, tool identity, context conversion, cancellation, uncertainty and allocation failure need actual backend harness runs. Media request type has no abort flag (claw_llm_types.h:149–156); do not promise in-flight media cancellation beyond current contracts. |

Do not confuse provider compatibility with protocol backend parity. Incoming Web Chat images are restricted by the runtime; separate Telegram/image-inspection code can use media inference. Verify actual supported endpoint/backend combinations, not assumptions derived from catalog names.

### CORE-06 — failed subagent destruction loses the owning core handle

P1, severity 8/10; confirmed source-level ownership failure and independently reproduced with the exact production close function in a deterministic mock harness. Actual task-stop timing is unverified.

Source: `components/claw_modules/claw_manager/src/claw_agent_mgr.c:1246–1293, 1334–1367, 949–961`; `components/claw_modules/claw_core/src/claw_core.c:278–324`; `claw_core_agent_loop.c:797–818`.

claw_core_destroy refuses to free a core when cooperative stop times out. Both manager close and delete detach agent->core before calling destroy; on error they set an error status and clear closing, without restoring ownership or retaining a closing handle. A subsequent close can report success because the field is already NULL, and a later start can create a replacement while the original is not proved terminated. The old runtime may still own queues, resources or in-flight work. CORE-04 already describes a blocked response-queue path that can contribute to stop timeout, but this finding is the separate manager ownership failure after any unsuccessful destruction. No claim that a particular hardware run leaked a task.

Acceptance: with mock destroy timeout, preserve an owned closing/error handle, forbid new dispatch/replacement until confirmed termination, and allow explicit cooperative retry/recovery. Test close, delete, completion during close, concurrent start/retry, and eventual successful destruction. Session deletion must wait for confirmed core termination; avoid force-delete of a task with held locks. Coordinate with CORE-01/04/07 and writer fencing. No permanent task; measure retained heap, task count and recovery latency.

### CORE-07 — core destruction does not drain all owned queue/list allocations

P2, severity 6/10; confirmed source-level cleanup omission and reproduced in an isolated production teardown excerpt with mock queue ownership. Full FreeRTOS teardown and live reachability remain unverified.

Source: `components/claw_modules/claw_core/src/claw_core.c:34–70, 308–324`; `claw_core_internal.h:73–76, 121–125`; `claw_core_messages.c:313–364, 366–405, 448–463`.

claw_core_free_runtime attempts to drain the request queue but needs a successful allocation of a temporary item. It deletes the response queue without releasing the owned response payloads, and does not traverse the pending response list before clearing and freeing the core. Queue deletion releases the queue container, not the separately allocated objects referenced by queued items. On a stopped core with unconsumed results, the owned result buffers or pending nodes can consequently be orphaned. Request-drain allocation failure is another path that leaves queued ownership unreleased. The fixture retains out-of-band pointers solely to verify and free these orphan objects; no real leaked device memory is measured.

Acceptance: after confirmed stop and reader quiescence, drain request and response items and pending nodes exactly once, including low-memory and partial-init paths, without depending on a new heap allocation to clean up. Inject queued/pending ownership and drain-allocation failure; verify no UAF/double-free and no surviving owned allocations. Exercise repeated subagent close/delete/create and concurrent receivers on the resolved SDK. Coordinate with CORE-04/06. Prefer bounded scratch/ownership-safe teardown; measure heap/largest-block recovery and task counts.

### LLM-01 — incomplete media results are classified differently across backends

P2, severity 6/10; confirmed source-level guard mismatch, independently reproduced with identical synthetic canonical response fixtures against the exact three media acceptance guards.

Source: `components/claw_modules/claw_core/src/llm/backends/claw_llm_backend_openai_compatible.c:803–817`; `claw_llm_backend_anthropic.c:996–1024`; `claw_llm_backend_openai_responses.c:1015–1028`; `claw_llm_runtime.c:618–665`; `components/claw_capabilities/cap_llm_inspect/src/cap_llm_inspect.c:76–107`.

The normal chat parsers can represent partial results in response.incomplete. The OpenAI-compatible media wrapper rejects incomplete/cancelled/tool-bearing responses; Anthropic tests only nonempty text and Responses tests text and tool count but not incomplete/cancelled. Once a wrapper transfers only text with ESP_OK, the common media runtime and image inspection consumer have no incomplete status to distinguish it from a completed observation. This is distinct from CORE-05, which concerns ordinary chat/automation status mapping. An incomplete image interpretation may be used as if final; actual provider response behavior and downstream impact depend on the enabled backend/caller.

Acceptance: normalize completed versus incomplete/cancelled/tool-bearing media results consistently for all supported backends, with an explicit bounded error or separately typed partial-result contract. Test a valid final result and partial text, empty, tool-bearing, cancelled and malformed response with mock providers, no real image or provider secret. Confirm diagnostic and production image-inspection behavior and ownership on rejection; do not silently reissue side-effecting calls. Preserve existing Web Chat/Telegram media support and user limits. No extra task or model request; measure resource impact with the backend regression suite.

### Fresh independent host validation — 2026-12-10

Direct checkout was rechecked: git ls-remote failed DNS resolution for github.com. IDF_PATH is unset; idf.py and pnpm are not installed. Source reads and documentation commits use GitHub API. The following tests really ran locally in a disposable partial tree, not on the board:

- Existing `CC=clang ASAN_OPTIONS=detect_leaks=1 python3 tools/tests/history_checkpoint/run_tests.py` — PASS. Clang 17.0.0, Python 3.13.5, OpenSSL 3.5.5 adapter, ASan/UBSan and LeakSanitizer. All five reconstructed files match the pinned Git blob SHA: claw_history_checkpoint.c 45fe39adfcc1ce284da237b6428a535b1adef0a9; claw_history_checkpoint.h 57fb7a3ba91260a0e3fbc0c46204538ed4204875; claw_memory_history_window.h d4ca938f8d18be5ca40da7d1a98f50499fa87b58; run_tests.py 4d9bc22092a10be64f57183a6c47ce18d1bd2f96; test_checkpoint.c daac3ea89d10cac93d7ac6636c371b29431ae272. Complete-turn selection, valid/invalid UTF-8, verified incremental slots, torn/corrupt fallback, history/index change and clear passed. This is now independently run evidence, not merely the historical claim.
- Additional fixture linked the same exact checkpoint module with the same sanitizer settings and test-only OpenSSL adapter. MEM-01: an exact 512 KiB indexed raw prefix hashed successfully, adding the next valid record exceeded the limit and was refused. This establishes the helper ceiling, not ordinary device retention reachability. MEM-02: used a directory at one disposable slot path to induce a host fread I/O error; the independently valid slot was discarded in both slot orders, and loaded normally when the error fixture was removed. No real history used. Both fixture checks PASS (expected limitation reproduced).
- Isolated C lifecycle/guard fixture: Clang ASan/UBSan/LeakSanitizer PASS. Copied and independently checked FNV-1a 32-bit fingerprints (including final newline) against pinned source: claw_agent_mgr.c:1246–1293, 1468 bytes aa41a526; claw_core.c:34–70, 1155 bytes 73b374c6; OpenAI-compatible media guard:807–812, 279 bytes 70193013; Anthropic:1000–1004, 177 bytes 08498cfe; Responses:1020–1024, 243 bytes 37942fce. Mock destroy timeout caused CORE-06 and repeat close did not retry. Mock queue/list ownership demonstrated CORE-07; test explicitly freed out-of-band retained allocations to leave the host fixture clean. Identical incomplete synthetic text was rejected by the compatible guard and accepted by the Anthropic/Responses guards (LLM-01), ordinary final text accepted by all, and tool-bearing text checked separately. No full manager, FreeRTOS scheduler, LLM parser or network integration was executed by this fixture.
- Remaining native suites (session_memory_safety, automation_drafts, llm_memory_lifetime, memory_context_merge, Telegram transport/ingress/progress/history, endpoint/backends, xip_footprint), actual IDF integration, browser and docs builds were not run in A3. The checkpoint suite and prior context_budget suite are distinct. Do not label unavailable dependency/full-tree regressions as passed or failures of production code.

### TODO cross-check boundary

At the A3 checkpoint, the original TODO.md (blob a176b8aa75496485235e9f86b288ccffd41cd91f) was intentionally unchanged; A4 reconciles it in the ledger below. Its checked items cover fork selection, board profile and historical builds, memory/XIP optimizations, UI layout/budget/summaries, host backup and offline restore, automation drafts, RGB, MCP phase 1 and Telegram lifecycle. Current source evidence supports many implementation claims but not every completed hardware/build/behavior claim. In particular:
- The N16R8 source defaults exist; generated target configuration and the latest firmware build remain unverified (PERF-01). Historical build and browser pass counts are historical only; tracked gzip is stale (UI-01).
- Memory budget and checkpoint code exist and their respective isolated host suites passed in this audit. Smart/Manual/Off, physical compaction safety and complete Memory-worker validation remain PARTIAL (MEM-01/02, STO-02).
- Offline backup/restore host results support stages 1/2a, not live stage 2b. Preserve the explicit maintenance, writer inventory, staging and capacity gates.
- Automation draft integration, RGB and MCP phase 1 are implemented with scoped tests; their remaining findings and runtime integration gates must not be hidden by checked boxes. Reconcile the legacy Automation descriptions in A4; do not re-add already implemented functions.
- Telegram session pinning, identity and transport contracts are implemented at reviewed entry points; the complete Telegram ingress/command/reply/retry/stop/delivery suite and hardware tests have not been independently rerun.
- A4 reconciles every original checked and unchecked item individually in the final ledger. Future Knowledge Base, provider audio support and Usage Manager remain separate features, not inferred completed work. Preserve owner constraints, all evidence and all unfinished tasks.

### Unified finding and validation matrix

Evidence key: S = confirmed source/control-flow contract; H = independently reproduced in a local host fixture or actual host tool (including the fresh excerpt/SDK-mock tests); A = actual tracked artifact verified; G = integration/feature validation gate, not a demonstrated defect. Asterisk means the affected device/runtime condition remains conditional or the reproduction exercises only a helper/guard rather than the complete path. All source locations, exact observed impact, severity rationale and detailed acceptance criteria remain in the corresponding uniquely numbered finding sections. The matrix gives each ID its dependency/acceptance summary and the resource axis that must be measured, not fictitious byte or latency deltas. H is **not** a passed regression of an implemented fix; no finding was fixed in this audit.

| ID | Priority | Severity /10 | Evidence | Impact | Dependency / acceptance check | Resource axis |
| --- | --- | ---: | --- | --- | --- | --- |
| MEM-01 | P2 | 5 | H* | Hash boundary; conditional retention reachability | STO-02; below/at/above cap, repeated summary; bounded reads/lock time | Flash read latency |
| MEM-02 | P2 | 5 | H* | Slot-local I/O error defeats fallback | STO-01; both slot orders, shared history failure, preserve raw history | Read/recovery latency |
| CORE-01 | P1 | 8 | S | Cancellation does not gate later tool dispatch | CORE-03; cancel between tools; second mock side effect never runs | Cancellation latency |
| CORE-02 | P1 | 8 | S* | Retry can replay completed or uncertain effects | CORE-01/03, AUTO-01/05; failure after effect versus before dispatch | Bounded outcome state |
| CORE-03 | P1 | 7 | S | Post-dispatch result/persistence failure | STO-01/02; allocation and write fault injection; retain truthful outcome | JSON peak / persistent metadata |
| CORE-04 | P2 | 6 | S* | Response queue deadline/drop/block | CORE-06/07; absent ID, concurrent receivers, queue full, OOM | Queue/pending bytes |
| CORE-05 | P2 | 6 | S | Partial ordinary chat counted as automation success | LLM-01, CORE-03; partial text/tool result and successful baseline | Status propagation |
| CORE-06 | P1 | 8 | H* | Failed destroy drops ownership | CORE-01/04/07; stop timeout, retry, no replacement before quiescence | Retained task/heap |
| CORE-07 | P2 | 6 | H* | Owned response/pending allocations orphaned | CORE-04/06; stopped core drain and low-memory cleanup | Heap recovery |
| STO-01 | P0 | 9 | S* | Destructive replacement / incomplete durable writes | All writer classes; injected write/close/sync/rename/ENOSPC; previous or new verified version | Staging space / write amplification |
| STO-02 | P0 | 9 | S* | History/index compaction generation mismatch | STO-01; interrupted publication, coherent recovery and no user history loss | Generation staging space |
| STO-03 | P1 | 8 | S* | Accepted attachment identity not protected | STO-01; pin queued/history/retry file identity; block unsafe cleanup | Ownership metadata |
| STO-04 | P1 | 7 | S* | Router replacement can remove original | STO-01; injected rename/recovery; consistent runtime reload | Rule staging and I/O |
| BKP-01 | P1 | 8 | H | Incomplete/ambiguous folder TAR | BKP-02, UI-03; limits, pagination, filenames, empty dirs, length/error checks | Browser memory / gzip |
| BKP-02 | P1 | 7 | S* | Iterator error indistinguishable from complete export | STO-01; inject readdir/stat errors, fail explicitly | Enumeration latency |
| AUTO-01 | P1 | 8 | S* | Scheduler count advances before durable acceptance | STO-01, CORE-02/03; queue full, reboot, durable occurrence identity | Bounded execution journal |
| AUTO-02 | P1 | 7 | S | Scheduler/definition state diverges | STO-01, AUTO-01; CRUD and runtime-state fault injection | Reconciliation storage |
| AUTO-03 | P1 | 9 | S* | Nonuniform authorization across entry points | SEC-01/02; mock policy matrix; delegated callers retain provenance | Policy lookup / memory |
| AUTO-04 | P1 | 7 | H | Update response uses freed data | ASan regression; successful update and response ownership | Negligible expected, measure |
| AUTO-05 | P1 | 7 | S* | Ambiguous delivery retry/recovery | CORE-02/03, AUTO-01; explicit delivery outcome and no blind repeat | Bounded delivery journal |
| AUTO-06 | P2 | 6 | S | Incomplete material preview | AUTO-03; long preview, exact confirmation identity and content | Bounded preview bytes |
| RGB-01 | P2 | 6 | H* | No recovery from persistent RMT refresh error | RGB-02; repeated driver failure/recovery, actual GPIO38/RMT | Driver allocations |
| RGB-02 | P2 | 6 | S* | Failed finalizer can lose driver/lease ownership | RGB-01; failed driver/registry cleanup, retry ownership | Driver/lease recovery |
| RGB-03 | P1 | 7 | S* | Optional setting failure blocks boot | SEC-02/03; corrupt/absent optional config, safe fallback without reset | Boot reliability |
| MCP-01 | P1 | 7 | H* | Incomplete result reported as success | MCP-04; malformed/missing result, real SDK envelopes | Response bounds |
| MCP-02 | P2 | 5 | H* | Clipping/pagination completeness contract | MCP-01/04; explicit truncated/partial status and bounded UTF-8 | Bounded response |
| MCP-03 | P2 | 4 | H* | Discovery input contract differs | SEC-01, MCP-04; strict parser and policy tests | Bounded parse |
| MCP-04 | P1 | 7 | G | Actual SDK, auth and lifecycle unverified | Separate phase 2; supported transports/TLS/auth, ownership and deadlines | SDK RAM/Flash, network |
| UI-01 | P1 | 8 | A | Tracked gzip stale | Final UI implementation package; clean build, exact embedded artifact verification | Gzip / Flash delta |
| UI-02 | P1 | 7 | S* | Restart inferred from old boot HTTP response | SEC-03, UI-04; changed boot ID plus fresh authenticated status | Bounded polling |
| UI-03 | P1 | 7 | H* | File URL identity mismatch | STO-03, BKP-01; encoded filename round trip | Negligible expected, measure |
| UI-04 | P2 | 6 | S | Unbounded/inconsistent mutation and poll waits | SEC-03, UI-02; timeout/unknown write outcome and actual readback | Existing poll, no extra task |
| UI-05 | P2 | 5 | H | Boolean display differs from runtime | SEC-02; supported boolean truth table, unrelated save | Negligible expected, measure |
| SEC-01 | P2 | 6 | H* | Permissive JSON completeness | SEC-02; whole-document/schema rejection before mutation | Bounded parsing |
| SEC-02 | P1 | 7 | S | Settings types/length/domain mismatch | SEC-01/03; mixed update rejected, effective runtime parity | Validation / config bytes |
| SEC-03 | P1 | 8 | S* | Multi-key settings publication not atomic | UI-04; NVS fault injection and restart, prior/new or diagnosed recovery | NVS staging/recovery budget |
| SEC-04 | P2 | 5 | H* | Secret presentation fallback not fail-closed | SEC-02; redacted synthetic credentials, no secret echo/log | Presentation bytes |
| SEC-05 | P2 | 4 | S* | WS subscription not tied to login lifetime | SEC-01; expire/logout, queued notification and FD reuse | Bounded session metadata |
| PERF-01 | P1 | 7 | H* | Stale config partition selection helper | Generated N16R8 config/partition artifact, clean and reused build | Build-only; no target RAM expected |
| PERF-02 | P2 | 6 | H* | Physical estimate undercounts live JSON costs | CORE-03, LLM-01; backend/vision peak and rejection boundaries | Measured peak RAM/PSRAM |
| LLM-01 | P2 | 6 | H* | Backend media partial-result acceptance mismatch | CORE-05; all backend final/partial/empty/tool outcomes; mock providers | No extra request/task; measure |

### Unified suite and integration matrix

| Verification | Evidence as of this audit | Next required validation |
| --- | --- | --- |
| Git revision / docs | Pinned tree, source links, checked documentation blob, separate audit commits; no production modification. | Verify remote HEAD and changed-file scope after each commit; docs build once toolchain is available. |
| Checkpoint codec and history window | A3 exact five blobs; existing host suite PASS with sanitizers/leak checking; MEM-01/02 extra fixtures reproduced. | Full worker and retention reachability, context/provider fidelity, FATFS recovery, concurrent writers. |
| Token/context / LLM physical budget | Prior A2 exact context_budget suite PASS; physical estimator fixture reproduced PERF-02. | Full backend builders, all media sizes, peak allocations and admission/overlap. |
| Core/manager lifecycle | A3 production close/teardown excerpts and mock queue/timeout PASS as reproductions of CORE-06/07. Earlier CORE-01…05 source evidence. | Full core interrupt test, manager runtime test, pending response/cancellation/concurrency, allocation failure and safe shutdown. |
| LLM transports and media | A3 source trace of all three built-in backends; exact media acceptance guards reproduced LLM-01. Historical backend/lifetime tests only, not current reruns. | endpoint/test_host, llm_memory_lifetime and real SDK/mock transport, response/status/tool replay and Vision paths. |
| Memory modes and storage | Mode predicates and persistence paths reviewed; prior host suite only where explicitly recorded. | session_memory_safety, memory_context_merge, full worker, cross-component writer inventory, fault-injected generation publication and actual FATFS. |
| Backup/restore | Earlier audit 17/17 backup and 16/16 offline restore PASS; focused archive/export fixtures. | BKP-01/02 fixes, complete export, writer fence, actual volume space and staged recovery; live restore remains BLOCKED. |
| Automation | Earlier AUTO-04 ASan reproduction; source contracts, not full lifecycle suite. | automation_drafts and worker/dispatch/delivery tests; confirm durable acceptance and no unauthorized/uncertain replay. |
| Telegram | Earlier bounded identity helper checks; checked source identity/session binding; historical transport/lifecycle tests not rerun here. | cap_im_platform/test_host run_ingress_tests.py, run_history_tests.py, run_progress_session_tests.py, run_http_transport_tests.py, run_context_memory_tests.py, i18n and device fixture matrix. |
| RGB | Earlier controller/profile and TS codec host PASS; RGB-01 injected failure reproduced. | Real GPIO38/RMT, cleanup/boot, config/persistence and UI. |
| MCP | Earlier policy/input host PASS, MCP-01…03 host fixtures; SDK unavailable. | Resolved SDK transport, TLS/mDNS, auth/approval and resource contracts; phase 2 remains BLOCKED. |
| HTTP authorization, settings and UI | Prior source inventory/host helper contracts; exact gzip stale; isolated URL/boolean fixtures. | SDK HTTP/WS/auth expiry, config fault injection, full pnpm typecheck/build, contract/browser tests all 13 routes and RU/EN. |
| Flash/PSRAM/XIP | A2 expected geometry calculation; CMake helper host repro; historical matched ELF/map measurements only. | Actual generated SDK config, xip_footprint regression, matched ELF/map/app/SYSTEM/gzip and hardware acceptance matrix; no current size/heap claim. |
| Final device and release | No hardware used in this audit. No current whole-firmware build, complete native regression, browser/docs build or physical validation. | Owner-approved disposable target environment with verified backup, current build and all relevant gates satisfied. |

The full matrix is the consolidation of 41 unique IDs: 2 P0, 22 P1 and 17 P2, including one integration gate (MCP-04). Evidence counts: 17 host/helper/tool reproductions, one verified tracked artifact, 22 static findings and one integration/feature gate. These are counts of recorded findings, not 41 independently proven device defects. Conditional findings are marked rather than promoted to confirmed incidents. A3 adds CORE-06, CORE-07 and LLM-01; MEM-01/02 gain stronger evidence without new IDs. No severity changes to previous entries. Current full validation remains PARTIAL/BLOCKED as specified. A4 below records TODO/roadmap reconciliation and the final bounded assessment; it does not authorize flashing, restoring or new firmware features.

## Validation status

A3 independently executed the exact current history_checkpoint host suite with ASan/UBSan and leak checking: PASS, including turn selection, UTF-8, alternating generations, corrupt and truncated slot fallback, history/index mutation and clear. Separate fixtures reproduced MEM-01/02. This supersedes the earlier lack of an independent checkpoint run. For Backup & Restore, the exact four Python blobs passed 33 existing unit tests, and focused TypeScript/TAR and Python fixtures were executed as documented above. Automation Integration independently reproduced AUTO-04 with an isolated ASan/UBSan host harness; remaining findings are static or conditional as stated. RGB Status Indicator passed both existing host controller/profile tests and the isolated TypeScript contract/strict check; an additional injected persistent-refresh fixture reproduced RGB-01. MCP policy/request-parser host binaries passed; isolated local fixtures reproduced MCP-01, MCP-02 and MCP-03. Actual SDK/transport integration remains unverified. Web UI source checks passed for route, dictionary and configuration field parity; the actual tracked gzip was decoded and found stale (UI-01), and focused Node fixtures reproduced UI-03 and UI-05. Full browser/build validation remains unexecuted. Security source review added five nonduplicating findings; bounded route inventory, isolated ASan/UBSan helper checks and host JSON completeness fixtures were executed. Full security integration validation remains pending. Performance & Hardware added two findings; pinned partition geometry, the exact CMake helper and existing token-context suite were checked, and the separate physical estimator was exercised with isolated host JSON fixtures. No current ESP-IDF build or hardware measurements. Bundle regeneration and its freshness check are intentionally reserved for the final implementation package. A3 added host-excerpt reproductions CORE-06/07 and LLM-01 and consolidated the 41-ID validation matrix; earlier CORE-01…05 and Storage findings remain static or conditional. Exhaustive writer inventory, full backend/manager/worker tests and target validation remain open. No full native C/C++/ASan/UBSan suite, UI typecheck/build, browser regression, docs build or ESP-IDF build has been executed in this audit. GitHub API source access is available; direct git checkout failed DNS resolution, but selected files could be independently tested on the host. No device was flashed.

Next: implementation package STO-01, after the final assessment below. Preserve unresolved writer inventory, integration/build/hardware gates and the single-task commit workflow.

## A4 — Final TODO reconciliation and readiness assessment

Source snapshot: `7f16fd0d5d375870b636ee34f1b5994e1a7385c7`. The original TODO blob `a176b8aa75496485235e9f86b288ccffd41cd91f` contains 63 items (47 checked and 16 unchecked). The current audit has 41 unique IDs (2 P0 / 22 P1 / 17 P2). A4 is documentary reconciliation, not implementation of fixes. Existing tests/measurements and evidence levels remain scoped to the source, artifact and environment that produced them.

### Original TODO reconciliation — 63 items

Original source: [TODO.md at the pinned pre-A4 revision](https://github.com/MNeroba/esp-claw/blob/7f16fd0d5d375870b636ee34f1b5994e1a7385c7/TODO.md). The ledger preserves all original checkboxes and wording; relative links are adjusted to this report's directory only. LEG IDs are stable historical requirement identifiers, not additional numbered defects. The new [TODO.md](../../TODO.md) contains active finding IDs and deduplicated follow-up/gate IDs. Completed work is archived here rather than reintroduced as implementation work. The original source itself remains available in Git history.

Status semantics: DONE = verified in the explicit original scope (for example offline host tool or source/document check); IMPLEMENTED = implementation or historical evidence exists but current applicable verification is incomplete; PARTIAL = a required part/contract remains open; TODO = missing implementation/check; BLOCKED = specific unavailable prerequisite; OBSOLETE = no longer applicable. Historical checks are retained as historical, not claimed as A4 reruns. Summary: IMPLEMENTED 30, PARTIAL 13, DONE 6, TODO 2, BLOCKED 12. The numbers are independent of the issue count. Related gates can cover several original requirements; no unchecked requirement is discarded.

| ID | Исходная отметка | Исходное требование | Статус A4 | P | Связанные задачи / gates | Доказательство и граница |
| --- | --- | --- | --- | --- | --- | --- |
| LEG-001 | `[x]` | Добавить профиль ESP32-S3 N16R8: 16 MB Flash и 8 MB Octal PSRAM @ 80 MHz. | IMPLEMENTED | P1 | PERF-01; VAL-02; HW-01 | board_info.yaml и sdkconfig.defaults.board подтверждают профиль; generated sdkconfig не получен. |
| LEG-002 | `[x]` | Оставить Telegram единственным мессенджером в интерфейсе, настройках и HTTP API. | IMPLEMENTED | P2 | VAL-01/02; HW-02 | README, Telegram/Web ingress, route inventory; полная проверка удалённых интеграций требует build/grep. |
| LEG-003 | `[x]` | Сделать Telegram Bot Token и числовой Admin User ID обязательными для запуска канала. | PARTIAL | P1 | SEC-02; HW-02 | Runtime проверяет Admin ID и токен; API validation gap SEC-02. |
| LEG-004 | `[x]` | Разрешать обработку и ответы только администратору в личном чате; сообщения групп и других пользователей игнорировать. | PARTIAL | P1 | SEC-02; HW-02 | Проверки ID/private identity присутствуют и host helper проверен; ingress/callback lifecycle не rerun. |
| LEG-005 | `[x]` | Оставить провайдеры OpenCode Go, OpenRouter и OpenAI Compatible API. | IMPLEMENTED | P2 | VAL-01/02; HW-02 | README, backend registry и endpoint code; реальный provider transport не проверен. |
| LEG-006 | `[x]` | Загружать списки моделей OpenCode Go и OpenRouter через API; для OpenRouter учитывать доступ аккаунта по ключу, дать искать и выбирать модель в мастере и настройках LLM. | IMPLEMENTED | P2 | VAL-02; HW-02 | llmModels.ts: Go, OpenRouter public/user catalog, Authorization; browser/API не rerun. |
| LEG-007 | `[x]` | Удалить китайскую локаль, китайскую пользовательскую документацию, китайские строки и пресеты провайдеров; оставить английский и русский в интерфейсе. | PARTIAL | P2 | DOC-01; VAL-02 | Pinned tree: отсутствуют zh-cn paths, сайт EN, RU/EN dictionaries; старый docs guide исправлен в A4. DOC-01 review: 41 EN content-файл, EN-only build без locale leakage. Неиспользуемые `docs/static/*_cn.png` не входят в build и не публикуются; удаление/проверка происхождения остаётся residual. |
| LEG-008 | `[x]` | Собрать прошивку для ESP32-S3 N16R8 и проверить сборку интерфейса. | PARTIAL | P1 | PERF-01; UI-01; VAL-02 | Сборки 09.12 исторические; текущий gzip stale, текущая сборка BLOCKED. |
| LEG-009 | `[x]` | Удалить WeChat, QQ и Feishu из исходников, Kconfig, настроек и зависимостей. | IMPLEMENTED | P2 | VAL-01/02 | В pinned tree нет отдельных WeChat/QQ/Feishu paths; полная проверка source/dependencies не выполнялась. |
| LEG-010 | `[x]` | Добавить Lua BLE-сканирование и события присутствия для Router/Schedule Tasks. | IMPLEMENTED | P2 | HW-01 | lua_module_ble_scan.c и watch_presence.lua реализуют scan и appearance/disappearance triggers; реальный BLE не rerun. |
| LEG-011 | `[x]` | Добавить WEB-вход администратора с первичной настройкой и паролем в NVS. | PARTIAL | P1 | SEC-01/02/04/05; VAL-01; HW-01 | Auth routes, NVS credential and session checks существуют; SEC lifecycle gates остаются. |
| LEG-012 | `[x]` | Описать изменения форка и лицензию в корневом README; удалить устаревший CLAUDE.md. | DONE | P2 | DOC-01 | README EN/RU, LICENSE и отсутствие CLAUDE.md в pinned tree проверены; текущий документальный scope. |
| LEG-013 | `[x]` | Проверить русские переводы в оставшейся пользовательской документации. | DONE | P2 | DOC-01 | README.ru сверен с EN README (возможности, настройки, индикатор, MCP, файлы); RU-подписи UI совпадают с фактическими label. Docs site остаётся EN-only, отдельных RU-страниц нет; остаточная browser regression относится к UI-01/VAL-02. |
| LEG-014 | `[x]` | Выделять буферы Web Chat receipts по фактической длине, сохранив 16 записей, предел 8192 байта и повторную отправку после удаления вложений. | IMPLEMENTED | P2 | STO-03; HW-02 | http_server_webim_sessions.c:275, 300–304, 360–364 exact allocation/ring; historical regression, no fresh runtime. |
| LEG-015 | `[x]` | Убрать дополнительную копию Base64 в `infer_media()` и копию результата автоматизации; освобождать использованный контекст и Telegram-буферы раньше. | IMPLEMENTED | P2 | PERF-02; LLM-01; HW-02/03 | Backend ownership и ранний release подтверждены source, исторические allocation tests; peak и production media pending. |
| LEG-016 | `[x]` | Рассчитывать размер результата Top-8 Memory по существующему размеру фактов, без изменения отбора, лимитов и пользовательских файлов. | IMPLEMENTED | P2 | MEM-V01; HW-03 | claw_memory.c:16–21, 912–949 capacity из Top-8 и максимальной длины fact; историческая проверка 2065 B, не новые замеры. |
| LEG-017 | `[ ]` | На ESP32-S3 N16R8 сравнить минимальный heap, крупнейший свободный блок и время обработки при Web Chat, Telegram-фото, автоматизациях и нескольких tool rounds. Проверить отмену и ошибки выделения; аппаратная проверка этого пакета ещё не выполнена. | BLOCKED | P1 | HW-02/03 | Нет целевой платы; исторические замеры не заменяют matched workload. |
| LEG-018 | `[x]` | Перевести внутренние ключи локализации Telegram на числовые ID и прямой поиск; сохранить все 994 строки RU/EN и форматные параметры побайтно. | IMPLEMENTED | P2 | VAL-01; HW-02 | Исторический frozen comparison 994 RU/EN строк и i18n IDs; текущий i18n suite не rerun. |
| LEG-019 | `[x]` | Исключить недоступный экранный runtime из сборок без встроенного LCD, сохранив модули `lvgl`/`display`, их константы и работающие `display.color`/`display.load_font`. Не менять реализацию для плат с дисплеем, Image/JPEG/Vision и настройки XIP. | IMPLEMENTED | P2 | PERF-01; VAL-02; HW-01/02 | Исторический board-only ELF/catalog report; текущий generated build отсутствует. |
| LEG-020 | `[x]` | Добавить проверяемый отчёт ELF/MAP по страницам XIP, возвращаемому rodata gap и геометрическому бюджету PSRAM; явно отделить расчёт от измеренного free/minimum/largest heap. | IMPLEMENTED | P2 | VAL-01/02; PERF-01 | tools/xip_footprint.py и исторические matched ELF/map reports существуют; xip suite и актуальные ELF/map не rerun. |
| LEG-021 | `[x]` | Сравнить `-Og` и `-Os` на одинаковой конфигурации: board-only Debug 2 745 568 B, board-only Size 2 513 840 B; включить `CONFIG_COMPILER_OPTIMIZATION_SIZE=y` в defaults и исправить warning format-truncation. Minimum heap/largest block на финальной прошивке измерены; длинный контекст, изображения и Telegram отдельно не перепроверялись. | IMPLEMENTED | P2 | VAL-02; HW-02/03 | CONFIG_COMPILER_OPTIMIZATION_SIZE=y в source; исходные числа -Og/-Os и heap исторические, длинный контекст pending. |
| LEG-022 | `[x]` | Закрепить для N16R8 профиль без внешних устройств: отключить Lua-обёртки периферийных шин, внешние сенсоры, audio/camera/IR/LCD/LVGL; сохранить встроенный WS2812, существующий button binding, BLE/Wi-Fi, программные модули, Image/JPEG и обработку входящих изображений LLM. | IMPLEMENTED | P1 | PERF-01; VAL-02; HW-01/02 | Board defaults verified; actual generated selections, native RMT/BLE/Vision require build/device. |
| LEG-023 | `[x]` | Убрать повторное копирование локальных JSON-деревьев контекста и схем инструментов; освобождать значительный запас HTTP response buffer до разбора ответа, сохраняя исходный ответ при отказе уменьшения буфера. | IMPLEMENTED | P2 | PERF-02; VAL-01 | Context ownership, backend JSON lifetime и trim видны в исходниках; полный lifetime suite не rerun. |
| LEG-024 | `[x]` | Выделять Markdown-экспорт Telegram по фактическому размеру и освобождать временные буферы `/help` до отправки; сохранить вывод RU/EN и прежние ограничения. | IMPLEMENTED | P2 | VAL-01; HW-02 | Исторические Telegram host comparisons и source; export/help full suite/board не rerun. |
| LEG-025 | `[x]` | Не пересоздавать существующую историю при OOM, ошибке чтения, разбора или индекса; проверять порядок и непересечение записей. Создавать новую пару файлов только при отсутствии обоих, с exclusive creation. | PARTIAL | P1 | STO-01/02; MEM-V01 | Неразрушающий preflight/creation присутствует; не означает safety после начала записи. |
| LEG-026 | `[x]` | Выделять один scratch buffer для физической compaction до изменения файлов и проверять перемещаемые записи до первой записи. Проверить ошибки выделения и сохранность истории на host fixtures; транзакционную защиту от сбоя питания не заявлять. | PARTIAL | P0 | STO-02; HW-03 | Scratch/preflight реализованы; in-place compaction не recoverable при I/O/power failure. |
| LEG-027 | `[ ]` | На ESP32-S3 N16R8 проверить новый профиль, LED/BLE, Telegram/Web Chat изображения, несколько tool rounds, экспорт и сохранение истории. Профиль, LED/BLE modules, heap и сохранность DATA проверены; изображения, tool rounds, экспорт и physical compaction ещё не проверялись. | BLOCKED | P1 | HW-01/02/03 | Исходные частичные board checks исторические; остальные device tests не выполнены в аудите. |
| LEG-028 | `[x]` | Уточнить диагностику Flash: NVS entries, активный/неактивный OTA, версии и проверенный размер образов, read-only SYSTEM, зарезервированные разделы и полезная ёмкость FATFS. Локальные проверки логики сборщика и представления прошли. | IMPLEMENTED | P2 | UI-01; VAL-02; HW-01 | Status collector/schema реализованы; полный актуальный build и slot diagnostics pending. |
| LEG-029 | `[ ]` | Перед следующей прошивкой пересобрать frontend штатными `pnpm typecheck` и `pnpm build`: в коммите диагностики Flash исходники обновлены, канонический gzip оставлен прежним, ручной подмены bundle нет. Выполнить `node tools/visual-check/storage-contract.mjs`, полную сборку ESP-IDF и реальную проверку обоих OTA-слотов, NVS, SYSTEM и DATA на RU/EN. Измерить задержку однократной проверки резервного образа и убедиться, что во время обычного polling повторного сканирования нет. | BLOCKED | P1 | UI-01; VAL-02; HW-01 | Нужны штатные bundle/build, actual partition/OTA and polling checks; pnpm/SDK/board отсутствуют. |
| LEG-030 | `[x]` | Web UI 2.2.1: общая ширина страниц и отступы, согласованная ширина Chat, полноширинные редакторы Memory, компактные поля, контраст подписей и адаптивные таблицы/диалоги. Убрать двойное открытие файла и нативные подсказки свернутой навигации. Проверены 90 сценариев геометрии на макетах Chromium и дополнительные проверки подсказок, истории и меню. | IMPLEMENTED | P2 | UI-01; VAL-02 | Исторические 90 geometry checks, source review; новый browser run не выполнен. |
| LEG-031 | `[x]` | Выполнить штатные `pnpm typecheck`, `pnpm build` и `review-ui.mjs`: 129/129 проверок, все 13 маршрутов RU/EN, 320/390/768/1280/1920 px, expanded/compact sidebar, login и setup wizard. Обнаружено расхождение встроенного gzip с исходниками; пересобрать bundle и проверить на фактической Web UI плате. | PARTIAL | P1 | UI-01; VAL-02 | 129/129 исторически, не текущий результат; tracked gzip stale. |
| LEG-032 | `[x]` | Повторно проверить шесть коммитов от 09.12.2026 после 08:00 по Риге; исправить выбор модулей со старыми ID, OOM-очистку Chat JSON и строки модели, повторить host/browser/build проверки и подготовить EN/RU README с процедурой обновления без записи DATA. | IMPLEMENTED | P2 | VAL-01/02; HW-01/02 | 2026-12-09-preflash-review.md и README EN/RU документируют пакет; актуальный набор checks не rerun. |
| LEG-033 | `[ ]` | Выполнить [последовательность аппаратных проверок после review](./2026-12-09-preflash-review.md#device-test-sequence): сохранность настроек/файлов, UI, текст/изображения, Telegram-сессии и действия, история/экспорт, автоматизация, LED/BLE, Wi-Fi recovery и показатели памяти. Плату в рамках review не прошивали. | BLOCKED | P1 | HW-01/02/03 | Исходный device test sequence сохранён; нет физической платы. |
| LEG-034 | `[x]` | Сгруппировать навигацию Agent / Device / Settings, перенести часовой пояс в System, а параметры изображений — в AI Models. Сохранить прежние ссылки и черновики настроек. | IMPLEMENTED | P2 | UI-01; VAL-02 | Аудит source routes/aliases, field contracts; actual bundled behavior pending. |
| LEG-035 | `[x]` | Объединить Capability Groups и Lua Modules в Developer. В Memory показывать действующие настройки контекста и зависимость очистки сессий от Telegram gateway. | IMPLEMENTED | P2 | UI-01/05; VAL-02; MEM-V01 | Developer/Memory source и route matrix; runtime/UI consistency pending. |
| LEG-036 | `[ ]` | На ESP32-S3 N16R8 проверить новую сборку, сохранение настроек и их применение после перезапуска, Web Chat Vision и обработку Telegram-фото. Использовать отдельную тестовую сессию. | BLOCKED | P1 | VAL-02; HW-01/02 | Нет актуального firmware build и изолированной device session. |
| LEG-037 | `[x]` | Интегрировать `memory-2.2-context-safety` в `main`, сохранив Web Chat Vision и последующие исправления. Проверены границы истории, успешность завершённого turn, блокировки памяти, LLM/Vision host-тесты и сборка N16R8; проверки на плате остаются отдельной задачей. | IMPLEMENTED | P2 | VAL-01/02; MEM-V01; HW-02/03 | Историческое merge evidence в preflash review, актуальные history/window/worker source; полная integration regression pending. |
| LEG-038 | `[x]` | Сохранить историю обеих линий разработки в `main` и закрепить её как единственную поддерживаемую ветку; дополнительные ветки и PR не создавать. | DONE | P2 | Repository workflow | Исторический consolidation report и действующий AGENTS.md; main policy сохранена. Не означает новый полный ancestry audit. |
| LEG-039 | `[x]` | Memory 2.2, бюджет запроса: активировать существующий `context_target_tokens`, проверять расчётный общий контекст/ответ до HTTP, учитывать инструменты и резерв Vision, ограничивать output без удаления сообщений; RU/EN настройки. Host ASan/UBSan + cJSON пройдены. [Описание](./context-budget.md). | DONE | P2 | PERF-02; MEM-V01; HW-02 | Scoped token-context budget implementation: A2 exact host suite PASS; physical estimator отдельный PERF-02. |
| LEG-040 | `[x]` | Memory 2.2, исходники: адаптивное окно полных turn, инкрементальные LLM summaries, два SHA-256 checkpoint-слота, fallback и повторная проверка покрытия, RU/EN настройки. Изолированные host-тесты checkpoint пройдены. [Описание](./session-summary.md). | PARTIAL | P2 | MEM-01/02; MEM-V01 | Codec/window/summary source реализованы, A3 exact checkpoint suite PASS; два открытых ограничения воспроизведены. |
| LEG-041 | `[ ]` | Memory 2.2: штатная сборка UI/ESP-IDF, полные регрессии worker, проверка фактического summary, cancellation и нагрузки на N16R8. | BLOCKED | P1 | MEM-V01; VAL-01/02; HW-03 | Full worker/build/runtime отсутствуют. |
| LEG-042 | `[x]` | Backup & Restore, этап 1: `tools/data_backup.py` — полный/выборочный экспорт DATA на компьютер, manifest + SHA-256, повторное чтение, проверка и восстановление в новый локальный каталог. 17 host-тестов. [Инструкция](./data-backup.md). | DONE | P2 | RESTORE-01; BKP-G1 | Только offline stage 1: 17/17 host tests recorded in audit; не атомарный live snapshot. |
| LEG-043 | `[x]` | Backup & Restore, этап 2a: `tools/data_restore.py` — проверяемый offline-план восстановления целых корней поверх полной текущей копии, список добавлений/замен/удалений, оценка места с учётом кластеров и каталогов, подтверждение ID плана и повторная проверка восстановленного локального дерева. 16 host-тестов. [Инструкция](./data-backup.md). | DONE | P2 | RESTORE-01; BKP-G2/G3 | Только offline stage 2a: 16/16 host tests recorded; actual device restore не входит. |
| LEG-044 | `[ ]` | Backup & Restore, этап 2b: интеграция в Storage & Files, режим обслуживания с блокировкой всех DATA writers, интеграция проверенного offline-плана в процедуру восстановления устройства, проверка фактического места, безопасная staging/commit/recovery и reload. Проверить на отдельной тестовой DATA; NVS отдельно и только с явным согласованием. Не использовать обычный upload для live restore. | BLOCKED | P1 | RESTORE-01 | Live restore не реализован как подтверждённый безопасный процесс; writer fence/capacity/schema/board gates. |
| LEG-045 | `[x]` | Storage Safety: выделять буфер HTTP upload до открытия существующего файла с `wb`; host OOM regression пройден. Это не транзакционный upload/restore. | IMPLEMENTED | P1 | STO-01; VAL-01 | Pre-open scratch allocation source подтверждена; historical OOM regression; post-open destructive path отдельно STO-01. |
| LEG-046 | `[x]` | Storage inventory: read-only отчёт по корням DATA и inbox из проверенной резервной копии, без эвристической классификации файлов и удаления. | IMPLEMENTED | P2 | RESTORE-01; STO-03 | Исторический read-only inventory; no user DATA inspected в A4, повторная классификация не делается. |
| LEG-047 | `[ ]` | Storage Lifecycle: durable ownership и active/queued/history/retry references, независимая от Telegram очистка только подтверждённых временных файлов, preview/save, TTL и защита при OOM/сбое питания. Старые и повреждённые записи не удалять по имени. | PARTIAL | P1 | STO-03; RESTORE-01 | Attachment identity/ownership, cleanup preview/TTL остаются незавершёнными; no deletion by name/age. |
| LEG-048 | `[x]` | Automation Integration, первый этап: встроенный `scheduled_task` направляет новые обычные задачи в `automation_draft` с подтверждением; legacy Scheduler сохранён. Исправить жизненный цикл JSON, коллизии draft ID, владельца отмены/подтверждения и пути draft-файлов. Фокусные host-регрессии пройдены. | PARTIAL | P1 | AUTO-03/04/06; MIG-01; VAL-01 | Bundled scheduled_task/draft source существует; host repro AUTO-04 и gaps policy/preview; legacy остаётся. |
| LEG-049 | `[ ]` | Собрать ESP-IDF и проверить создание/подтверждение/отмену draft из Telegram и Web Chat, отсутствие дублирования legacy расписаний, выполнение и delivery history. Проверить приоритет bundled skill над старыми копиями без перезаписи пользовательских Skills. Для миграции существующих расписаний нужен dry-run и отдельное подтверждение. | BLOCKED | P1 | VAL-01/02; HW-03; MIG-01 | Требуются full draft/runtime/board, checksum/approved migration legacy/Skills. |
| LEG-050 | `[ ]` | Knowledge Base: загрузка документов и извлечение текста в браузере. | TODO | P3 | KB-01 | Отдельная future feature, не считать реализованной. |
| LEG-051 | `[x]` | RGB Status Indicator, исходники: Settings → System, OFF по умолчанию, ручной RGB, автоматическая палитра и яркость. Один новый совместимый NVS-ключ; существующий Status sampler, общий реестр GPIO38, без дополнительной задачи. Host-проверки C и TS codec пройдены. [Описание](./status-indicator.md). | PARTIAL | P1 | RGB-01/02/03; UI-01; HW-01 | C/TS host results recorded, driver recovery/boot/lease defects открыты; no board. |
| LEG-052 | `[ ]` | RGB Status Indicator: штатно пересобрать frontend и прошивку; проверить сохранение, физический LED, короткие/длинные стадии, Wi-Fi recovery, конфликт Lua, OFF и освобождение GPIO. Аппаратной проверки пока нет. | BLOCKED | P1 | RGB-01/02/03; VAL-02; HW-01 | Physical LED, Wi-Fi, Lua conflict and actual bundle/firmware pending. |
| LEG-053 | `[x]` | MCP Management, этап 1: boot-time allowlist origin/endpoint/tool, list-only и default deny, строгий JSON, ограничение discovery, bypass HTTP reuse, запрет auto-redirect, RU/EN настройки. Host-проверки C/cJSON пройдены. [Описание](./mcp-management.md). | PARTIAL | P1 | MCP-01/02/03; MCP-04; VAL-01 | Phase 1 source and scoped host tests; real SDK and known contract defects still open. |
| LEG-054 | `[ ]` | MCP Management, этап 2: полная сборка, проверка HTTP/TLS/mDNS реального SDK и сохранения прав, отдельный UI connection test; credential storage и поддерживаемая аутентификация только после проверки SDK. Не добавлять неподтверждённые транспорты. | BLOCKED | P1 | MCP-04 | Phase 2 requires resolved actual SDK/TLS/mDNS/auth/connection test; no unsupported transports. |
| LEG-055 | `[ ]` | Голосовые сообщения через ту же модель OpenCode Go: дождаться объявленной поддержки audio у `deepseek-v4.1-flash`, затем проверить контракт передачи файла. На 09.12.2026 каталог Go объявляет только text и image; отдельный транскрибатор не добавлять. | BLOCKED | P3 | AUDIO-01 | Исторический catalog 09.12 text/image; новая проверка provider support не выполнялась; no STT/model switch. |
| LEG-056 | `[ ]` | OpenCode Go Usage Manager (последний приоритет). | TODO | P3 | USAGE-01 | Последний приоритет; отдельная feature. |
| LEG-057 | `[x]` | Закреплять сессию до очереди и скачивания вложений; проверять принадлежность сессии чату и её публичный ID, включая удаление и повторное создание alias. | IMPLEMENTED | P2 | STO-03; VAL-01; HW-02 | cap_im_tg.c captured session/catalog identity source; historical host ingress checks, current full suite not rerun. |
| LEG-058 | `[x]` | Добавлять ограниченную UTF-8 цитату для текстового Reply, сохраняя полный новый текст и текущую сессию. | IMPLEMENTED | P2 | VAL-01; HW-02 | telegram-integration.md December source/review contract; full Reply fixture/board pending. |
| LEG-059 | `[x]` | Привязать Retry/Continue к сохранённому сообщению и сессии; убрать 511-байтовое усечение Retry, закреплять подтверждение за исходным запросом. | IMPLEMENTED | P1 | CORE-01/02/03; VAL-01; HW-02 | Historical Retry/Continue request/session binding; current runtime and uncertain replay gates pending. |
| LEG-060 | `[x]` | Исправить разбор существующих `cfm:<token>` подтверждений и защитить Stop от устаревших кнопок и повторного использования run id после перезагрузки. | IMPLEMENTED | P1 | CORE-01; SEC-05; VAL-01; HW-02 | Historical stale callback/run identity checks; current callback/runtime tests not rerun. |
| LEG-061 | `[x]` | Добавить `/resend` без вызова LLM и инструментов; различать повтор вычисления и повтор доставки. | IMPLEMENTED | P2 | CORE-02; AUTO-05; VAL-01; HW-02 | Historical resend no LLM/tool path; delivery outcome distinct, full Telegram suite pending. |
| LEG-062 | `[x]` | Проверять `ok` в JSON-ответах Bot API, ограничить повтор явным 429 с коротким `retry_after`, не повторять неоднозначные сетевые ошибки. | IMPLEMENTED | P1 | AUTO-05; VAL-01; HW-02 | Lower-level Bot API bounded 429/rejection handling source; Automation Manager outer retry separate AUTO-05; actual transport unverified. |
| LEG-063 | `[ ]` | На ESP32-S3 N16R8 проверить новый Telegram-пакет: смену сессии во время скачивания, Reply, Retry/Continue/Stop, `/resend`, разрыв Wi-Fi и восстановление связи. Замерить minimum heap, largest free block и длительность обработки; использовать отчёт XIP текущей сборки. Рост reservation на 128 КиБ и сокращение суммарного бюджета на 70 064 байта относятся к промежуточному коммиту `c9aa25a`, до оптимизации XIP. Аппаратная проверка не выполнена. | BLOCKED | P1 | VAL-01/02; HW-02/03 | Платы нет; промежуточные XIP numbers не применять к новой сборке; preserved full device test scope. |

### Final readiness assessment

**Decision: NO-GO for a new stable general release.** This is an engineering assessment at the pinned source/recorded evidence level, not a certification, hardware failure rate, or assertion that an installed older firmware is defective in all scenarios.

- 41 tracked records: 2 P0 / 22 P1 / 17 P2. 40 specific confirmed source/artifact/host contract defects or limitations, and one explicit integration/feature gate (MCP-04). There are 17 host/tool/helper reproductions and 1 verified tracked artifact; 22 source-level findings, plus 1 integration gate. Conditional reachability is preserved. No new board-level incident or independently tested production fix is claimed.
- Critical data-safety gates: STO-01 and STO-02. Do not enable automatic cleanup or live restore before ownership, recovery and writer-fence contracts are verified. Preserve original data and actual partition geometry.
- Critical runtime and policy gates: CORE-01/02/03/06, AUTO-03/04, SEC-03. PERF-01 must precede an authoritative target build; UI-01 must be closed by the final native frontend build and embedding check. All other P1 defects relevant to the maintained feature scope require closure or an explicit owner-approved scoped release limitation, not implicit removal of functionality.
- MCP-04 is a real SDK/phase 2 gate, not evidence of a proved SDK vulnerability. MCP-01…03 are separate scoped implementation findings. Live restore (BKP-G1/G2/G3, RESTORE-01) and legacy migration (MIG-01) require their own proven prerequisites and explicit approval. Do not silently add an alternate model, STT, new permanent task, partition change, or data deletion.
- VAL-01, VAL-02 and relevant HW-01…03 gates must pass for release sign-off. Without current generated config, exact embedded artifact, full dependency/toolchain tests and controlled board validation, historical success counts cannot authorize flashing or a stable release.

The following 1–10 ratings are a qualitative reviewer rubric chosen in A4, with explicit weights (not measured percentages or issue-count conversion). 1 = critical/absent contract, 5 = implemented with material risk/validation gaps, 10 = robust implementation with comprehensive applicable current validation. The overall weighted score is 5.05/10 (rounded 5.1/10). Release readiness is scored separately at 3/10; the P0/P1 release gates are vetoes, regardless of the aggregate.

| Area | Score /10 | Weight % | Basis |
| --- | --- | --- | --- |
| Architecture | 8 | 15 | Clear modular core/capability/router design, logical roots, reusable runtimes; cross-component lifecycle and writer boundary not yet unified. |
| Implemented functionality | 7 | 10 | Substantial Web/Telegram, memory, automation, diagnostics, offline backup, RGB and MCP phase 1 source; scope-specific checks only. |
| Data integrity | 3 | 20 | Two P0 publication/generation risks, unsafe paths under failure and unproven writer fence. |
| Runtime reliability | 4 | 15 | Cancellation, replay, manager/core teardown, durable execution/delivery and partial-result gaps. |
| Security | 5 | 15 | Existing auth/origin/identity/local policy checks, but inconsistent automation authorization, config and lifecycle contracts; trusted LAN only. |
| Resource efficiency | 6 | 10 | Historical matched optimization, explicit bounds and diagnostics; current SDK/ELF and real peak heap unknown; PERF-01/02 remain. |
| Web UI / UX | 6 | 5 | Source route/localization/contracts broadly implemented; stale embedded artifact and actual browser/device regression pending. |
| Validation / release readiness | 3 | 10 | Useful isolated host evidence, but no current full build or board validation and critical findings open. |

### Implementation sequence and next package

First implementation task: **STO-01** only. Establish a recoverable, fault-injectable single-file publication primitive and migrate its scoped callers with explicit ownership. Preserve the prior readable file on a failed overwrite; verify previous/new contents and cleanup under controlled injected disconnect/ENOSPC/write/close/sync/rename errors. Do not assume FATFS rename or fsync alone proves power-loss atomicity. Use temporary files and synthetic data; actual FATFS recovery needs target validation. Do not start STO-02 or live restore in the same commit.

The ordered roadmap is maintained in [TODO.md](../../TODO.md#очерёдность-исправлений). It includes all 41 finding IDs, with separate follow-up IDs for requirements and gates. PERF-01 precedes an authoritative target build; UI-01 remains the final UI package. Core outcome/teardown, authorization, NVS and automation contracts are explicitly ordered before enabling migration or live restore. Keep individual commits and tests; coordinated pairs are not a mandate for a monolithic patch.

### A4 validation and documentation reconciliation

- Re-read the pinned TODO, report/matrix, repository guidance, README pair, Automation Manager design/progress, source files supporting the scoped reconciliation (board tree, model catalog, WebIM receipts, BLE presence, memory Top-8 constants, automation limits/misfire paths). The site source tree contains 41 English content files and no other language directory; the EN/RU interface and README pair remain supported. The outdated docs guidance is corrected accordingly, without restoring a removed locale.
- Documentation reconciliation covers incremental Memory 2.2 summaries and Automation Manager per-request output limits, per-task tools, bounded retries and run_once recovery. Preserve experimental misfire and unsafe/uncertain outcome findings; prior device checks stay explicitly historical. Clarify that per-file journal mechanisms and direct non-LLM tool restrictions do not prove global durability/authorization.
- Programmatic document consistency checks: exact pre-A4 blob identities; 63 original items and 47/16 counts; one-to-one 63-entry ledger; all 41 unique finding IDs in the active roadmap, priorities matched to the matrix, no repeated primary task ID; non-finding gates separately tracked; 100% score weight sum. The initial local metadata validation rejected the alphanumeric MEM-V01 gate ID because the checker accepted only numeric suffixes; corrected the checker and reran validation before staging. No production code, generated bundle, tests, Flash layout, settings, DATA or device changed.
- Current environment rechecked: git ls-remote failed DNS resolution for github.com; IDF_PATH unset, idf.py and pnpm absent. No full checkout, generated sdkconfig/ELF, docs build/check:doc-lines, frontend build/typecheck, full native/backend or hardware tests in A4. Do not claim a fresh PASS for these. Earlier scoped results remain as recorded. Exhaustive DATA writer coverage is still not established.
- The independent audit is **complete in the available evidence scope**; implementation, remaining integration/build/hardware validation and release approval are not complete. The next code commit addresses STO-01; update the corresponding ID only after actual tests and a reviewed diff.


## Implementation progress — after the audit

The original 41-ID inventory, evidence classification and readiness assessment above describe the pre-fix audit. Implementation notes below track later scoped fixes; they do not retroactively change the baseline or approve a release.

### STO-01.1 — staged publication and HTTP upload

Status: PARTIAL (STO-01 remains P0). Parent: `3b545abb30e00281da232f7436ebe791d5b5c71b`. This first scoped implementation replaces the destructive destination-truncating HTTP upload path and the remove-and-retry fallback in the existing shared file-write helper. It does not claim that all DATA writers have been migrated.

- Added opaque begin/write/commit/abort transaction API in the existing claw_utils component. All path allocations precede filesystem mutation; exclusive mkdir of `<target>.claw-txn` and O_CREAT|O_EXCL protect the stage among cooperating users of this API. Existing directories/files at the transaction name are not adopted or deleted. Stage `new` is written with bounded streaming, then fflush, fsync, fclose and exact size checks precede publication.
- Existing regular-file destination is renamed to `old` in the owned transaction directory, not removed. Then the staged file is renamed into the absent destination. Check the original/backup and new size; rollback to an absent target on a failed publication where possible. If either rename is ambiguous, rollback fails, or the final verification fails, retain recovery material and return an error; subsequent attempts refuse the existing transaction directory. On successful verified publication, failure to remove backup/directory is logged and retained instead of reporting a false failed write. No automatic replay.
- HTTP upload uses this helper and the existing bounded scratch allocation, keeps authentication, upload-size limit, path resolution and success JSON unchanged. A disconnected request or stage I/O error cannot truncate the old destination. Existing callers of claw_utils_file_write_atomic inherit the safer publication contract. Explicit claw_utils dependency added to the HTTP component.
- Source checked against ESP-IDF v5.5.3 `components/fatfs/vfs/vfs_fat.c`: fat_mode_conv maps O_CREAT|O_EXCL to FA_CREATE_NEW; vfs_fat_rename calls f_rename and propagates errors; vfs_fat_fsync calls f_sync. This is inspection of the reference SDK tag, not a local resolved SDK build.

Independent verification: `CC=clang ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 python3 tools/tests/automation_drafts/run_tests.py --upload-only --sanitize`, then the same command with CC=gcc. Both PASS (all five test groups); Python runner syntax check also passed. The existing runner now supports upload-only without cJSON and compiles the entire production claw_utils_file.c plus the exact extracted files_upload_handler. Native host files and linker fault hooks are used, not a substituted implementation. The full draft suite was not rerun (cJSON source unavailable). The host compiler used warnings-as-errors and ASan/UBSan with leak detection. Test groups: scratch/transaction allocation, exclusive open/fdopen failures, mid-stream disconnect, short write/ENOSPC, flush/fsync/fclose errors; successful replacement/new/empty upload, size/directory rejection; collision/foreign content preservation, exclusive ownership, helper errors; FAT-style no-overwrite rename, first/second rename and rollback errors, ambiguous success with error, final stat failure and cleanup failure; child-process exit immediately after each of the two rename boundaries. Asserted original/new bytes and retained recovery files, not only return codes. The test hook rejects any unlink of the live destination. Exact source/header/test runner/test harness blobs match the locally tested bytes; handler excerpt blob `3accd0a071bfa3da1c26083cadfb62ecbbb42b1b` matches the tested function. A staging-only first header blob lacked one SPDX comment separator line; corrected it and verified the exact tested Git blob before constructing the tree. No branch update occurred during that mismatch.

Resource trade-off: one additional directory and staged replacement file temporarily; old content is renamed, not copied. Heap allocation is bounded by four path strings in one transaction object plus existing stream/receive buffers. Actual Flash write amplification, FATFS directory overhead and target runtime latency/heap were not measured. On low space the write fails before publication where possible. Names near filesystem limits can be rejected; suffix paths may exceed the ordinary file API path limit, so recovery may require offline tools. No permanent task or dependency on a new external library.

**Recovery limitations:** the per-target directory coordinates only callers of this helper; other VFS writers, file aliasing, mutable directories and attachment references are not fenced (STO-03/RESTORE-01). There is a transient absent destination between the two rename calls. Process-exit fixtures prove retained bytes under ordinary host rename semantics, not FATFS metadata atomicity under real power loss. Interrupted/uncertain transactions deliberately remain blocked, with the old/new artifacts where the filesystem retained them. No automatic reboot recovery, name-based deletion, checksum manifest or full writer barrier is introduced. Before resolving a retained directory, quiesce writers, take a verified backup and independently inspect/verify the intended target and both candidate versions; do not treat a directory suffix alone as ownership proof. No destructive recovery against live user data is authorized here.

Remaining STO-01 scope: cap_files copy/write/move (including failed source unlink), Lua storage write and other native module writers, HTTP save_path, attachment buffer/download, boot recovery, session maps and other direct or unchecked publication paths. Reuse the helper only after reviewing their contracts and add dedicated regression tests. STO-04 and STO-02 remain distinct. Extend explicit restart recovery under proven ownership and validate actual FATFS fault/power-loss behavior on disposable data before closing STO-01. Current environment: direct git checkout still fails DNS; ESP-IDF/idf.py/pnpm and device unavailable. Full firmware build, actual SDK/FATFS integration, full draft/native suites, docs site build, resource measurements and device tests were not performed. No generated bundle, board profile, partition, settings, DATA/NVS or hardware was changed.


### STO-01.2 — file capability write, copy and move

Status: PARTIAL (STO-01 remains P0). Parent: `563190bf35f08376495914ca72ce56d4c4be325b`. Migrated the existing cap_files write/copy/move operations to the shared publication contract introduced in STO-01.1. No change to capability IDs, schemas, group flags, root authorization, or read/delete/list implementation.

- write_file uses the staged writer. It preserves empty-file support and creates missing parents as before. On errors it reports an unconfirmed outcome rather than success and advises inspection of recovery files before retry.
- copy_file opens the source read-only; a bounded 1 KiB heap scratch allocation replaces its former 1 KiB stack array. Validates source length with fstat before and after the stream, detects read/no-progress/length errors, checks source close, and only then commits the destination using checked stage flush/sync/close and size. Copies from read-only SYSTEM to writable DATA remain allowed. Existing destination is never unlinked on a copy error.
- move_file requires both endpoints in writable DATA as before. Shared publication now also supports a recoverable same-filesystem rename: acquire source and destination transaction directories exclusively, rename an existing destination into its owned backup, recheck source and absent destination, then transfer the source name with rename. No live source or destination unlink, no duplicate payload copy. If the second rename fails and the source is still present at its expected length and the destination is absent, restore the previous destination. On uncertain publication/rollback/verification, retain recovery material and both transaction directories; on a committed move with failed backup cleanup, retain the destination backup and report success, not an unsafe retry.
- Intentional safety trade-off: a cross-filesystem EXDEV or other rename failure no longer triggers automatic copy+delete. Both ordinary writable paths resolve to the one DATA root; exceptional cross-volume paths are refused. A deliberate separate copy/verification/delete workflow is required for such a move. Do not retry an uncertain move without inspecting both endpoints. Exact identical paths, conflicting transaction directories and an emulated short-name alias are rejected safely. This is not a general proof of path identity against external writers.

Validation, 10 December 2026: Clang 17.0.0 and GCC 14.2.0 with -Wall -Wextra -Werror, AddressSanitizer, UndefinedBehaviorSanitizer and leak detection. Both compilers passed all six new test groups and all five existing HTTP upload groups (22 group-pass executions across the two suites/compilers; groups contain multiple assertions). Commands from repository root:

```bash
CC=clang ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 python3 tools/tests/file_capability_writes/run_tests.py --sanitize
CC=clang ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 python3 tools/tests/automation_drafts/run_tests.py --upload-only --sanitize
# Repeated both with CC=gcc.
```

The new Linux host runner compiles the entire actual claw_utils_file.c, exact extracted cap_files functions including root matching and validation, and uses the installed real libcjson.so.1 via public API declarations (or accepts an SDK cJSON source directory). No simulated cJSON parser. Fixtures assert byte identity, source/destination/recovery-file existence, and absence of destructive live-file unlink: write OOM/short write/ENOSPC/flush/sync/close/rename; binary/empty/new copy, midstream read errors, length changes, source-close failure, destination failure and rollback; move to existing/missing destination, EXDEV, first/second rename failures, failed rollback, ambiguous rename, final stat failure and backup-cleanup failure; conflicting/foreign transaction dirs, identical/lexically aliased names, emulated FAT short-name alias; SYSTEM read-only boundaries, missing source and directory rejection; process exit after both rename boundaries. Python runner syntax check passed. The existing upload runner was rerun because it exercises the same helper. The first local editing script stopped on an incorrect pre-edit marker-count assertion before writing anything; corrected it and ran the real regression suites. Exact tested helper/header/runner/test blobs verified against Git object IDs; all four changed capability function excerpts separately matched Git blob hashes; unchanged path/root helpers matched pinned excerpt fingerprints. Test-only extraction tree is not a full native SDK integration or firmware build.

Resource trade-off: 1 KiB bounded heap copy buffer instead of task stack; shared transaction allocations bounded by path lengths; move may hold two transaction objects/directories, with no second complete source copy. No new task, dependency library, profile or flash layout change. Actual heap/PSRAM, directory metadata cost and write latency remain unmeasured.

Remaining gates: ordinary host process interruption is not FATFS power-loss validation, and size checks are not a checksum of concurrent file content. Same-size mutation, non-cooperating writers, recovery-artifact protection and complete source identity still depend on STO-03 and writer fencing. On uncertainty there is deliberately no automatic recovery or removal of retained transaction dirs; quiesce writers and verify backup/target/source before explicit recovery. Unmigrated Lua storage, HTTP save_path, attachment, boot recovery, session maps and other writers remain in STO-01. Separate follow-up packages with dedicated tests. No current ESP-IDF build (idf.py/IDF_PATH unavailable, direct git checkout DNS failed), pnpm/docs build, full automation draft tests or actual device validation. No real DATA/NVS, credentials, SYSTEM, firmware bundle or device touched. Documentation updated to describe actual cap_files tool IDs and DATA/SYSTEM boundaries, with no stale copy+delete guarantee.


### STO-01.3 — Lua Storage and HTTP save_path

Status: PARTIAL (STO-01 remains P0). Parent: `04e455fe5140bf6701343afbfcdeebcfe08d2448`. The existing shared staged publication implementation is unchanged. This package migrates two direct writer entry points and updates their CMake dependencies and user/agent documentation.

- Lua storage.write_file passes the exact Lua string length (including binary NUL content) to claw_utils_file_write_atomic, preserving success=true and error-via-Lua conventions. Reject a NUL in the path rather than silently truncating it. No parent auto-creation or change to the existing general storage module access policy. Other Lua io/native writes, delete, rename and package-level operations are not covered by this change.
- HTTP save_path owns one transaction instead of a predictable, truncating path.tmp. Its input JSON remains alive until the output path is no longer needed, removing the redundant saved-path copy. No direct unlink/rename of the destination in the capability. SDK init/method/header/body/cleanup failures abort the transaction. ON_DATA records sticky file-write errors and size-limit violations; a callback error ignored by the transport cannot turn into a successful commit. Redirect and authentication challenge bodies are excluded from file bytes. A blocked or failed redirection is sticky for file mode.
- Intentional safety contract change: GET file mode publishes only a final HTTP 200 with a complete body. Other body-bearing methods accept complete final 2xx except 206; HEAD plus save_path is refused before staging/network I/O. Empty successful bodies are allowed where the contract permits. Over-limit responses, non-eligible statuses, transport failure, or SDK-reported incomplete data fail without publishing a partial/error body. Non-chunked responses must also match the reported content length. Return the existing plain-text saved-path format only after the transaction commit succeeds; publication uncertainty advises explicit recovery rather than retry. Text mode retains its HTTP status/body and truncation format (SDK configuration/cleanup errors are now checked). No new network permissions, retries or transport dependencies.
- SDK reference source review: ESP-IDF v5.5.3 esp_http_client.c http_on_headers_complete assigns status before http_on_body dispatch; http_on_body discards the ON_DATA event callback's return code. esp_http_client_is_complete_data_received verifies processed length or chunk completion; perform can loop after redirect/auth. This motivates sticky failure and final verification, but the actual resolved SDK integration and wire behavior still need testing.
- Reviewed the bundled Skills Lab and App Store HTTP download consumers. Both already stop on a non-OK capability result before their legacy status/truncation cleanup branches; GET file-mode success remains HTTP 200 and never truncated. These consumers are not changed in this package. The separate explicit remove+rename of App Store cache files, direct Lua I/O, arbitrary user scripts, attachment/boot/session writers and storage-wide ownership/authorization remain open. No new path sandbox is claimed for Lua storage or HTTP save_path; callers still must resolve the intended authorized DATA destination and avoid concurrent mutation.

Independent host verification, 10 December 2026: Clang 17.0.0 and GCC 14.2.0 with -Wall -Wextra -Werror, AddressSanitizer, UndefinedBehaviorSanitizer and leak detection. The new suite passed all five groups on each compiler, and the previous six file-capability and five HTTP-upload groups passed again on each (32 group-pass executions across three suites/two compilers; groups contain multiple assertions). Commands from the repository root:

```bash
CC=clang ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 python3 tools/tests/storage_stream_writes/run_tests.py --sanitize
CC=clang ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 python3 tools/tests/file_capability_writes/run_tests.py --sanitize
CC=clang ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 python3 tools/tests/automation_drafts/run_tests.py --upload-only --sanitize
# Repeated all three with CC=gcc.
```

The new Linux host suite compiles the entire actual shared helper, the HTTP production declarations and functions (including real allowlist/redirect-host matching, event callback and execute), and the actual Lua write function. Uses installed real libcjson.so.1 and liblua5.4.so.0 via public API declarations; Lua errors are exercised through lua_pcallk. Only the HTTP SDK and I/O failure seams are mocked; no real network request. Checks byte contents, original/recovery names and absence of destructive live-target unlink: successful binary/new/empty/chunked downloads and POST 201; incomplete transport and length mismatch, over-limit, 206/404/500/GET 201 and HEAD rejection; redirect/auth body exclusion, blocked/failed redirect, HTTP setup/cleanup failures and text-mode status/truncation; allocation/open/fdopen/ENOSPC, ignored callback error and no later writes, flush/sync/close/rename rollback and retained collision; Lua binary/empty, NUL path and I/O failures. Existing unrelated path.tmp fixture is preserved. Python runner syntax check passed. The first connector transformation script had a JavaScript quoting error and performed no writes; corrected it before staging. Local HTTP excerpt initially missed one blank line; exact Git hash verified after correction, before running tests. Verified exact tested HTTP excerpt blob f920f6bee2764944ab9bf99f983b369e5e8ad8ca (21,927 bytes), Lua write function blob 68fcca284ebff00cca38e1e6703e280f91f6f1eb, unchanged helper/header and both new host test file blobs. Complete candidate source files are preserved from the pinned base outside the intended changes. 

Resource impact: staged replacement temporarily requires new payload space plus transaction directory metadata; no second full RAM copy, no new permanent task, no new external library in firmware. Removed one redundant saved-path copy and legacy temp-path allocation in HTTP file mode, added two boolean state flags plus the shared transaction allocation. Actual target heap, code size and Flash latency are not measured.

Limitations: direct git checkout again failed DNS; idf.py and pnpm unavailable and IDF_PATH unset. No current ESP-IDF build, docs/site build, real HTTP/TLS integration, actual FATFS power-loss testing, full automation draft tests or physical board tests. The prior P0 release gate stays open. No automatic recovery or deletion of uncertain artifacts. Next scoped package: attachment buffer/download, then boot recovery and remaining writer entry points. No generated bundle, board profile, partition, settings, DATA/NVS or hardware changed.


### STO-01.4 — attachment storage and downloads

Status: PARTIAL (STO-01 remains P0). Parent: `0091ed6eb345180ce093fb1e44bf8c244a07071e`. This package migrates the attachment buffer writer and URL downloader to the existing shared staged publication component, preserving Telegram's create-only destination contract. No changes to Telegram session selection, PhotoSize choice, queue, retry count, Vision, event delivery or successful-photo cleanup.

- Added claw_utils_file_txn_begin_new. It acquires the same exclusive transaction directory, requires an absent destination before opening its stage, rechecks absence at publication, and never backs up or replaces an existing target in create-only mode. Stage mode 0600 preserves the original download open mode; the existing replace mode and move API are retained. The final rename relies on non-replacing FATFS f_rename or cooperating writers. This is not a portable no-clobber primitive against an unrelated writer on POSIX. If an external creator appears before publication, abort only the owned stage; if it appears at the FAT-style rename or the namespace outcome is uncertain, retain recovery material. Existing transaction directories are not adopted or automatically removed.
- The URL downloader writes only to the owned stage; the final path does not exist until successful publication. Final nonempty HTTP 200, SDK completeness and fixed Content-Length parity (when not chunked), sticky write/size flags, and client cleanup are checked before the common flush/sync/close/size/rename checks. Exclude intermediate redirect/authentication bodies. Preserve the existing transport configuration and certificate bundle; no new endpoint, credential, retry or redirect policy. Only a proven size-limit overflow returns ESP_ERR_INVALID_SIZE, preserving the existing bounded smaller-PhotoSize fallback in cap_im_tg_save_attachment; unrelated failures do not trigger it. Return committed byte count only on success and zero on failure.
- The buffer writer retains its previous create/replace semantics, but now uses claw_utils_file_write_atomic, including zero-length writes and explicit binary length. Parent directory checks reject truncated paths and non-directory/error states rather than reporting success on arbitrary EEXIST. The existing cap_im_platform CMake dependency on claw_utils already provides the helper; no dependency edit required.
- Reviewed the pinned Telegram caller: on download failure it exits or retries only for ESP_ERR_INVALID_SIZE, and builds the saved attachment payload/forwards it only after successful download. The existing consumed-photo removal follows successful Vision handoff; the failed-download path does not delete a competing destination. The Web Chat upload already uses STO-01.1. GitHub code search did not return reliable matches for these private-repository symbols (even the known Telegram call was absent), so no exhaustive caller inventory or new authorization/ownership guarantee is asserted.

Validation, 10 December 2026: Clang 17.0.0 and GCC 14.2.0, -Wall -Wextra -Werror, AddressSanitizer, UndefinedBehaviorSanitizer and leak detection. New six attachment groups PASS on both compilers. Reran the five storage stream, six file capability and five HTTP upload groups on each compiler: 44 group-pass executions across four suites/two compilers (groups contain multiple assertions). Commands from repository root:

```bash
CC=clang ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 python3 tools/tests/attachment_writes/run_tests.py --sanitize
CC=clang ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 python3 tools/tests/storage_stream_writes/run_tests.py --sanitize
CC=clang ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 python3 tools/tests/file_capability_writes/run_tests.py --sanitize
CC=clang ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 python3 tools/tests/automation_drafts/run_tests.py --upload-only --sanitize
# Repeated all four with CC=gcc.
```

The new runner compiles the entire actual shared helper and exact extracted attachment storage declarations and five functions. Native files and linker fault hooks emulate FAT-style non-replacing rename and SDK HTTP events (including ignored ON_DATA return codes); no network traffic. Tests assert actual contents, no live-target unlink, target absence during streaming, complete fixed-length/chunked bytes, intermediate-body exclusion, existing-file and foreign transaction rejection, smaller retry after limit overflow, empty/incomplete/206/404/500/transport/cleanup errors, OOM/open/fdopen/ENOSPC/sticky-write/flush/sync/close/rename faults, rival creation before commit and at modeled FAT rename, ambiguous rename, child-process exits during receipt and after publication, buffer replacement/rollback and parent path validation. The first excerpt comparison detected one missing blank line; corrected it and verified exact Git blob before executing tests. GCC initially rejected a misleadingly indented test cleanup line under -Werror; corrected it, strengthened the size-limit retry fixture, then reran all suites on both compilers. Python syntax check passed. The candidate shared helper and header match tested Git blobs 96359638e043466c81419b5f5494393321799a89 and f1c23b4296ca98ca707b009d64306586455266ee. The attachment excerpt matches blob 3f0c6859344dd16c74f730bddde310f50e2f6304 (7291 bytes); new test runner and C fixture match their local tested hashes. The candidate complete attachment source preserves all unrelated functions.

Resource trade-off: one adjacent transaction directory and staged payload, not a second full attachment in RAM or an extra permanent task. Download buffers, maximum file limits, timeout and scheduling are unchanged. Replacement of a buffer needs temporary space for the new contents while preserving the original. Actual target heap, code size, directory metadata overhead and Flash latency are not measured.

Limitations: neither the native SDK nor actual FATFS power-loss behavior has been validated. A child process exit on host proves namespace retention in that fixture, not physical Flash durability. Non-cooperating writers and arbitrary POSIX rename races remain outside the helper's scoped ownership; no automatic recovery, cleanup of uncertain artifacts or durable attachment identity across queue/history/retry paths (STO-03). The downloader refuses an existing filename; no filename-based migration/deletion. Direct git checkout failed DNS; idf.py and pnpm unavailable and IDF_PATH unset. Full ESP-IDF build, docs/site build, real HTTP/TLS/Telegram integration, full ingress/automation draft suites and physical tests remain unexecuted in this package. No real attachment, DATA, NVS, SYSTEM, generated bundle, profile or device changed. Next scoped package: boot recovery and remaining direct publication paths; keep STO-01 P0 open until actual recovery contract and relevant FATFS validation are established.


### STO-01.5 — boot seed publication

Status: PARTIAL (STO-01 remains P0). Parent: `f68dda17bf41ffd1aae736cdbc413d6db3b0b776`. This scoped package replaces the direct destination-truncating boot copy in application/edge_agent/main/app_fs.c. The checked-in SYSTEM recovery tree currently contains five files: three memory profile seeds, router rules and scheduler definitions. The change applies to the actual active DATA mount (flash or SD), not a hard-coded reusable path. No change to those seeds, the mount configuration, flash partition layout, boot ordering or live restoration behavior.

- The boot recovery copy opens SYSTEM read-only, checks source type/size with fstat before and after bounded streaming, checks read error/no-progress/length mismatch and source close, and uses the existing create-only staged transaction writer. New DATA seeds become visible only after the stage passes flush, fsync, close, size and FAT-style rename checks. Existing regular files are preserved even when empty or corrupt; conflicts with an existing nonmatching file type are reported, not overwritten. A competing destination or pre-existing transaction directory is not adopted or deleted.
- Distinguish ENOENT from other stat/open errors. Only the absent top-level SYSTEM seed directory is optional; a nested open error, readdir error, directory close failure, conflicting entry or mkdir failure makes the scoped recovery incomplete. Continue visiting independent entries and preserve the first failure status; previous successful publications are not rolled back.
- Bound traversal at eight directory levels below the source root, retain the previous 256-byte path bound, and reuse one 1,024-byte heap workspace (two path buffers and 512-byte copy buffer) instead of per-recursion path arrays and a stack copy buffer. All allocations and file/directory resources have checked ownership. No new task or external firmware library. Actual target heap, main-task stack high-water mark, code size and boot latency have not been measured.
- Preserve the existing boot policy: mount failure is fatal to initialization; a seed recovery error is logged and boot continues. The actual flash mount configuration already disables automatic formatting; corrected the misleading source comment and existing boot documentation. A clean failed write can be retried on the next boot. Interrupted/uncertain transactions retain their artifacts and can block reseeding; no generic reboot cleanup or automatic recovery from a directory suffix. Other boot consumers may initialize missing state according to their existing policies; their interaction with retained transaction directories and writer fencing must be checked before closing STO-01.

Host verification, 10 December 2026: Clang 17.0.0 and GCC 14.2.0, -Wall -Wextra -Werror, AddressSanitizer, UndefinedBehaviorSanitizer, and leak detection. Five groups passed on each compiler (10/10 group-pass executions in this package; each group contains multiple assertions). Python runner syntax check passed. Run from repository root:

```bash
CC=clang ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 python3 tools/tests/boot_seed_recovery/run_tests.py --sanitize
CC=gcc ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 python3 tools/tests/boot_seed_recovery/run_tests.py --sanitize
```

The runner compiles the actual extracted boot-recovery block and the entire unchanged production shared file helper; it uses disposable Linux directories and linker hooks for I/O faults and non-replacing FAT-style rename. It verifies binary/empty seeds and repeat-boot preservation of existing modified/empty files; allocation/open/read/length/source-close/stage-write/flush/sync/destination-close/rename faults and clean retry; stat/opendir/readdir/closedir failure reporting and optional missing source; retained foreign transactions, simulated rival creation at rename, ambiguous rename, and process termination during copy or after publication; nested directory creation, type conflicts, depth/path bounds. The hooks reject destructive live-target unlink and write access to SYSTEM. A process exit is not a physical FATFS power-loss test. All test files and source fragments were checked by Git blob SHA: boot excerpt 9250091a302d7c720cb0b7a65854a5a961f1716c (5,366 bytes), pinned shared helper 96359638e043466c81419b5f5494393321799a89, pinned header f1c23b4296ca98ca707b009d64306586455266ee, runner 2ddb3e330cc5e638e0181b8210ddea461f070c0b and C fixture 3120caa31507fe210b0c65253a6efd320a033a5a. The full candidate app_fs.c was re-read and verified to differ only in the tested block, the helper include and the inaccurate mount comment. The first attempt to upload the complete candidate blob returned an action error; retry succeeded and candidate bytes were verified before any ref update. Previous packages' suites were not rerun here because their helper and production callers are unchanged.

Limitations: no direct checkout (GitHub DNS failure), ESP-IDF/idf.py/pnpm or configured IDF_PATH. No full firmware or documentation build, actual SD/Flash mount integration, native FATFS power-loss validation or board tests. Scope is boot seed publication only; other direct writers (e.g. session catalog, App Store catalog/cache and remaining runtime/package writers), coordinated explicit recovery, durable path/attachment ownership and integration checks remain open. No user DATA/NVS, SYSTEM seed content, generated frontend, board profile or hardware was changed. Do not mark the overall P0 as resolved or enable live restore/automatic cleanup on the strength of the host tests.

## Implementation progress after A4 — 2026-12-10

Status: P0/P1 fixes are landing in small commits; the release remains NO-GO until STO-02 and the remaining integration/device gates close.

- CORE-01: cancellation is checked under `inflight_lock` before every capability dispatch; later tools in the batch are not called. Firmware builds; a focused two-tool cancellation regression is still required.
- CORE-03: tool-result construction checks every cJSON operation, counts dispatch attempts before execution, rolls back partial runtime messages, and publishes `tool_calls_dispatched`/`tool_effects_uncertain`/`context_persisted`. Host fixture covers 53 allocation positions and persistence truth tables. The memory persistence callback is still record-by-record; a dangling ASSISTANT_TOOL record remains possible and needs a storage-side atomic round/load validation.
- CORE-06: manager close/delete no longer detaches `agent->core` before confirmed destruction; a timed-out stop retains the handle and a `stop_failed` state blocks dispatch/start until an explicit retry succeeds.
- CORE-07: request/response queues and pending response nodes are drained without a teardown allocation; queue containers are then deleted. FreeRTOS fault injection remains open.
- LLM-01: Anthropic and Responses media wrappers now reject incomplete/cancelled/tool-bearing/empty results like the compatible backend. `test_endpoint` covers the three backends; cancelled remains unreachable because media requests have no abort flag.
- AUTO-04: capability `execute_update` formats the success response before releasing the borrowed id; the HTTP update handler copies the id after successful update. ASan regression covers the capability path; the HTTP path is build-verified only.
- SEC-01: HTTP JSON bodies reject embedded NULs, trailing bytes/whitespace and incomplete documents. Duplicate-key policy and full schema validation remain SEC-01/02.
- BKP-02: `/api/files` listing distinguishes readdir errors from EOF and fails closed on entry/close errors. Full export pagination and TAR completeness remain BKP-01.
- PERF-01: tracked defaults no longer hardcode the 8MB partition file; the helper derives and atomically migrates the managed keys from board defaults, verifies the effective config/CSV and checks the generated partition-table binary. 25 CMake fixtures pass; N16R8 configure/build pass. OTA/packaging and a clean-checkout rerun remain VAL-02.
- STO-01.5: upstream seed recovery was integrated; the additional boot scan for staged transaction directories is not yet in main and requires a durable ownership journal before automatic restore/discard is safe.

No device, DATA, NVS, SYSTEM, Scheduler, profile or automation content was modified by these source changes.

### STO-01.6 / STO-02 implementation slice

Status: PARTIAL. `claw_utils` transactions now carry an exclusive journal (magic/version/phase/target name/sizes/CRC). Boot reconciliation scans bounded DATA candidates only when the journal decodes, the target basename matches and directory entries are limited to journal/new/old; it restores a verified old file only when target and stage are absent, finalizes provable committed/aborted states, and retains ambiguity/foreign material. Lazy acquisition no longer performs recovery. Host `txn_journal` covers all states, invalid journals, foreign entries, bounded scan and move leases.

Session compaction now stages a complete data/index generation, checks framing and a streaming checksum, publishes a small alternating marker, and removes the superseded pair only after readback verification. Legacy pairs remain readable, marked-generation appends redirect correctly, unindexed tails are preserved, and corrupt/truncated markers fail closed. Host `session_memory_safety` covers 145 allocation-failure positions and 460 byte-identity assertions. Remaining gates: append is still data-then-index, no FATFS power-loss guarantee, marker loss after old-file deletion has no automatic repair, and no device/space/wear validation.

### STO-04 — recoverable Event Router rule publication

Status: PARTIAL (P1). Parent source: `dabddbf6a6af8d2dc433737d227bfe9444bf4060`. The destructive rename fallback in `claw_event_router_write_rules_json_file` is removed; rule formats, path resolution, route loading, runtime reload and the factory recovery path are unchanged.

- Old sequence: create `<rules>.tmp`; write/fflush/fsync/close; read the temp file back and byte-compare; rename over the live rules. On FAT-style `EEXIST`/`ENOTEMPTY`, unlink the live rules and retry the rename; a failed retry also removed the temp file, and an interruption after the unlink left neither the old nor new rules live.
- New sequence: create the same parent directory, then call `claw_utils_file_write_atomic`. The shared helper stages `<rules>.claw-txn/new`, checks write/flush/fsync/close and the exact staged size, records the journal as PREPARED, moves an existing target to `<rules>.claw-txn/old` (never unlinks it), records BACKED_UP, renames the stage to the target, verifies the target size and records COMMITTED before cleanup. A failed second rename restores the verified old target and cleans the transaction; an unresolved/ambiguous outcome returns `ESP_ERR_INVALID_STATE` and retains the transaction. Router callers keep the in-memory rule set and report the error instead of accepting a partial write.
- The CLI test app now also checks that recovery leaves neither `.tmp` nor `.claw-txn`, and that an existing transaction directory makes a rule write fail with the exact rules file bytes unchanged.

Host verification: `components/claw_event_router/test_host/run_tests.py` compiles the extracted production `claw_event_router_ensure_parent_dir` and `claw_event_router_write_rules_json_file` bodies with the complete production `claw_utils_file.c` and `claw_utils_file_recovery.c`. Rename/unlink are redirected only as I/O seams; the helper logic is not replaced. The suite injects publication `EEXIST` and `ENOTEMPTY` (both restore the original rules and never unlink the target), a publication failure followed by a failed rollback (exact original retained in the backup), a competing target file created at publication (never overwritten), first-rename failure plus boot scan cleanup, a foreign transaction directory, child exit after publication (boot scan keeps the verified replacement), and child exit between the two renames (both candidates retained). Sanitized runs passed with Clang 21.0.0 and the host `gcc` driver (also Apple Clang 21.0.0); Python syntax check passed. Run from the repository root:

```bash
CC=clang ASAN_OPTIONS=halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
  python3 components/claw_modules/claw_event_router/test_host/run_tests.py --sanitize
```

Targeted Xtensa `-fsyntax-only` checks passed for `claw_event_router.c` and the CLI test app using the existing generated build command; no full `idf.py build` was run.

Remaining risk: the helper deliberately has a transient absent target between the two renames. If power is lost exactly there, boot reconciliation classifies `stage + old` with no target as ambiguous and retains it; the existing boot seed then restores the factory rules because the live file is missing. The old user rules remain byte-identical in `<rules>.claw-txn/old`, but they are not automatically live. Closing this requires a cross-component change to `claw_utils` recovery and/or boot seeding (skip seeding while a matching transaction is retained, or restore a verified old file), not the router call path; STO-04 should remain PARTIAL until that and actual FATFS/device power-loss validation are done. No automatic deletion of ambiguous artifacts, generic writer fence or change to user data was added.

### Round 3 implementation slices

- CORE-04: bounded preallocated response mailbox; request-id routing, deadline-including-lock, no unrelated-response drop, correct zero-time poll. Host 8 scenarios PASS. Teardown assumes receiver quiescence; a full store fails push explicitly.
- CORE-05: core marks truncated final text `incomplete`; automation retains partial output but records failure and does not advance the baseline. Host regression still open.
- SEC-02/SEC-03: batch NVS publication with previous snapshot rollback and full readback verification; all config values must be strings within field bounds, with additional timeout/retention/recent-message domains. NVS power-loss atomicity and per-key injection remain open.
- STO-04: router rules use the journaled staged writer; no destructive retry fallback, unresolved transactions block publication. Host 10 groups PASS. A crash between helper renames can still let boot seeding fill a missing rules file; the old rules remain in the retained transaction.
- MCP-01/MCP-02: schema/envelope validation and explicit complete/partial/truncated/unsupported output. Host 4 suites PASS. Real SDK/transport remains MCP-04; discovery clipping remains.
- UI-02/03/04/05: new boot-id confirmation, encoded file URLs, bounded restart polling, boolean normalization. Embedded gzip still requires the final UI-01 build.

### Round 4 implementation slices

- UI-01/PARTIAL: standard `pnpm build` now produces the tracked 226,071-byte gzip; 127 workspace checks and 129 login/setup checks pass; firmware builds. Device serving/caching remains D-level.
- BKP-01/PARTIAL: folder TAR now paginates strictly, rejects caps/invalid entries/short bodies, preserves empty dirs and pax names, and checks listed sizes. It is not a consistent snapshot; the browser still assembles the archive and BKP-G1 remains.
- SEC-04/PARTIAL: one secret registry drives config GET/POST and diagnostics redaction; all configured secrets are fixed masks, placeholders are keep, empty is clear, capacity emits only asterisks. Exact-fragment/log-wide coverage and live endpoint checks remain.
- SEC-02/03: field type/domain/length checks and single-commit NVS batch with rollback/readback are in main; physical power-loss and per-key fault injection remain.
- MEM-02/PARTIAL: slot-local checkpoint open/read failures fall back to the other verified slot; shared-history failure stays fail-closed. Close/hash-region fault seams and device tests remain.
- MCP-03/PARTIAL: discovery rejects incomplete/unknown/mistyped input; host parser regression is still open.
- CORE-05: incomplete final text is marked and excluded from automation success; focused host regression still open.
- UI-02/03/04/05: boot-id restart confirmation, encoded file URLs, bounded restart status polling and boolean normalization are in main. Mutation timeouts/unknown-write readback remain UI-04.

### Round 5 implementation slices

- SEC-05/PARTIAL: bounded per-session WebSocket leases; logout/expiry/relogin revokes delivery, queued events revalidate fd/generation/lease/deadline, stale subscriptions close. Host 20+ lease cases PASS. No new task; real ESP-IDF WS lifecycle remains unverified.
- AUTO-06/PARTIAL: material-first preview, explicit truncation, bounded paging, owner+draft approval digest, exact 16 KiB instruction allocation, honest discard/expiry. Host preview/confirm/store/callback suites PASS. FNV-1a is integrity, not a MAC; live Telegram and the 16 KiB pathological control-character bound remain.
- RGB-03/PARTIAL: optional indicator read/type failure falls back to Off without boot abort, writes nothing and does not release a live driver; required fields still fail. Host config/indicator suites PASS. NVS namespace-wide failure still propagates.
- UI-04/PARTIAL: ordinary API requests default to a 60s timeout; explicit long-running signals override. Unknown-write readback remains.
- UI-01/PARTIAL: final bundle regenerated (226,116 B), 127+129 browser checks pass, firmware builds. Device serving/cache remains D-level.
- CORE-04 teardown: mailbox waiters are tracked and must drain before free; destroy returns timeout and retains state if a receiver is active. Host race regression remains.

### Round 6 implementation slices

- STO-03/PARTIAL: bounded in-RAM SHA-256 pins for accepted Web Chat images, read-time identity verification, Files API and cap_files mutation conflicts. Host pin/syntax/media suites PASS. Lua storage, Telegram, direct writers, durable manifest/TTL, reboot and FATFS remain open.
- AUTO-05/PARTIAL: explicit delivery journal, no blind ambiguity resend, delivery-gated baseline and boot reconciliation without agent replay. 50 host policy cases PASS. Real Telegram transport, user retry endpoint and write amplification remain.
- MEM-01/PARTIAL: 512 KiB checkpoint window, complete-turn rebase and explicit BOUNDED result; measured read bounds and legacy compatibility. Oversized single turn, unsupported in-place prefix rewrite and device latency remain.
- PERF-02/PARTIAL: conservative serialized-size estimate includes member names, escaping and depth; base64 multiplication bounded. Host serialized-byte tests PASS; actual heap peak/transport admission remains unmeasured.
- CORE-04 teardown/PARTIAL: active response waiters are tracked and must drain before free; destroy retains state on timeout. Race regression remains.

### Round 7 implementation slices

- AUTO-03/PARTIAL: immutable deny-by-default exact-ID policy for autonomous runs; full explicit-tool validation, identity/definition/group fail-closed, historical read-only defaults, trusted caller preservation. Lua bridge denies automation-control/file mutation; transitive provenance remains a documented redesign. Host 42+13+77+21 cases PASS; syntax checks pass.
- RGB-01/PARTIAL: persistent indicator refresh failure moves through bounded delete/recreate; OFF is reported only after proven black; unavailable retains the lease. Host fault-injection PASS.
- RGB-02/PARTIAL: failed Lua finalizer handles/leases are adopted into a bounded orphan table and retried at `new()`/script exit; reacquisition blocked until release. Host Lua/registry suite PASS.
- UI-04/PARTIAL: timeout/network/5xx mutations do one bounded authoritative readback and never replay; config/session/automation/file flows return applied/not-applied/unknown with RU/EN messages. 21 host cases PASS; upload/create/update/draft/send flows remain.
- UI-01: final gzip regenerated (227,730 B), 127+129 checks PASS; firmware build embeds it.
- STO-03 extra: Lua storage absolute mutation guard added; relative paths, Telegram and durable identity remain open.

### Round 8 implementation slices

- AUTO-01/PARTIAL: occurrence identity and `owned` state are durable before publish; success means durable ownership+publication, not execution/delivery. Rejected/uncertain states and boot conversion are explicit; duplicate occurrence is suppressed. Host acceptance suite PASS.
- AUTO-02/PARTIAL: additive managed_revision and link states; CRUD uses journal→definition/instruction→verified scheduler sync→commit with rollback; startup repairs only provable links/counters and reports orphans. Host link/mutation suite PASS. A shared storage transaction remains.
- CORE-03/PARTIAL: tool rounds are pre-serialized and appended under a durable round journal; recovery/truncation and legacy dangling-call quarantine are tested across 41 I/O windows and 61 persist cases. Text-only batches and FATFS power loss remain.
- DOC-01/DONE: EN docs site and READMEs reconciled; docs build/Astro check/link checks pass. LEG-007 remains partial only for unreferenced *_cn images; site is intentionally EN-only.
- VAL-01/VAL-02: local builds and many host suites pass, but macOS GNU-linker limits and the offline board still block the complete matrix; no claim of release validation.

### Round 9 implementation slices

- AUTO-03/PARTIAL: non-overridable provenance captured before Lua launch and threaded through sync/async jobs; delegated Agent/sub-agent/router/external launches are read-only, autonomous launches keep the automation policy, explicit trusted SYSTEM scripts are exact-path marked. Host 38 effectful/22 read-only cases PASS; device/E2E remains.
- CORE-03/PARTIAL: every multi-record history batch is journaled with kind/version compatibility, reader visibility and rollback; 41 text I/O windows, 42 persist windows, crash visibility and v1 adoption PASS. FATFS power loss remains.
- UI-04/PARTIAL: upload/folder/automation/draft/session/send/cancel ambiguous outcomes now do one bounded readback and never replay; 51 new (80 total) host cases and typecheck PASS; embedded gzip refreshed. Device timing remains.
- MCP-02/PARTIAL: discovery truncation is explicit and never emits a half endpoint; discovery host regression and MCP-04 transport remain.
- UI-01: final gzip 228,765 B, 127+129 browser checks PASS.

### Round 10 implementation slices

- STO-03/PARTIAL: durable 24-record manifest with atomic staged writes, quarantine, startup reconciliation, Web Chat binding and read-time identity verification; TTL only owned/unreferenced matching temporaries (max two at startup). Host manifest/pin suites PASS. Core media, history/Telegram refs, mutation fencing, manifest self-protection and FATFS power loss remain.
- AUTO-05/PARTIAL: authenticated one-shot retry for latest terminal `not_sent`/`failed`; sends stored metadata only, persists `sending`/attempt count before transport, never unknown/sending/delivered or re-runs the agent. 15 host cases PASS. Live Telegram, baseline retroactivity and device RAM remain.
- CORE-03 alignment: packed index entries no longer take addresses of uint32_t members; UBSan reports are gone.
- VAL-01/02/PARTIAL: validation snapshot records 25 host PASS suites, frontend/docs/firmware builds, macOS toolchain-blocked suites and baseline harness gaps. Board/Telegram/FATFS/power-loss gates remain.
- UI-01: final gzip 229,675 B, 127+129 checks PASS.

### Round 11 implementation slices

- STO-03/PARTIAL: shared attachment store + pure mutation fence; Files/cap_files/absolute Lua conflicts, manifest self-protection, tracked media read-time verification, bounded Web Chat history statuses and Telegram photo/document identity. Consumer/fence/store suites PASS. Non-cooperating writers, relative Lua paths (closed in Round 12), 24-record window, FATFS power loss and real-device attachment cycles remain.
- VAL-01/PARTIAL: six previously failing host harnesses moved to PASS; Linux-only GNU-ld/Lua suites remain explicit SKIP; validation snapshot and toolchain gaps documented.
- VAL-02/HW-01/PARTIAL: final clean firmware flashed to both OTA slots; two restarts, UI byte identity/no-store, preserved DATA/config, authenticated route smoke and manifest self-protection verified. GPIO38/RMT, BLE/Wi-Fi stress, OTA switching, Telegram and power-loss matrices remain.

### Round 12 implementation slices

- STO-03/PARTIAL: Lua storage mutation paths are now resolved against DATA before the pin/manifest fence and before the filesystem operation. Relative paths normalize to the same absolute target; absolute paths must resolve below DATA; `.`/`..`/repeated separators, root self-path, traversal, prefix-sharing siblings, backslashes, NULs and overlong paths fail closed. Manifest self-paths stay reserved while the store is closed. Host suite compiles the vendored Lua 5.4 sources and executes the real module: relative/absolute, traversal, root self-path, manifest self-protection and exact byte preservation PASS. Read-only storage functions keep their previous relative-path behavior. Durable identity, non-cooperating writers, FATFS power loss and real-device attachment cycles remain.

### Round 13 implementation slices

- BKP-01/PARTIAL: post-download re-list and identity comparison (path/type/size/ETag/mtime/optional hash, 32 MiB hash budget) abort before Blob; Files exposes weak mtime/ETag. Same-size same-second replacement and post-relist race remain.
- STO-03/PARTIAL: relative Lua mutations resolve under DATA and are fenced for mkdir/write/remove/remove_tree/rename; traversal/root/overlong/backslash/NUL fail closed. Read-only relative paths remain CWD-relative.
- UI-05/VAL-02: 320px capability overflow fixed via fixed table layout; device 130-check responsive matrix PASS at 320/390/768/1280/1920 EN/RU.
- HW-01/PARTIAL: final clean `v0.1.0-435-g5a00c8e5` flashed both slots; boot, UI byte identity, DATA/config and manifest checks pass. BLE/Wi-Fi stress, Telegram and FATFS power loss remain.

### Round 14 implementation slices

- BKP-01/PARTIAL: opt-in `/api/files?hash=1` hashes regular files (1 MiB/file, 8 MiB/page) and export requests it; same-size content changes are detected within budget. Beyond-budget entries remain size/ETag-only; post-relist race remains.
- HW-01/PARTIAL: final clean `v0.1.0-439-gf1b27039` on both slots; device listing SHA-256 matches downloaded digests, UI gzip 230,701 B byte-identical, DATA/config stable. BLE/Wi-Fi stress, Telegram and FATFS power loss remain.

### Round 15 implementation slices

- BKP-01/PARTIAL: export listings now request SHA-256 and report `hash_complete`; any file outside the 1 MiB/file or 8 MiB/page budget makes export fail closed instead of publishing unverified bytes. Beyond-budget trees are rejected, not silently exported; post-relist race remains.
- HW-01/PARTIAL: final clean `v0.1.0-442-g0eb903e6` on both slots; `/memory` hash listing is complete and matches downloads, UI gzip 230,744 B byte-identical, DATA/config stable. BLE/Wi-Fi stress, Telegram and FATFS power loss remain.

### Round 16 implementation slices

- SEC-01/PARTIAL: HTTP JSON bodies reject recursive duplicate keys, trailing documents, NULs and malformed input before mutation; device duplicate-key POST returns 400 without changing config. Handler schemas/root types remain per-endpoint.
- CORE-06/07/PARTIAL: stop is terminal, start-after-stop rejected, mailbox lost-wakeup fixed, pending runs swept; allocation/queue/task-counted lifecycle suite PASS. Manager state machine and device remain.
- STO-03/PARTIAL: manifest capacity 48 (≈20.1 KiB loaded, 28.9 KiB worst-case file), temporary-first eviction, unknown/referenced retention, fail-closed full table; consumer/fence tests PASS.
- HW-01: final clean v0.1.0-446-g63c7494b on both slots; duplicate-key rejection, hash_complete and UI byte identity verified; BLE/Wi-Fi/Telegram/FATFS gates remain.

### Round 17 implementation slices

- STO-01/PARTIAL: 8 remaining user-data publication paths (automation/scheduler/session/memory/Lua image) use `claw_utils_file_write_atomic`; append-only, generation, marker, 0600 Telegram sidecar, audio streaming, directory rename and LVGL callbacks are explicitly excluded. Host stage/replace/rollback tests PASS; multi-file consistency and FATFS power loss remain.
- SEC-02/PARTIAL: single 45-field validation table drives load/save/HTTP/runtime; atomic candidate POST rejects unknown/invalid/\\u0000/mixed bodies before save. Device valid partial save 200 and unknown key 400. Dynamic backend existence and legacy invalid snapshots remain fail-closed.
- CORE-01/02/PARTIAL: per-round cancel gate, preserved dispatched/uncertain evidence, no retry after effects, incomplete history never persisted. 7 host scenarios PASS; device task coverage remains.
- HW-01: final clean v0.1.0-450-ge0dda782 on both slots; config validation, UI byte identity, hash listing and DATA checks pass. BLE/Wi-Fi/Telegram/FATFS gates remain.

### Round 18 implementation slices

- UI-02/PARTIAL: restart confirmation now requires a different non-empty usable boot_id; old-boot 200s, malformed status, request timeouts and auth expiry never confirm. 19 helper + 111 frontend tests PASS; live overlay/auth-expiry and new boot verified. Automatic post-login overlay resumption remains.
- VAL-01/PARTIAL: repaired llm_memory_lifetime, automation draft upload compile, context_budget cJSON discovery, attachment_pins OpenSSL includes and three docs links; validation matrix is now 48 PASS with only documented Linux/GNU or environment SKIPs.
- HW-01: final clean v0.1.0-453-gae1c663b on both slots; overlay/auth expiry, new boot_id, UI byte identity and DATA checks pass. BLE/Wi-Fi/Telegram/FATFS gates remain.

### Round 19 implementation slices

- UI-02/PARTIAL: one in-memory restart intent survives auth expiry and resumes one bounded status poll after login; no POST replay, new-boot-only confirmation, original deadline. 7 new tests (118 total) PASS; live automatic post-login resume unverified.
- SEC-02/PARTIAL: live read-only backend/provider registries; unknown configured IDs rejected before save after boot probes install, boot load remains compatible. Device bogus backend returns 400.
- STO-01/PARTIAL: memory index+MEMORY.md use a bounded phased pair transaction with CRC/size, rollback and fail-closed boot recovery; 11 fault/restart tests PASS. Other multi-file groups, append/generation and FATFS power loss remain.
- HW-01: final clean v0.1.0-457-gde8827f6 on both slots; registry rejection, memory hashes, UI byte identity and DATA checks pass. BLE/Wi-Fi/Telegram/FATFS gates remain.

### Round 20 implementation slices

- SEC-01/PARTIAL: JSON mutation bodies require object roots centrally; arrays/scalars/null rejected before mutation with no echo. Device `[]` returns 400; per-route field schemas remain.
- STO-01/PARTIAL: automation definition+instruction pair transaction with legacy fallback, exact pair recovery and fail-closed foreign directories; 22 pair/fault/restart tests PASS. Other multi-file groups and FATFS power loss remain.
- UI-02/PARTIAL: live device test confirms restart overlay, auth expiry and automatic resume to Status after a fresh admin session without restart replay. In-memory intent still lost on page reload.
- HW-01: final clean v0.1.0-460-g94334000 on both slots; root rejection, UI byte identity, memory/data hashes pass. BLE/Wi-Fi/Telegram/FATFS gates remain.
