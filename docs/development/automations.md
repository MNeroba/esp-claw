# Autonomous Tasks and Automations

**Current status (10 December 2026):** the manager, draft flow, per-request limits, retries, tool-list policy and journal/reconciliation mechanisms are implemented. They are not fully validated on the current firmware. See the [independent audit](repository-audit-2026-12-10.md#automation-integration--implemented--partial-validation) and [prioritized TODO](../../TODO.md). Historical device checks below belong to their stated revisions; release gates AUTO-01…05 and CORE/Storage/Security remain open. AUTO-06 preview/confirmation is implemented and host-validated; device validation remains pending.

The Automation Manager turns the existing scheduler into a small autonomous-task
system. It does **not** replace the scheduler or the event router:

```
Scheduler (time)  ->  automation_run event  ->  Event Router rule
      -> automation_dispatch capability -> Automation Manager queue
      ->  Agent Core / capability / reminder
      ->  result persisted -> notification policy -> Telegram / Web
```

* **Scheduler** owns time, `once`/`interval`/cron, pause/resume, persistence and
  missed-run accounting.
* **Event Router** owns routing: one rule (`automation_dispatch`) sends every
  `automation_run` event to the manager.
* **Automation Manager** owns the definition, the execution lifecycle, limits,
  baseline state, history and delivery.
* **Agent Core** is shared: autonomous runs use explicit `auto_<id>` sessions and
  never join the user's Telegram or Web chat session.

The code lives in `components/claw_capabilities/cap_scheduler/src/claw_automation*.c`
and the public header is `cap_scheduler/include/claw_automation.h`. Keeping it in
the scheduler component avoids a new component and an extra dependency cycle.

## Definition model

| Field | Meaning |
| --- | --- |
| `id` | stable `at_<epoch_ms>_<seq>` |
| `name`, `description` | user-facing labels |
| `type` | `reminder`, `agent_task`, `monitoring`, `capability_task` |
| `enabled`, `paused` | independent switches (paused keeps the definition) |
| `schedule` | `once` (`at_ms`), `daily`/`weekly` (`HH:MM`, weekday mask), `interval` (`interval_ms`), `cron` (5 fields); optional `start_at_ms`, `end_at_ms`, `max_runs` |
| `capability`, `input` | deterministic action for `capability_task`/`monitoring` |
| `instruction` | agent instruction, stored separately (max 16 KiB) |
| `delivery` | `channel` (`telegram`/`web`/`none`), `chat_id`, `policy` (`always`/`on_change`/`on_error`/`never`) |
| `limits` | `timeout_ms`, `token_budget`, `max_output_tokens`, `max_tool_calls`, `max_iterations`, `retries` |
| `misfire` | `skip` (default) or `run_once` |
| `compare` | deterministic monitoring: `path`, `op` (`gt/lt/ge/le/eq/ne`), `threshold` |
| `tools` | exclusive per-task tool list when present; the runtime authorizer validates every entry against the deny-by-default policy and fails closed on unknown, malformed or effectful IDs |
| `revision` | optimistic concurrency for updates |

Defaults: timeout 300 s, token budget 16 384, retries 0, one concurrent run,
notification policy `always` for reminders and `on_change` is recommended for
monitoring.

Do not put secrets in instructions, definitions or tool inputs. Telegram uses the configured admin chat; the normal Web UI shows the destination rather than the bot token. The settings/diagnostic confidentiality contracts are covered separately in the security audit.

## Storage layout (DATA/automations)

```
defs/<id>.json              definition (first pair member, no instruction)
defs/<id>.txt               instruction, max 16 KiB (second pair member)
state/<id>.json             last successful baseline (hash, summary, dedup key, data)
history/<id>/<exec>.json    execution records, newest first by mtime
drafts/<id>.json            natural-language drafts awaiting confirmation
txn/<id>.json               definition/instruction/scheduler transaction journal
```

The definition and instruction are staged and published as one recoverable
pair: `<id>.json` is backed up and renamed first, then `<id>.txt`, with a
`.claw-pair` journal recording both names, prior/new sizes and new CRCs between
each step. A boot-time recovery restores the prior pair or keeps a fully
verified new pair; a corrupt/foreign/mismatched pair journal fails automation
startup closed and leaves the old bytes in place. The existing
`txn/<id>.json` journal still brackets the definition/instruction/scheduler
mutation and is replayed after pair recovery.

The pre-pair `instructions/<id>.txt` layout is still read; it is removed after
the next successful pair publication or delete. Individual writes use a
journaled replace (`<file>.new` staging and `<file>.bak` backup), and the boot
walker still restores a valid `.bak` when the main file is missing, discards an
unpublished `.new`, and removes stale `.used` draft claims. Both the pair and
legacy recovery walkers treat a `readdir()`/`closedir()` failure as an
incomplete scan and fail store initialization closed; a NULL entry is EOF only
when `errno` stayed zero. Definition+instruction reads and pair publication are
serialized by a store mutex, and an executing occurrence holds the manager
mutation lock for its definition read, so it cannot observe a new definition
with the old instruction or a link state still being rolled back. Drafts
themselves remain single files; confirming a draft materializes the definition
and instruction through the pair path. This is a recovery mechanism, not a
verified power-loss atomicity guarantee. Multi-file scheduler state and
individual write/error boundaries still require STO-01, AUTO-01 and AUTO-02
acceptance tests.

History is bounded to **20 executions per automation** and **512 KiB total**; the
oldest files are removed first. Instructions and results are never all loaded at
once: definitions are parsed on demand and history is read page by page.

## Schedule and preview

`once`, `daily`, `weekly` (one or more weekdays), `interval` and the existing
five-field cron expression are supported. Multi-day weekly is encoded as a cron
comma list (e.g. `0 8 * * 1,3,5`); the scheduler cron parser was extended to accept
comma lists with the same single-value/`*`/`*/N` semantics.

`POST /api/automations/preview` builds the same scheduler item and calls
`cap_scheduler_preview_next()`, i.e. the exact runtime calculation, and returns the
next five epoch milliseconds. The Web UI renders them in the browser locale and
shows the device timezone.

Calendar tasks are not fired before the system clock is valid: the scheduler
already refuses to publish until `time()` is plausible; the manager also rejects
calendar creation before time sync with a localized Telegram message.

**Timezone**: the device uses the configured TZ string (`EET-2EEST,M3.5.0/3,M10.5.0/4`
on the reference board). DST transitions therefore follow the device zone. There is
no timezone database; a fixed-offset or POSIX TZ string is required. The default TZ
supports the reference (Europe/Riga/EET) region; other zones must be configured in
the device settings.

**Misfire**: the scheduler skips missed runs (default) and increments
`missed_count`. No mass catch-up is intended. `run_once` has implemented recovery and interval catch-up paths, but the historical on-device catch-up test did not succeed. It remains experimental; durable occurrence acceptance, reboot behavior and duplicate protection require AUTO-01/02 validation.

## Execution lifecycle

Each firing gets an execution id `exe_<epoch_ms>_<seq>`. The record links
automation id, scheduler event id, Agent Core request id, timestamps, counters and
the result:

```
queued -> running -> success | no_changes | failed | timeout | cancelled |
                     skipped | interrupted | delivery_failed
```

* A bounded queue (8) feeds **one** worker task. Only one execution per automation
  is accepted; a manual `run` while another run is queued/running returns 409.
* Before submitting an Agent Core request the worker waits up to 30 s while
  interactive sessions or queued interactive requests exist, giving user traffic
  priority.
* A successful scheduler publication is **not** durable acceptance or successful execution: the worker attempts to wait for the Agent Core response (or capability return). The publication/queue, partial-result and persistence contracts remain open (AUTO-01, CORE-03/05).
* Timeout cancels the request and drains the response; cancellation
  (`POST /api/automations/action` with `cancel`) cancels only that request.
* At boot, execution records left in `running`/`queued` are rewritten to
  `interrupted`; they are never re-run automatically. Terminal records left with
  `pending`/`sending` delivery are reconciled without sending: prepared
  `pending` becomes `not_sent` (retry-safe), while legacy `pending` and any
  `sending` record become `unknown`.
* The worker uses a 16 KiB stack with PSRAM preference and an internal-memory fallback; no task is created per automation. Verify actual stack placement and high-water marks on N16R8.

### Limits

| Limit | Behavior |
| --- | --- |
| `timeout_ms` | enforced by the response wait; cancels the request |
| `token_budget` | enforced in the Agent Core loop between LLM rounds; exceeding it fails the run |
| `max_output_tokens` | applied as a per-request output cap, further constrained by configured model/output and remaining estimated context/token budget |
| `max_tool_calls`, `max_iterations` | enforced in the Agent Loop before the next dispatch/round; cumulative accounting and error/cancel handling require regression validation |
| `retries` | implemented for classified transient Agent failures under a shared deadline and budget; capability tasks are not automatically rerun by that path. The current Agent retry guard does not prove that earlier tools had no effects (CORE-02). |

## Results, notifications and deduplication

Execution and delivery have separate statuses. The manager persists the execution result before any external effect and records an explicit delivery journal:

| Delivery | Meaning |
| --- | --- |
| `pending` | Result is durable; no send started. |
| `sending` | A send started; acceptance may be unknown after a crash. |
| `delivered` | The transport confirmed acceptance. |
| `stored` | Web delivery was persisted in the execution record. |
| `skipped` | Policy or `delivery.channel=none` requested no delivery. |
| `not_sent` | Proven not sent: no transport call was made. |
| `failed` | A send was attempted and explicitly rejected. |
| `unknown` | A send may have been accepted; acceptance is not proven. |

There is no outer retry loop in the manager. A transport that cannot distinguish a pre-send rejection from a post-send timeout must report `unknown`; the manager never resends `unknown` automatically. A legacy delivery callback that only returns `esp_err_t` maps every error to `unknown` (fail closed). The `sending` marker is persisted immediately before the transport call; if that marker cannot be written, no send is attempted.

* Reminder: the instruction itself is the result (no LLM, no tokens).
* Capability/monitoring: the capability output is the result. Monitoring uses
  `compare` when configured, otherwise a normalized FNV-1a hash of the result.
* Agent task: the final text is the result. If the model returns a JSON object with
  `summary`, `changed`, `should_notify`, `deduplication_key` and `data`, those
  fields drive the policy; otherwise the text is the summary, and unstructured agent output is treated as no change for on_change.

Notification policy: `always`, `on_change` (hash/compare changed), `on_error`
(only failures), `never`. The previous baseline is only replaced when the
execution succeeds **and** either no notification was required or the
notification was confirmed (`delivered`/`stored`; an intentional skip counts as
no required notification). A rejected, unproven or not-sent notification keeps
the previous baseline, so the next run can surface the change again without
replaying the earlier Agent execution. A repeated `deduplication_key` suppresses
`on_change` delivery. The baseline contains only the hash, summary, dedup key and
optional structured data — never the whole execution history.

Missed notifications stay visible in the execution record through
`delivery_missed`, and boot reconciliation adds `delivery_reconciled` plus
`delivery_retry_safe` (true only for a `pending` record with explicit pre-send
provenance). Cancelled and skipped executions keep their existing notification
policy, and Web delivery still records `stored` without a transport call.

### Explicit user delivery retry

The manager never retries delivery automatically. A bootstrap reconciliation or
a user may see `not_sent`/`failed`, but only one *confirmed* user retry is
allowed for the latest terminal execution:

* eligible only for `not_sent` with explicit pre-send provenance
  (`delivery_attempted=false`) or `failed` with explicit attempted provenance
  (`delivery_attempted=true`); `unknown`, `sending`, `delivered`, `stored`,
  `skipped`, `pending` and legacy records without an explicit provenance field
  are refused;
* the execution journal stores the exact prepared notification text plus the
  original channel/destination in `delivery_text`, `delivery_channel` and
  `delivery_chat_id`; the retry reuses those bytes and never rebuilds them from
  a newer definition;
* before the transport call the adapter persists `delivery=sending`,
  `delivery_attempted=true` and increments `delivery_retries`; a failed write
  means no send. `delivery_retries` is bounded to one, so duplicate requests
  are `expired/attempt_limit`. A retry whose transport reports `unattempted`
  (a local rejection) settles `not_sent` but still consumes the one retry, so
  it cannot loop;
* the transport outcome settles as `delivered`/`failed`/`unknown`/`not_sent`
  and is reported as `accepted`/`refused`/`unknown` (an `expired` outcome means
  no send was attempted because the record was superseded or the budget was
  used);
* the Agent is never re-run and the execution state/result is never replayed or
  advanced; the comparison baseline is untouched, so a later `on_change` run
  may notify the same change again (duplicate is preferred to suppression);
* historical records without stored text/channel metadata are not retried
  (fail closed) even if their delivery state looks eligible.

## Security

Autonomous Agent runs are authorized by the shared deny-by-default capability
policy in `components/claw_modules/claw_cap/src/claw_cap_policy.c`. The table
maps every registered capability ID to its owning group and side-effect class;
there is no prefix matching. A non-autonomous caller (owner/admin, Web or
console, event router, or another trusted system path) keeps the existing
registry flags, group visibility and authorizer behavior. An autonomous caller
must additionally have an `auto_<id>` session, a loadable definition whose
stored `id` matches that session and whose `tools` field is a well-formed array,
the exact registry group recorded for the selected ID, and a read-only ID from
the applicable list. A missing or malformed definition, an unknown or effectful
explicit tool ID, an empty list entry, or a group mismatch denies the call
instead of falling back to a default list.

| Class | Exact capability IDs | Autonomous runs |
| --- | --- | --- |
| Default read-only (used when `tools` is absent) | `web_search`, `memory_list`, `get_system_info`, `get_current_time`, `time_now` (historical label), `inspect_image` | allowed |
| Explicit-list read-only | `read_file`, `list_dir`, `memory_recall`, `list_skill`, `list_router_rules`, `get_router_rule`, `scheduler_list`, `scheduler_get`, `automation_list`, `automation_get`, `automation_history`, `automation_preview`, `list_agents`, `inspect_agent`, `lua_list_async_jobs`, `lua_get_async_job`, `lua_tail_async_job` | allowed only when named exactly in the task's `tools` list |
| File mutation | `write_file`, `delete_file`, `copy_file`, `move_file` | denied |
| Scheduler administration | `scheduler_add`, `scheduler_update`, `scheduler_enable`, `scheduler_disable`, `scheduler_remove`, `scheduler_pause`, `scheduler_resume`, `scheduler_trigger_now`, `scheduler_reload` | denied |
| Memory mutation | `memory_store`, `memory_update`, `memory_forget` | denied |
| Automation creation/control/confirmation | `automation_create`, `automation_update`, `automation_delete`, `automation_run_now`, `automation_cancel`, `automation_confirm`, `automation_dispatch`, `automation_draft` | denied |
| Other effects | `restart_device`, `run_cli_command`, `http_request`, `mcp_*`, `tg_*`, `local_*`, agent spawn/close/delete/follow-up, app and skill publication/removal, skill activation, router-rule mutations, `session_command`, `llm_config_command`, `lua_run_script`, `lua_run_script_async`, `lua_stop_*` | denied |
| Anything else | not in the table | denied (unknown) |

When present, the per-automation `tools` list is exclusive and is validated in
full at definition save time and again on every autonomous call: one unknown,
empty or effectful entry rejects the save or invalidates the whole run. Direct
administrative automation capabilities remain non-LLM-callable; deterministic
capability tasks execute only IDs from the default read-only row.

The Lua `capability` module no longer constructs a caller from script-visible
fields. Before a script is launched, the Lua capability captures the original
capability caller into a bounded provenance record (magic, opaque token,
caller class, channel, session, chat and source cap). The record is copied into
the synchronous or asynchronous job context and then into the Lua runtime; the
bridge reads it from the runtime, not from Lua globals. Script `opts`/`args`
may supply only a destination `chat_id`, `source_cap` attribution and
`max_output_bytes`; `channel` and `session_id` are ignored because they are
authorization-bearing. Missing, zeroed, truncated or internally inconsistent
provenance denies every bridge call.

Agent and sub-agent launches are delegated: only the immutable policy table's
`CLAW_CAP_EFFECT_READ_ONLY` IDs are allowed. Automation
creation/confirmation/control, file mutation, scheduler administration, memory
mutation, messaging/HTTP and other effects are denied before dispatch; unknown
IDs fail closed. Explicitly trusted system and console launches (CLI `lua run`,
System UI launcher, test harness, or a trusted C host using the explicit
`cap_lua_run_script_ex()` provenance API) keep the pre-existing effectful
access. A SYSTEM caller on the `automation` channel is downgraded to an Agent
caller so the deny-by-default automation authorizer stays transitive, and an
event-router `run_script` dispatch is downgraded to delegated router authority.
Nested `thread` launches inherit the running script's provenance, and the async
worker receives a private copy and refuses a job without valid provenance.

Trusted system scripts are marked explicitly, not by a broad path rule. The Lua
capability keeps a bounded list of SYSTEM-relative paths
(`cap_lua_register_trusted_script()`); only an Agent/sub-agent launch of exactly
that read-only firmware-baked script may be upgraded to trusted authority.
Upgrades are refused when SYSTEM and DATA resolve to the same writable root, and
router, autonomous and external launches never upgrade. The SYSTEM-image
`skills_lab_downloader` script is registered because it is the only
firmware-baked Agent-launched script that needs an effectful capability
(`http_request`); the legacy scheduler helper is intentionally not registered
and therefore stays read-only for Agent launches.

Residual delegated-authority paths are documented rather than implied secure:
event-router `run_script` dispatches are downgraded to delegated router
authority because rule authorship is not tracked, so an agent-created rule
cannot turn its script into system authority. The router can still execute
non-Lua `call_cap` actions with the rule's configured caller (a separate
event-routing policy concern). Lua `storage`, hardware, `thread` job control and
other direct Lua modules remain outside capability authorization; their direct
file writes are covered by the storage audit (STO-01), not by this policy
table.

