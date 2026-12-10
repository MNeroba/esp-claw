# Automations — implementation progress

Historical record: stages A–E were implemented and exercised on the device on 2026-12-08. These measurements and corrective-pass results describe their original builds, not the current firmware. The [10 December independent audit](repository-audit-2026-12-10.md) identifies remaining lifecycle, policy and persistence defects; the [current TODO](../../TODO.md) supersedes this historical backlog.

## Stage A — Automation Manager

- Definitions, instructions, baseline state, history and drafts under
  `DATA/automations`.
- Atomic writes, 16 KiB instruction limit, 20 records/automation, 512 KiB total.
- Types: reminder, agent_task, monitoring, capability_task.
- Execution queue (8), one PSRAM-stack worker, one run per automation, interactive
  priority, timeout/cancel, token budget, interrupted recovery.
- Scheduler mapping and `automation_dispatch` router rule.

## Stage B — Web API and UI

- Authenticated `/api/automations*` endpoints (list/get/create/update/delete,
  actions, history, execution, preview, summary, settings, legacy).
- SolidJS **Automations** page with Tasks / Execution history / Scheduler settings,
  editor, preview, filters, sorting, compact actions and detail modals.
- Bundle: 184 322 B gzip.

## Stage C — Telegram and natural language

- `/tasks`, `/schedule`, `/task_run`, `/task_edit` use the manager.
- `/remind` and `/notifications` remain scheduler-based.
- `automation_draft` capability + `auto:ok|no` confirmation keyboard; draft is only
  activated after confirmation.

## Stage D — Policies and limits

- `always` / `on_change` / `on_error` / `never`, hash/compare based change
  detection, deduplication key, baseline preserved on failure.
- Result persisted before delivery; delivery failures become `delivery_failed`.
- Read-only capability authorizer for autonomous runs; capability-task deny list.
- Storage guard on creation and historical low-storage boot repair (automatic repair/format removed in the later corrective audit; do not restore it).

## Stage E — Documentation and checks

- `docs/development/automations.md`, this progress file, CHANGELOG and README.
- Firmware built and flashed to `ota_1` only; NVS and system partition untouched.

## Device checks (2026-12-08)

| Check | Result |
| --- | --- |
| Build + flash | pass, 3 253 872 B app, 38% OTA free |
| Boot | 46 commands, 9 router rules, automation started |
| Create/list/preview/update/delete via API | pass |
| Reminder run (no LLM) | `success`, `stored`, ~0 ms |
| Agent task run | `success`, 1 iteration, token counters populated |
| Token budget | budget 5 → `failed: automation token budget exceeded` |
| Monitoring on_change | run 1 `changed/notified=true`; run 2 `changed/notified=false` |
| Duplicate run guard | second run 409 `ESP_ERR_INVALID_STATE` |
| Cancel | `cancelled`, only that request |
| Scheduled once via router | `success` |
| Reboot persistence | definition survives, no rerun |
| Legacy entries | 3 demo schedules listed read-only |

## Storage incident

During testing the DATA FATFS was found at 100% used with unreadable/corrupt
entries (leaked clusters after a stack-overflow crash in an earlier build). The
boot repair snapshotted 34 readable files (22 725 B), formatted the storage
partition, restored them and re-applied `.recovery` defaults. The two large session
logs, one router-rules file and one inbox photo were unreadable **before** repair
and could not be copied; sessions catalog, memory, scheduler, scripts and
automations were restored. NVS was never touched. Firmware fixes since then:
heap-allocated definitions in HTTP handlers, 12 KiB httpd stack, FATFS-safe atomic
replace, explicit state-directory creation.

## Final resource snapshot (idle)

* Internal RAM: 174 551 B free of 316 915 B.
* PSRAM: 4 759 220 B free of 5 202 712 B.
* DATA FATFS: 2 715 648 B free of 3 076 096 B.
* UI bundle: 184 322 B gzip (673 257 B uncompressed).
* Worker stack: 16 KiB in PSRAM; one task, one queue, no per-task tasks.

## Original remaining work — superseded by later corrective passes

- Per-request `max_output_tokens`, transient Agent retries and per-task tool-list enforcement were implemented in the later passes below. Remaining outcome/policy defects are CORE-02/05 and AUTO-03, not missing mechanisms.
- `misfire: run_once` recovery code exists; the historical device catch-up test remained unsuccessful. AUTO-01/02 cover the remaining durable acceptance/recovery contract.
- Optional timezone database remains a future consideration, not a current release requirement; no change to the existing POSIX TZ contract is requested.

## Corrective audit (a0753454)

Implemented:

