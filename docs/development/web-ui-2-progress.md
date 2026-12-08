# Web UI 2.0 — implementation progress

Status: stages A–J implemented and verified on the device (2026-12-08), with the
limitations listed at the end. This file is the durable context for the Web UI
2.0 work.

## Result at a glance

- Automation UI now separates definition, execution and delivery state and uses
  real Agent Core results, not scheduler publication.
- KPI are correct and interactive; scheduler capacity comes from the scheduler.
- The Web Chat is a full-height workspace with real per-request lifecycle,
  targeted Stop, session filters, model settings, message actions, image paste /
  drag-and-drop and session-scoped automation drafts.
- Navigation follows the Agent / Device / Settings information architecture and
  keeps old hash routes; the last page is restored, Chat is the default.
- System Status starts with actionable warnings and a compact KPI board; restart
  moved to the additional-actions menu.
- Skills has a real read-only catalog backed by the device skill registry.
- Bundle is 205 008 B gzip (target ≤ 220 KiB); firmware is 3 290 928 B.

## Baseline

| Item | Value |
| --- | --- |
| Baseline commit | `d5406168` (`main`) |
| Frontend bundle (gzip) | 189 592 B |
| Frontend bundle (raw `dist/index.html`) | 694 566 B |
| Firmware image | 3 269 728 B |
| Internal RAM free | 174 539 B / 316 931 B |
| PSRAM free | 4 757 052 B / 5 196 280 B |
| DATA FATFS free | 2 809 856 B / 3 076 096 B |
| Device | ESP32-S3 N16R8, `http://192.168.8.207`, app partition `ota_1` |

Baseline defects found:

- `summary.enabled` counted paused tasks; `running`/`failed` came from the
  scheduler snapshot, so a successful event publication looked like a successful
  AI run; there was no `queued` or per-task last execution.
- `scheduler_max_items` was hard-coded to 32 and capacity used
  `max(total, enabled)`, ignoring legacy schedules and real slots.
- The task list loaded once while only the summary was polled.
- The automation editor closed silently with unsaved edits; Memory refresh
  replaced dirty buffers without asking.
- Web Chat had only a coarse running flag, a global Stop and no per-session
  lifecycle.

## Architectural decisions

- Keep SolidJS, TypeScript, Tailwind, the existing UI components, dark theme and
  ESP-Claw red. No new frontend dependency, icon pack, chart library or CDN.
- Keep one embedded gzip bundle (`vite-plugin-singlefile`).
- Three independent automation axes everywhere: definition
  (enabled/disabled/paused + completed one-shot), execution (scheduled, queued,
  running, success, no changes, failed, timeout, cancelled, interrupted,
  skipped), delivery (pending, delivered, stored, skipped, failed, unavailable).
- Backend adds only compact status fields and two Web Chat operations:
  `/api/webim/progress` and `/api/webim/cancel`. Scheduler lifecycle, automation
  transactions, router, LLM transport and session storage are not rewritten.
- Web Chat live progress uses `claw_core_diagnostics_t` (phase, current tool,
  in-flight iterations/tool calls, model). No SSE, no fabricated percentage and
  no private reasoning.
- Stop resolves the public session id to the core session id and calls
  `claw_core_cancel_session()`, so it only touches that conversation's in-flight
  request.
- Web Chat drafts are owned by the source session id. Legacy drafts keep the
  `web` owner; Telegram keeps the chat id.
- Layout uses per-route measures with a shared `PageContainer`; the automation
  table switches to cards from a container query at 1000 px content width, not a
  viewport breakpoint.
- Hash compatibility: existing leaf ids remain valid; `#search`, `#chat`,
  `#tools`, `#settings`, `#lua`, `#agent`, `#device` are aliases. `#skills` still
  means Lua Modules; the new catalog uses `#skillcatalog`.

## Stage A — truthful automation data

- New `last_execution` compact snapshot in `automations/state/<id>.json`, written
  before the final history record; boot-interrupted runs are recorded as
  `interrupted`.
- `/api/automations` adds `last_execution` and top-level `runtime` (`active`,
  bounded queue, `queue_depth`, `slot_blocked`).
- `/api/automations/summary` reports `total`, `enabled`, `active`, `disabled`,
  `paused`, `completed`, `scheduled`, `running`, `queued`, `failed`, `timed_out`,
  `interrupted`, `next_ms`, plus real scheduler capacity.
- `cap_scheduler_get_capacity()` returns used/max/managed slots; the API exposes
  `scheduler_used/max/managed/legacy/free/full`; the hard-coded 32 is gone.
- KPI: Total, Scheduled, Running now, Queued, Paused, Last run failed, Next run.
  Every card filters the main list. Hints/tooltips explain the semantics.