## Web API

All endpoints require the administrator session (`http_server_auth_require`) and
are registered in `http_server_automation_api.c`.

| Method / path | Purpose |
| --- | --- |
| `GET /api/automations?offset&limit&query` | list definitions enriched with `next_ms`, `run_count`, `missed_count`, scheduler status |
| `GET /api/automations?id=` | definition + instruction |
| `POST /api/automations` | create `{definition, instruction}` |
| `PUT /api/automations` | update `{id, definition, instruction, revision}`; 409 on stale revision |
| `DELETE /api/automations?id=` | delete definition and scheduler entry (history is kept until pruned) |
| `POST /api/automations/action` | `enable`, `disable`, `pause`, `resume`, `run`, `cancel` |
| `GET /api/automations/history?id&offset&limit` | execution page, newest first |
| `GET /api/automations/execution?id=` | one execution with result |
| `POST /api/automations/delivery-retry` | `{id, execution_id?, confirm:true}`; one confirmed retry of the latest terminal execution's stored notification |
| `POST /api/automations/preview` | next five run times for a definition (or `id`) |
| `GET /api/automations/summary` | counters, next run, queue depth, storage |
| `GET /api/automations/settings` | scheduler state, TZ, time validity, limits, retention |
| `GET /api/automations/legacy` | read-only scheduler entries created by CLI/LLM/Telegram |

