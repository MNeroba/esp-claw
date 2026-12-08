# Automations — implementation progress

Status: stages A–E implemented and verified on the device (2026-12-08).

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
- Storage guard on creation and low-storage boot repair.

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

## Remaining work

- Enforce `max_output_tokens` per request.
- Implement `misfire: run_once` recovery.
- Use `retries` for explicitly transient, safe operations.
- Per-task tool allowlists with explicit user permission.
- Optional timezone database for arbitrary zones.