- Summary and list refresh together (3 s active, 15 s idle, on visibility, after
  CRUD, on cross-tab revision); requests are de-duplicated and stale responses
  ignored; last good data stays with a stale marker.
- Shared async confirmation dialog; guarded route changes, Memory refresh/reload,
  Files editor reload/close and automation editor close. No more silent loss.

## Stage B — navigation and layout

- Sidebar sections **Agent** (Chat, Automations, Memory, Skills) and **Device**
  (System Status, Tools, Files, Settings → General, LLM, Telegram, Network &
  Search, Lua Modules).
- Real slot counter in the header: `Scheduler: used / max`, with managed/legacy/
  free split and an explanation when full/near-full.
- Collapse/expand persisted; collapsed mode uses icons with native tooltips and a
  full Settings flyout instead of jumping to the first child; active item has a
  slim accent bar; unsaved dot; mobile drawer, Escape and backdrop close.
- Top bar: logo, web connection, Wi-Fi, agent state, model, pending queue badge,
  language and actions menu; IP/SSID/storage moved out of the primary bar.
- Per-page measures: Chat full workspace, Automations/Status 1440 px, Files
  1600 px, Memory/Tools 1280 px, settings 1080 px. No page-level horizontal scroll
  at 390/768/1024/1280/1440/1920 in the checked routes.
- Default route: explicit hash wins; otherwise last route; otherwise Chat.
  `#start` keeps Setup Wizard priority. Route is stored in localStorage.

## Stage C — Web Chat 2.0

- Full-height workspace; session list with search, All/Web/Telegram/Automation
  filters, activity time when supplied by the catalog, rename/delete confirmation,
  running spinner, selected session and per-session scroll/draft persistence.
- Automation sessions are opt-in and do not clutter normal chats.
- Dialog header: title, source, agent state, model; compact global model settings
  (provider, reasoning, global-application note); disabled during a run.
- Live progress from real diagnostics: queued / preparing context / waiting for
  LLM / executing tool (name) / processing result / generating response;
  elapsed time, model, iterations and tool calls. No raw reasoning.
- Stop replaces Send while a request is active; it cancels that session only and
  waits for the terminal history state. The UI shows `Stopping…`, then a compact
  “Request stopped” confirmation.
- Composer: auto-grow with 200 px cap, Enter/Shift+Enter, IME-safe, image paste,
  drag-and-drop, previews with name/size/remove, 4-image and 8 MiB checks before
  upload, localized errors, draft preserved after API failure, half-uploaded files
  removed.
- Message actions: copy response, copy code block (click code), Retry with
  confirmation (tool side effects may repeat), Continue on the last assistant
  message, timestamps when present. Markdown/DOMPurify pipeline preserved.
- Automation drafts: scoped to the session, full instruction, schedule, backend
  preview of the next run, channel, policy, budget, timeout, limits, retries,
  explicit default safe tool set; Confirm/Cancel and compact result line. No
  fake Edit (no backend edit API).

## Stage D — Automations UI 2.0

- Tasks table with definition/execution/delivery columns, next run, last result,
  delivery state, duration; mobile cards from the container query.
- Visible Run Now and Stop actions; overflow keeps Edit, Duplicate, Pause/Resume,
  Enable/Disable, History, Delete. IDs stay in small meta text, not the title.
- Editor uses the existing structured sections and visual schedule editor with
  backend preview; tools are now a searchable/compact checkbox list instead of
  CSV. Unknown existing tool ids are preserved and marked, not dropped.
- History: pagination, filters, detail modal; the head is merged into already
  loaded pages so auto-refresh no longer stops after loading several pages and
  does not reset scroll or the open detail modal.

## Stage E — System Status 2.0

- Top KPI board (CPU, internal RAM, PSRAM, DATA, Wi-Fi, uptime) and an actionable
  warning strip for low RAM, low storage, system partition warning, LLM error and
  service errors.
- Restart moved into the additional-actions menu with the existing confirmation;
  Refresh and redacted JSON export remain primary.
- Existing grouped sections are kept (device/memory/processor/storage/network/
  LLM/agent/services); disclosure state survives data refresh.

## Stage F — Settings

- Audited the existing config-tab dirty tracking, sticky SavePanel, LLM provider/
  model/reasoning/diagnostics and Telegram settings; they already use the shared
  persistence and save panel. Terminology and navigation were updated, and no
  unsafe global apply was added. A structural rewrite was not necessary for this
  pass.

## Stage G — Memory, Skills, Tools, Files

- New read-only `/api/skills` backed by `claw_skill_foreach_catalog_entry()`, and a
  Skills catalog page with search, System/Runtime filters, source, capabilities,
  file path copy. Lua Modules stays a separate Settings page.