Requests are limited to 24 KiB; Run Now returns the execution id without waiting
for the LLM; conflicting updates use the stored revision.

`POST /api/automations/delivery-retry` requires `confirm:true` (the shared Web UI
confirmation dialog) and reports a structured outcome even when the retry is
denied: `{ok, outcome, reason, delivery, execution_id, retries_used,
retries_remaining, journal_updated}`. `outcome` is `accepted`, `refused`,
`expired` or `unknown`; the mandatory `execution_id` binding from the UI turns a
superseded record into `expired/superseded` instead of retrying a newer run.
The endpoint is authenticated by `http_server_auth_require`; there is no
capability/Agent path to this operation.

## Web UI

A new **Automations / Автоматизации** section (1240 px desktop container) has three
tabs:

* **Tasks**: KPI header, search/filter/sort, adaptive table, compact `...` actions
  (edit, run, pause/resume, enable/disable, duplicate, delete, history) and an
  editor with structured schedule fields, next-five preview, delivery policy,
  limits, retry/misfire and a collapsible Advanced section (cron, window, max runs,
  tools, capability input, monitoring comparison).
* **Execution history**: scheduled/actual time, duration, ids, state, iterations,
  tokens, tool calls, summary, delivery and safe error text; a detail modal shows
  the stored result and lets the user cancel an active run.