- removed automatic DATA formatting and boot repair (`format_if_mount_failed=false`);
- low-space warning, managed temp cleanup, retention pressure mode;
- draft UAF fix, owner/TTL/atomic claim, no LLM activation paths, full instruction
  preview, Web Chat confirmation cards;
- journaled writes with boot recovery;
- atomic create/update revision + scheduler sync rollback;
- atomic queue reservation, active slot held through Agent Core completion,
  cancellation during interactive wait, queued-cancel metadata;
- monotonic deadlines/durations;
- Agent Loop iteration/tool limits, per-request `max_output_tokens`, remaining
  budget, usage estimation;
- explicit capability allowlist, per-automation tool list, hard denial of
  self-modification namespaces;
- retries for transient Agent timeouts, delivery retry without agent rerun,
  separated execution/delivery status, `notified` only on success;
- threshold state vs hash monitoring, baseline/state size caps;
- Web UI: draft confirmation in Web Chat, capability select, storage/scheduler
  warnings, real delivery status, timezone notes.

Verified on device: build/flash (3 269 712 B), no format on boot, reminder/agent
success, output cap, duplicate 409, cancel, draft confirm/single-use, cron/time
validation, capability allowlist, Web UI embedded.

Not verified / known:

- `misfire: run_once` did not produce a catch-up run in the boot regression;
  scheduler downtime counting was added, but the path remains experimental.
- Resolution of the state directory contains residual FATFS entries with invalid
  names from an old crash; they are skipped, not deleted.
- `max_output_tokens=8` legitimately produced an incomplete response and a failed
  execution; larger caps should be used for real tasks.

## Final lifecycle pass (03b8f768)

- Result persisted with `delivery=pending` before send; save failure suppresses
  delivery; delivery status persisted afterwards.
- Cancellation races: cancel flag preserved after request submission, timeout
  drain checked, active slot held until Agent Core completion.
- Shared deadline/budget across retries; context estimate before each LLM call;
  `usage_estimated` stored.
- Per-task tool list is exclusive and re-checked at execution.
- `agent_task` `on_change` structured contract; unstructured = no change.
- Definition/instruction/scheduler transaction journal with reconciliation.
- Misfire `run_once` remains **experimental** (UI label), device regression did not
  observe a catch-up execution.

Regression checks: reminder success/stored, agent success with `changed=false`
and delivery skipped for unstructured on_change, cancel -> cancelled, build/flash
3.26 MB, no DATA format, NVS untouched.

## Final stabilization (ccd5096f)

- `queue_pop()` refuses to run while `slot_blocked`; the worker waits for the
  exact request id and only an actual response clears the slot. Drain metrics are
  merged into the persisted execution. A blocked slot does not busy-loop.
- Cancellation before request-id assignment is handled explicitly; cancellation
  is checked before every retry and after backoff.
- Context budget is estimated from actual strings (system prompt, messages, tool
  schemas/arguments/results) with a bounded allocation-free walk; it is subtracted
  from the remaining budget before output cap selection. Total iterations/tool
  calls/tokens are accumulated across attempts and drain.
- Transaction reconciliation is dirty-driven, runs under the automation lock,
  discards stale revisions, keeps unreadable journals for diagnostics, checks
  journal deletion, and re-syncs the scheduler. Mutations mark the journal dirty.

Actual checks:

| Check | Result |
|---|---|
| Queue gating: A times out, B queued | B started only after A finished |
| Immediate cancel | `cancelled`, slot released |
| Long context, budget 300 | failed before LLM: `automation context exceeds remaining token budget` |
| Injected unfinished txn, reboot | definition+instruction rolled forward (rev 2), journal removed |
| Create/update/run after reconciliation | pass (txn journal committed each time) |
| Firmware | 3 269 712 B |

Unverified by design/limitation: an unconfirmed drain blocks the single automation
worker until the request returns; there is no hard timeout that would safely release
the slot. Misfire `run_once` stays experimental.

## Final microfix (e0bfb059)

- Drain completion now requires `drain_err == ESP_OK`; any other result keeps
  `slot_blocked` and `active_request_id`, and the worker polls the exact request.
- Reconciliation distinguishes `current.revision >`, `==` and `<` transaction
  revision. Equal revision checks definition/instruction/scheduler consistency,
  repairs missing pieces and preserves runtime state when the scheduler already
  matches. Delete removes the journal first; `delete_def` checks every remove.
- Reconciliation, delete/enable/pause/resume are under the same automation lock.
- Equal-revision fault injection (new def revision written, old instruction and
  scheduler left) was recovered after reboot; instruction updated and journal
  removed.
- A deleted automation with a leftover journal stayed deleted after reboot (404)
  and the journal directory was empty.
- Drain error other than timeout was not fault-injected (no safe hook in the
  running Agent Core); the branch is reviewed in source.
- Firmware 3 269 712 B.