- Memory keeps the existing safe file editors; SOUL/IDENTITY are labelled as
  Agent Personality, USER as User Profile. Unsaved guards are in place. No direct
  memory-record editor was invented.
- Tools page already has search and enabled/LLM-visible filters; Files page already
  has breadcrumbs, folder/upload/refresh, context actions, previews and developer
  mode. Rename/Move is not offered because there is no backend API.

## Stage H — design system and accessibility

- Shared tokens remain in `index.css`; new components use the existing Button,
  Modal, Banner, StatusBadge and PageHeader.
- Modal now sets `aria-labelledby`, moves focus inside, traps Tab, restores focus
  and closes with Escape; callers guard unsaved changes.
- RU/EN added for all new chat, skills, scheduler, warning and unsaved-dialog
  strings. Technical ids/model names stay untranslated.

## Stage I — embedded constraints

- No new permanent FreeRTOS task; progress uses a 1 s HTTP poll only while a
  request runs. Existing status snapshot polling is unchanged.
- Only the current Web Chat session's drafts and progress are polled; history is
  paginated and merged, not reloaded from scratch.
- Bundle 205 008 B gzip, within the 220 KiB target. Firmware 3 290 928 B.

## Stage J — checks and artifacts

Code review: automation state split, capacity, lock/ownership, draft owner,
session-id mapping, no new task, no format/erase paths.

Host checks: `pnpm typecheck`, `pnpm build`, `idf.py build`.

Device checks: see the table below.

Browser checks: real device via the local proxy, 390/768/1024/1280/1440/1920,
RU/EN; no page overflow in Chat, Automations, Status, Skills, Files.

Screenshots: `docs/development/screenshots/web-ui-2/` (real device data, RU and
EN viewports). Demo automations used for the screenshots were deleted after the
verification; the images document the checked state.

## Checks

| Check | Result |
| --- | --- |
| Typecheck / production frontend build | pass |
| ESP-IDF build (ESP32-S3 N16R8) | pass |
| Device API: automation active/scheduled/paused/completed KPI | pass |
| Device API: running/queued observed with manual runs | pass |
| Device API: failed last execution → `failed` KPI | pass |
| Device API: one-shot completion → `completed=1`, `active=0` | pass |
| Device API: capacity `3 / 32`, legacy 3, managed 0 | pass |
| Device API: `/api/webim/progress` reports real phase/iterations | pass |
| Device API: `/api/webim/cancel` stops only the target session | pass |
| Device API: `/api/skills` returns 19 registered skills | pass |
| Device API: draft list scoped by session (own only) | pass |
| Device API: chat short request returns `pong` | pass |
| Browser: live progress, Stop, stopped terminal state | pass |
| Browser: session filters, model menu, draft card, next run | pass |
| Browser: page overflow 0 at checked routes/viewports | pass |
| Browser: modal focus trap / Escape / restore focus | code review |
| Automation editor dirty close / Memory refresh guard | browser + code review |

## Resources

| Resource | Baseline | Final | Δ |
| --- | ---: | ---: | ---: |
| Firmware | 3 269 728 B | 3 290 928 B | +21 200 B |
| Frontend gzip | 189 592 B | 205 008 B | +15 416 B |
| Internal RAM free | 174 539 B | 173 931 B | −608 B |
| Internal RAM min free | — | 166 691 B | — |
| PSRAM free | 4 757 052 B | 4 678 216 B | −78 836 B |
| Largest PSRAM block | 4 757 052 B | 4 587 520 B | — |
| DATA free | 2 809 856 B | 2 723 840 B | −86 016 B (targeted chat test history) |
| FreeRTOS tasks | ~22 | 23 | 0 new permanent tasks |

## Known limitations

- Stop on a request that is still queued (not yet in-flight) returns 409 from the
  core; the UI reports that the request could not be stopped. Running requests are
  cancelled correctly.
- No SSE/streaming transport; progress is polled once per second while active.
- Save as Skill and Pin/Remember per message are not shown: there is no safe
  backend API for those operations and fake buttons were deliberately avoided.
- Draft editing is not offered because the backend has no safe draft-edit endpoint.
- Skills catalog is read-only; publication stays in the existing approved workflow.
- Advanced System Status sections are grouped by subsystem, not split into a
  separate “Advanced diagnostics” block; the warning strip and the existing
  disclosure sections carry the operational view.
- Memory records cannot be edited or pinned directly; only the safe Markdown files
  are editable.
- Files rename/move is unavailable (no backend API).
- `misfire: run_once` remains experimental and unverified; default stays `skip`.
- Timezone selection remains device-local; the editor shows both browser and
  device zones and uses the backend preview.
- Test messages were sent to the existing “Проверка связи” Web Chat session during
  targeted checks; history was not deleted.