* **Scheduler settings**: read-only scheduler status, device timezone, time
  validity, counts, queue, retention and storage; legacy scheduler entries are
  shown in a separate read-only list.

## Telegram

`/tasks`, `/schedule`, `/task_run` and `/task_edit` now go through the Automation
Manager, so Telegram and Web UI share definitions and execution history:

* `/schedule` creates an `agent_task` automation with a Telegram destination and
  replies with its id and next run.
* `/tasks` lists automations; legacy scheduler entries remain visible in the Web UI
  (`/api/automations/legacy`) and can still be managed through the Scheduler.
* `/task_run` queues an execution immediately; `/task_edit` changes the instruction
  or schedule through the same manager.
* `/remind` and `/notifications` remain on the scheduler/notification path because
  they are one-shot timers and a settings gate, not autonomous tasks.

The natural-language flow uses the existing agent tool surface: the model calls the
`automation_draft` capability, the capability validates and stores a draft, and the
Telegram gateway sends a confirmation keyboard (`auto:ok:<draft_id>:<approval>`
and `auto:no:<draft_id>`; a bounded `auto:pg:<draft_id>:<offset>` reviews further
instruction pages). Web Chat polls `GET /api/automations/drafts` and shows the
same confirmation card in the chat. Only after confirmation is the automation
activated. Drafts are bound to their owner, expire after 15 minutes, are limited
to 8, and are claimed with an atomic rename before creation, so repeated or
concurrent confirmation cannot create two tasks. The confirmation is also bound
to an approval digest over the exact normalized definition, instruction and
owner, so a changed draft or a mismatched owner/approval is rejected instead of
activated. The Telegram preview always renders destination, schedule, effective
limits and tool permissions before a UTF-8-safe instruction excerpt; truncation
and paging are explicit, and Cancel reports an expired, mismatched or failed
discard as a failure instead of claiming success. `automation_create`,
`automation_update`, `automation_delete`,
`automation_run_now`, `automation_cancel` and `automation_confirm` are **not**
directly LLM-callable. The intended flow requires user confirmation; the Lua
capability bridge refuses these automation-control IDs for delegated Agent
scripts and accepts only explicitly trusted system/console provenance, as
described under Security. The Web card shows structured draft fields.

## Resource usage and storage recovery

* One worker task, 16 KiB stack with PSRAM preference, one mutex and one binary semaphore.
* Queue 8; history 20 per task / 512 KiB; instruction 16 KiB; API body 24 KiB.
* Definitions and history are streamed from DATA; large results are truncated in
  the history record (2 KiB); transient response and JSON allocations still require peak-memory measurement.
* Writes happen only on state transitions (queued/running/final) and baseline
  changes; no progress is written to flash.
* Creation checks DATA free space and fails with a clear error below 8 KiB.

### Storage safety (corrective audit)

The firmware **never formats the DATA partition automatically**. The previous
boot-time "repair" (snapshot + format + restore) and `format_if_mount_failed=true`
were removed: a corrupt or full partition now fails the mount with a clear log
instead of destroying user data. A truncated snapshot is never treated as a valid
backup because no automatic restore path exists. Formatting is an off-device
administrative operation performed only after a full backup; it is not exposed as
a runtime API and was not performed on the reference device.

At runtime the manager:

* warns when DATA free space is below 256 KiB (summary/UI banner);
* applies retention to its own history (20/task, 512 KiB, down to 128 KiB under
  pressure) and expired drafts;
* removes only its own journal/temporary files (`.new`, `.bak`, stale `.used`);
* refuses new automations below 8 KiB free with `ESP_ERR_NO_MEM`;
* never touches NVS, the system partition or the partition table.

Residual FATFS directory entries with invalid names (from an older crash) are
left untouched and only logged/skipped; they are not a reason to format.

## Historical verification

Device (ESP32-S3 N16R8, `ota_1`), previous build; not a current release sign-off:

* `idf.py build` passes; firmware ≈3.26 MB (38% of the OTA slot free).
* Boot: `claw_automation: started`, `46 commands`, `9 router rules`.
* Web UI bundle contains the Automations page (189 565 B gzip).
* API: create → list → preview → pause/resume → run → history → delete.
* Reminder execution: `success`, delivery `stored`, duration ~0 ms, no LLM.
* Agent execution: `success`, 1 iteration, prompt/completion tokens reported;
  token budget 5 fails with `automation token budget exceeded`.
* Monitoring `on_change`: first run `changed=true, notified=true`; unchanged second
  run `changed=false, notified=false, delivery=skipped`.
* Duplicate `run` while queued returns 409; cancel returns `cancelled`.
* Scheduled `once` fires through the Event Router and completes.
* Reboot: definitions persist, a completed task does not rerun, running records
  become `interrupted`.
* Legacy scheduler entries are listed read-only; Telegram `/schedule`, `/tasks`,
  `/task_run`, `/task_edit` call the same manager (interactive Telegram checks
  remain administrator-only).

## Final stabilization (ccd5096f)

* The queue cannot pop while `slot_blocked`; the worker waits on the exact Agent
  Core request id and clears the slot only after a real response. **Any** drain
  result other than `ESP_OK` (including errors other than timeout) leaves the slot
  blocked and the request id active. Drain usage is merged into the execution
  record. Unconfirmed drains do not spin the CPU.
* Cancellation before request-id assignment, before retries and after backoff is
  honored. Cancellation is not reset until the request is confirmed finished.
* Token budget subtracts a content-based estimate of system prompt, messages,
  tool schemas/arguments/results before choosing the output cap. Estimates are
  bounded and allocation-free; total usage/iterations/tool calls accumulate over
  attempts and drain. This is an estimate, not a tokenizer-accurate reservation.
* Transaction reconciliation takes the shared recursive mutex **before** checking
  `txn_checked`/`txn_dirty` and before reading journal files, and holds it through
  repair and dirty-flag update. Early returns unlock explicitly. `current.revision >
  journal.revision` discards a stale journal; equality verifies definition,
  instruction and the scheduler entry as one transaction (repairing only what is
  inconsistent, without resetting runtime state of an already matching schedule);
  lower revision rolls forward. Unreadable journals are kept for diagnostics,
  journal deletion is checked, and delete removes the journal before the
  definition so a leftover journal cannot resurrect a deleted automation.

## Corrective audit changes (a0753454)

* Automatic DATA formatting and the boot repair call were removed;
  `format_if_mount_failed` is `false`.
* Draft confirmation now copies the instruction before deleting the JSON root
  (use-after-free fixed), checks owner/TTL, and claims the draft atomically.
* Journaled writes with boot recovery replaced remove+rename in the reviewed manager store; this historical change is not a proof of global writer safety.
* Create/update hold the manager lock across revision check, definition write and
  scheduler sync; a sync failure rolls the definition/instruction back and returns
  an error.
* Queue reservation and duplicate validation are one critical section for both
  scheduled and manual runs; the active slot is set at pop and released only after
  the Agent Core response (or a definite skip) is recorded.
* Cancellation during the interactive wait is checked before submission and the
  queued execution keeps its automation id/name.
* Deadlines and durations use `esp_timer` monotonic time; wall clock is used for
  calendar fields and display timestamps.
* Agent Loop enforces `max_iterations` before the next round and
  `max_tool_calls` before executing a round's tools; the remaining token budget is
  passed as the per-request output cap, and missing provider usage is estimated
  conservatively.
* Deterministic tasks and autonomous Agent runs share the deny-by-default policy table (`claw_cap_policy.c`); deterministic tasks accept only the default read-only set, Agent runs additionally accept exactly validated per-task read-only lists. The policy slice of AUTO-03 is implemented. Lua delegated-context provenance is captured from the original dispatcher, copied through the synchronous/asynchronous job lifecycle and enforced in the Lua capability bridge; host tests cover agent, trusted, missing-provenance and async cases. Device direct/legacy validation and the event-router rule-authorship residual remain open as described under Security.
* Delivery status is independent from execution status; `notified` is true only
  after a confirmed Telegram delivery. The manager performs no outer delivery
  retry, so an ambiguous send is never replayed (AUTO-05).
* Threshold monitoring notifies only when the crossing state changes; state files
  cap `last_result` at 512 B and structured data at 1 KiB.
* Retry policy used for classified transient Agent failures, not direct capability-task retries. CORE-02 identifies the remaining risk after earlier tool side effects within an Agent attempt.
* Result persistence now writes `delivery=pending` before any send and updates
  delivery afterwards; an execution that cannot be saved is never delivered.
  AUTO-05 supersedes the earlier two-step marker with prepared/sending
  provenance and terminal delivered/not_sent/failed/unknown states.
* A cancelled Agent request is drained to completion before the active slot is
  released; unconfirmed requests block the slot and are released only when the
  core reports no active session.
* All retry attempts of one automation share a monotonic deadline and the same
  token budget; the next request's context size is included in the pre-call
  estimate and estimated usage is exposed as `usage_estimated`.
* A per-automation tool list is exclusive: when present, the global safe list is
  not an implicit grant, and the capability is re-checked immediately before
  execution.
* `agent_task` with `on_change` receives the structured-result contract; an
  unstructured answer is treated as no change.
* Definition + instruction + scheduler updates are journaled as one transaction
  (`txn/<id>.json`); boot/worker reconciliation rolls a complete transaction
  forward and re-syncs the scheduler without formatting or discarding data.

### Device verification of the corrective audit

* No format/repair line on boot; `/fatfs` mounted with 2.8 MB free.
* Reminder success, agent task success (`OK`, 1 iteration, 616/3 tokens).
* `max_output_tokens=8` was honored (provider stopped at 8 completion tokens and
  the truncated response failed with "incomplete and produced no final text").
* Duplicate Run Now returned 409; cancel during interactive wait produced
  `cancelled before start`.
* Draft create → confirm succeeded; second confirmation returned 404 after the
  draft was consumed; cancel path works.
* Invalid cron, invalid time and a past `once` were rejected before saving.
* Deterministic `get_system_info` succeeded; `files_list` was rejected by the
  allowlist.
* Web UI bundle rebuilt and embedded (189 565 B gzip).
* Misfire `run_once`: scheduler downtime counting, a valid-clock gate and an
  interval catch-up fallback are present, but the on-device boot test still did
  not produce a catch-up execution. The UI labels the option **experimental**;
  do not rely on it for critical schedules.
* An unconfirmed Agent Core drain blocks the single automation worker until the
  request returns; this is deliberate to preserve slot ownership and means a core
  that never answers will stall automations until reboot.

## Limitations

* Per-request output caps, per-task exclusive tool lists and bounded transient retry mechanisms exist; complete/partial outcome, uncertain replay and full Lua delegated-context authorization coverage are not yet release-validated on device (CORE-02/05, AUTO-03). The deny-by-default autonomous policy, fail-closed definition validation and non-overridable Lua caller provenance are implemented and host-tested. AUTO-06 draft preview and exact-draft confirmation are implemented and host-validated; device validation remains pending.
* `misfire: run_once` recovery exists but is experimental; the historical catch-up device test did not succeed (AUTO-01/02).
* Durable occurrence acceptance and definition/scheduler reconciliation remain open (AUTO-01/02). The capability-update lifetime (AUTO-04) and explicit delivery journal plus one confirmed user retry (AUTO-05) have scoped implementations and host regressions, but real Telegram transport acceptance, device HTTP/WS behaviour and the historical-history metadata migration remain unverified. Records written before `delivery_text`/`delivery_channel` were stored cannot be retried; this fails closed.
* Actual current full build, runtime regression and board validation remain pending. See the audit and TODO rather than treating historical tests as current guarantees.
* History list is capped by the 512 KiB budget; execution detail keeps a 2 KiB
  result.
* Timezones require a configured POSIX TZ string; no timezone database is bundled.
