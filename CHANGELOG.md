# ChangeLog

## 2026-12-11

### Attachment manifest window: 48 records and evidence-aware eviction (STO-03)

* Raise the durable attachment manifest from 24 to 48 records: 48 x 424 B =
  20,352 B record table (about 20.1 KiB internal heap per loaded handle) and a
  worst-case 28,876 B serialization, below the unchanged 32 KiB load cap. Add
  compile-time assertions tying capacity, per-record serialization and the
  file bound together.
* Evict metadata in a fixed order when full: oldest unreferenced temporary
  WebIM record first, then oldest accepted (non-temporary) known-owner record.
  Unknown owners and all other temporaries are retained, so such a full table
  fails closed with `ESP_ERR_NO_MEM`. Eviction never deletes files; the path
  becomes untracked and loses identity/fence/cleanup coverage, so an evicted
  temporary can remain as an untracked orphan. No migration, new task or
  destructive DATA action.
* Keep the 48-record mutation fence complete by evaluating the manifest path
  set in bounded 16-entry chunks, so the stack snapshot and the per-call fence
  bound stay small while every record is checked.
* Extend `tools/tests/attachment_manifest/run_tests.py` with capacity/RAM
  budget, eviction-order, unknown-retention, reload-after-eviction and
  worst-case file-size tests. Manifest, consumers, mutation-fence and pins
  host suites pass; no ESP-IDF build, FATFS power-loss or board run.

### Lua storage relative path resolution (STO-03 follow-up)

* Anchor relative mutating Lua storage paths at the configured DATA root,
  normalize `.`/`..`/repeated separators, and use the resolved absolute path for
  both the attachment fence and the filesystem operation. Absolute mutation
  targets must resolve below DATA.
* Fail closed for traversal outside DATA, the DATA root self-path, siblings that
  share the root name prefix, backslashes, embedded NULs, overlong paths and a
  missing/invalid DATA root. Apply to `mkdir`, `write_file`, `remove`,
  `remove_tree` and both ends of `rename`.
* Keep the manifest self-paths reserved while the attachment store is closed and
  fence transient pins with the resolved path.
* Extend `tools/tests/attachment_mutation_fence/run_tests.py` with a real
  vendored-Lua execution test covering relative/absolute paths, traversal, root
  self-path, manifest self-protection and byte preservation, and carry the
  resolver helpers into the Linux-only `storage_stream_writes` extraction.
  Read-only storage functions keep their previous relative-path behavior. No
  new task or persistent state; no ESP-IDF build.

## 2026-12-10

### Stabilization round 4 — event truth, status health and device evidence

* `agent/out_message` payloads now carry an additive `incomplete` flag so
  consumers can distinguish a truncated final answer from a complete one.
* `/api/status` exposes `agent.memory_health`; the Status page shows a degraded
  card with the retained error, and `claw_memory_get_health()` snapshots under
  the recursive write lock.
* Device pass: firmware `v0.1.0-484-g92b22f06` booted from both OTA slots;
  memory index revision matched an independent FNV-1a 64 of the records file;
  automation list/history initialized despite one unreadable `/automations/state`
  entry; idle internal/PSRAM figures recorded.

### Stabilization round 3 — automation recovery and device evidence

* Automation recovery now skips FATFS directory entries whose names cannot be
  represented as a path (observed on the device as `?`), instead of failing
  automation manager initialization. Names are validated and child directories
  stat-confirmed before recursion; valid entries are still recovered.
* Files listing streaming SHA-256 now covers the full 8 MiB request budget.
* `/api/status` exposes `agent.memory_health`.
* Media payload bounds for 128/256/512 KiB encoded images are documented and
  host-tested.

### Stabilization round 2 — memory source of truth, core wake-up and API bounds

* Long-term memory now reconciles `memory_records.jsonl` (source of truth) with
  `memory_index.json`/`MEMORY.md` through a `records_revision`; boot and writes
  rebuild stale derived files, preserve summary metadata, and expose a degraded
  health state instead of serving a mixed view. Duplicate store can no longer
  report success over stale derived files.
* Core response receivers each own an event-group wake bit, eliminating the
  lost wake-up with concurrent receivers; teardown wakes the full mask.
* HTTP JSON bodies are bounded before parsing (16 containers / 2048 structural
  tokens), and config saves fail closed when no rollback snapshot is readable.
* Indicator tests cover 1/50/100% per-channel scaling; RU/EN text clarifies
  that Applied is driver acknowledgement, not measured physical brightness.

### Stabilization round 1 — lossless compaction, pair v2 and recovery walkers

* Memory compaction no longer uses count*512 sizing or silently skips records;
  serialization uses a bounded dynamic builder, verifies every retained record,
  reads arbitrary JSONL lines with explicit malformed/partial/I/O errors and
  keeps old files/counters on failure. Host OOM/I/O/full-FS/ASan tests pass.
* Pair journal v2 stores prior CRCs and verifies size+CRC before restoring or
  deleting backups; v1 journals are handled conservatively.
* Automation/session recovery walkers distinguish readdir EOF from errors and
  fail closed; definition/instruction publication and execution snapshot share
  the store mutex.

### JSON object roots, automation pair and live restart resume

* Require object roots for all JSON mutation bodies; arrays/scalars/null get the
  existing generic 400 before mutation. Device `[]` config POST returns 400.
* Publish automation definition+instruction through the bounded pair
  transaction with boot recovery; legacy instruction files migrate lazily.
* Live UI restart auto-resume after re-login verified: page returns to Status
  without replaying restart. Final clean v0.1.0-460-g94334000 on both slots.

### Restart resume, live LLM registries and memory pairs

* Resume restart verification after re-login with one bounded in-memory intent;
  never replay the POST, confirm only a new usable boot and expire at the
  original deadline. 118 frontend tests pass.
* Enumerate built-in/dynamic LLM backends and endpoint providers; reject unknown
  configured IDs before save while boot load remains compatible. Device
  `llm_backend_type=bogus` returns 400.
* Publish memory index + MEMORY.md through a bounded phased pair transaction
  with CRC/size verification and fail-closed recovery; compact writes the pair
  before records. 11 fault/restart tests pass.
* Final clean v0.1.0-457-gde8827f6 flashed; memory/DATA and UI hashes unchanged.

### Boot-lifetime restart confirmation and green host harnesses

* Require a new, non-empty usable boot_id before restart success; old-boot 200s,
  timeouts, malformed payloads and auth expiry never confirm. 19 helper tests
  and 111 frontend tests pass.
* Repair the remaining red host harnesses (attachment store/file sources,
  recursive-mutex stubs, upload fence helpers, bundled cJSON, OpenSSL includes)
  and three relative docs links; documented Linux-only skips remain.
* Live restart overlay/auth-expiry flow and new boot_id verified; final clean
  v0.1.0-453-gae1c663b on both slots.

### Atomic direct writers, strict config and truthful tool rounds

* Convert automation/scheduler definitions, session catalog/mapping/title/
  subagent files, memory index/MEMORY.md and Lua image output to atomic
  publication; retain legacy recovery and list append/streaming exceptions.
* Validate all 45 config fields through one table and atomic HTTP candidate;
  unknown keys, invalid UTF-8/domains/\u0000 and mixed bodies are rejected
  before NVS. Device valid-save 200 / unknown-key 400 checks pass.
* Gate each tool round on cancellation, preserve dispatched/uncertain evidence
  and deny retry after effects; 7 host scenarios and lifecycle suite pass.
* Final clean v0.1.0-450-ge0dda782 flashed to both slots; UI/DATA/hash listing
  unchanged. Multi-file consistency, FATFS power loss and hardware gates remain.

### Strict JSON bodies, core lifecycle and a 48-record attachment window

* Reject duplicate keys, trailing documents and NULs in HTTP JSON bodies before
  any mutation; device POST with duplicate config keys returns 400 and leaves
  state unchanged.
* Make core stop terminal, re-check stop after clearing the mailbox ready bit
  and sweep residual pending runs; host lifecycle/fault suite passes.
* Expand the durable attachment manifest to 48 records under explicit RAM/file
  bounds with temporary-first eviction and fail-closed full tables.
* Final clean v0.1.0-446-g63c7494b flashed to both slots; hash listing, UI,
  DATA and duplicate-key device checks pass.

### Fail-closed export hashing and final board build

* Report `hash_complete=false` when any regular file exceeds the per-file or
  per-page export hash budget; folder export now refuses rather than publishing
  entries with unknown identity.
* Final clean `v0.1.0-442-g0eb903e6` flashed to both slots; device hash listing
  is complete for /memory and matches downloaded digests, UI 230,744 B remains
  byte-identical, DATA/config unchanged.

### Export content hashes and final board build

* Add opt-in `hash=1` listing SHA-256 for regular files (1 MiB per file,
  8 MiB per page) and request it from folder export, activating same-size
  content-change detection within budget.
* Final clean firmware `v0.1.0-439-gf1b27039` flashed to both OTA slots; device
  hash listing matches downloaded memory digests, UI gzip still byte-identical.
* Device responsive matrix remains 130/130; DATA/config unchanged.

### Export change detection, Lua path safety and responsive device UI

* Re-list the exported tree after downloads and abort on path/type/size/ETag/
  mtime/hash changes before creating a Blob; expose weak listing/download
  identity from Files and bound optional hashing to 32 MiB.
* Resolve relative Lua storage mutations under DATA, reject traversal/root/
  overlong paths and apply the fence to both resolved and actual paths.
* Fix capability table overflow at 320px with a fixed table layout; the
  device responsive matrix now passes 130 checks at 320/390/768/1280/1920 in
  EN/RU.
* Flash clean v0.1.0-435-g5a00c8e5 to both slots; final boot, UI hash, DATA and
  manifest checks pass. BLE/Wi-Fi stress, Telegram, FATFS power loss and
  same-size same-second export replacement remain.

### Durable attachment fencing, consumers and hardware smoke

* Fence tracked attachments in Files, cap_files and absolute Lua storage;
  protect the manifest/quarantine/txn files and verify tracked media/history
  consumers with explicit unavailable/changed results (Telegram identity included).
* Add a process-wide locked attachment store and host consumer/fence suites.
* Repair six host harnesses (FreeRTOS stub, scoped cJSON warnings, upload
  extraction) so VAL can run more of the matrix on macOS.
* Flash both OTA slots with clean `v0.1.0-425-g398d3625`; two restarts, exact UI
  gzip/no-store, preserved DATA/config, route smoke and 409 manifest
  self-protection verified on the board. GPIO38/RMT, BLE/Wi-Fi stress, OTA
  switching, Telegram, FATFS power loss and full browser matrix remain.

### Durable attachment manifest, delivery retry and validation snapshot

* Persist a bounded versioned attachment manifest under DATA with atomic
  publication, quarantine/reconciliation, Web Chat acceptance binding,
  read-time size/SHA-256 verification and temporary-only TTL cleanup.
* Add an explicit authenticated delivery retry for latest terminal
  `not_sent`/`failed` executions; one persisted attempt, never unknown/sending,
  never an Agent/execution replay.
* Fix unaligned uint32_t stores into packed session index entries.
* Record the host/build/docs validation matrix, toolchain limitations and
  remaining hardware gates. Final UI gzip 229,675 B; firmware builds.
* Still open: core media/history/Telegram manifest references and mutation
  fencing, live Telegram, FATFS power loss, board validation and blocked
  MCP/restore/migration gates.

### Lua provenance, text-batch journaling and complete readback

* Capture non-overridable caller provenance before Lua launch; sync/async jobs
  inherit it, delegated Agent/router/external launches are read-only, and
  scripts cannot forge caller/session/channel. The downloader is the only
  explicitly trusted SYSTEM script.
* Journal every multi-record history batch (user/final/mixed), with reader
  visibility, durable-tail adoption and rollback; preserve v1 markers and raw
  history.
* Extend ambiguous-mutation readback to upload, folder create, automation
  create/update, draft actions, session create and send/cancel; never replay.
* Mark truncated MCP discovery output explicitly.
* Final UI gzip 228,765 B; 127+129 browser checks and 80 host UI cases pass.
  Firmware builds. FATFS power loss, device/E2E, hardware and the remaining
  blocked gates stay open.

### Durable scheduling acceptance and tool-round transactions

* Persist scheduler occurrence ownership before publication; expose
  owned/published/dispatched/rejected/uncertain states and convert interrupted
  publications to uncertain at boot without replay.
* Add managed_revision/link state, coordinate definition CRUD with scheduler
  sync and rollback, and repair only provable links at startup.
* Append ASSISTANT_TOOL/TOOL_RESULT batches under a durable round journal;
  recover/truncate incomplete rounds and quarantine legacy dangling tool calls
  at load without mutating raw history.
* Host: acceptance/link suites, 41 round I/O windows, 61 persist-batch cases,
  93 functions/635 assertions PASS; firmware 2,584,432 B builds.
* Still open: shared storage transaction, text-only batch journaling, FATFS
  power-loss, Lua provenance, device validation and VAL/HW gates.

### User-facing documentation audit (DOC-01)

* Reconcile the EN docs site and both READMEs with current automations, attachment
  pins, status indicator, Memory 2.2 summaries/checkpoints, batched configuration
  saves, MCP policy/status, recoverable router publication and Dev Mode file/TAR
  export.
* Correct scheduler/router console examples, N16R8 build/board guidance, stale
  `/fatfs` absolutes and the Web Chat session commands.
* The EN docs site remains English-only and the build contains no removed locale
  routes. Docs build, Astro check, doc-line and local link checks pass. This
  documentation pass did not change production behavior, DATA or NVS.

### Autonomous capability policy, indicator recovery and mutation readback

* Enforce a deny-by-default exact-ID capability policy for autonomous runs;
  validate every explicit tool entry, group, definition and identity, fail
  closed on load/parse errors, and preserve trusted callers.
* Deny automation-control and file-mutation capabilities in the Lua bridge and
  document the remaining delegated-provenance gap.
* Add bounded RGB driver recovery (delete/recreate attempts, proven OFF) and a
  fixed orphan table for failed Lua LED finalizers; retain leases until cleanup
  is confirmed.
* Reconcile ambiguous UI mutations with one bounded authoritative readback,
  never replaying; cover config/session/automation/file flows with localized
  results.
* Final UI gzip 227,730 B; 127+129 browser checks pass. Firmware builds.
  Hardware GPIO38/Telegram, transitive Lua provenance, remaining UI flows and
  device gates remain open.

### Attachment pins, delivery outcomes and bounded checkpoints

* Add a bounded SHA-256 attachment pin registry. Web Chat images are pinned
  before queueing, verified at media read time and released only at terminal
  boundaries; Files API and cap_files mutations return explicit conflicts.
* Add an explicit automation delivery journal (pending/sending/delivered/
  stored/skipped/not_sent/failed/unknown), remove blind resend, gate baseline
  advancement on confirmed delivery and reconcile terminal pending records on
  boot without replaying the agent.
* Bound checkpoint re-verification to 512 KiB, rebase at complete-turn
  boundaries under pressure and return an explicit BOUNDED status for an
  oversized turn without deleting history.
* Make the physical JSON estimate conservative for names, escaping and depth;
  reject nesting above 64 instead of undercounting.
* Host: attachment pins, delivery policy, checkpoint ceiling/read-volume,
  physical estimate and existing memory/router/core suites PASS. Firmware
  builds. Lua/Telegram pins, durable attachment manifests, real transport,
  FATFS power-loss and device gates remain open; no DATA/NVS was touched.

### WebSocket leases, draft approval and optional indicator fallback

* Bind WebSocket subscriptions to bounded per-session auth leases; revoke on
  logout/expiry/relogin and revalidate fd/generation/lease/deadline at send
  time so queued notices cannot outlive authentication.
* Render automation draft material fields before the instruction, mark
  truncation explicitly, add bounded review pages and bind confirmation to the
  exact draft plus owner/approval digest. Fix the exact 16 KiB copy and honest
  discard/expiry outcomes.
* Treat an unreadable optional RGB indicator key as Off without blocking boot or
  releasing a live driver; preserve stored bytes and SEC-03 rollback.
* Regenerate the final UI gzip (226,116 B) after the bounded-request change;
  127 workspace and 129 login/setup browser checks pass. Firmware 2,559,312 B.
* No device flash, DATA/NVS change or paid LLM request. Hardware Telegram,
  persistent NVS fault injection, AUTO-01/02/03/05 and STO-03 remain open.

### Final UI bundle, secret masking and folder export

* Regenerate the embedded gzip from current sources (226,071 B) and rebuild the
  firmware (2,552,752 B). Browser regression passes 127 workspace checks and
  129 checks including login/setup.
* Centralize six secret fields and fail-closed masking; reject non-string or
  oversized config values; batch NVS writes with readback/rollback.
* Replace the silent folder TAR cap with strict pagination, empty-directory
  preservation, pax long names, collision rejection and download-size checks.
* Harden MCP discovery to reject unknown/mistyped options; isolate checkpoint
  slot-local I/O failures while keeping shared-history failures closed.
* Firmware and frontend builds pass. No device flash or DATA/NVS change;
  snapshot consistency, NVS power-loss, real MCP transport and hardware gates
  remain.

### Response mailbox, config publication and MCP/router contracts

* Replace the core response queue/pending list with a bounded request-id
  mailbox: deadline includes lock acquisition, unrelated responses are never
  dropped, zero-time polling works, and concurrent receivers route correctly.
  Mailbox and responses are freed without teardown allocation.
* Commit all settings through one NVS batch, snapshot/restore on commit or
  readback failure, and reject non-string/oversized config values plus invalid
  timeout/retention/recent-message domains before save.
* Publish router rules through the journaled transaction helper; remove the
  destructive remove-and-retry fallback and refuse writes with unresolved
  transactions.
* Validate MCP result schemas/envelopes and add explicit
  complete/partial/truncated/unsupported status metadata; malformed results no
  longer report success.
* Mark truncated final text incomplete so automation keeps the partial output
  but does not count the task as successful. Encode file URL segments so
  spaces/#/?/Unicode preserve file identity.
* Host: core dispatch 8 scenarios, router 10 groups, MCP 4 suites, retry 16+7,
  config/UI typecheck. Firmware builds. FATFS power-loss, real MCP transport,
  NVS injection and device tests remain open; no DATA/NVS touched.

### STO-01/STO-02 generation safety and transaction ownership

* Add a fixed journal to every staged file transaction. Recovery acts only for a
  journal-validated exact target; restore only a verified old file when target
  and stage are absent; retain ambiguity/foreign material. Run a bounded scan
  after DATA/SD mount before seed/runtime writers.
* Stop rewriting live session history during physical compaction. Stage a
  complete data/index generation, verify sizes/framing/checksum, publish an
  alternating commit marker, then remove the superseded pair. Readers resolve
  the marker and fail closed; unindexed tails and legacy pairs are preserved.
* Session deletion cleans only bounded generation/marker artifacts. Add
  corruption, allocation-failure, append/redirect and unindexed-tail tests.
* CORE-02 retries only proven pre-dispatch agent failures using the new core
  outcome fields; UI restart requires a new boot id, normalization handles
  legacy booleans, and restart polling is bounded.
* Host: journal 8 groups PASS; session memory 61 functions/145 allocation
  positions/460 assertions PASS; retry policy 16+7 cases PASS; context merge
  37 scenarios PASS. Firmware builds. Actual FATFS power-loss, append
  transactionality and device validation remain open; no DATA/NVS was touched.

### Implementation progress — cancellation, outcomes, ownership and build

* Stop dispatching later capabilities after cancellation; retain truthful
  dispatched/uncertain/persisted outcome fields so retries cannot treat an
  uncertain side effect as not executed.
* Drain response payloads and pending nodes during core teardown; preserve the
  owned core handle when manager close/delete times out and block replacement
  until an explicit successful retry.
* Reject incomplete/tool-bearing media results consistently on all three LLM
  backends; fix automation update use-after-free in both capability and HTTP
  response paths.
* Require complete JSON request documents; fail file listings on directory
  enumeration errors; derive and verify the partition table from the selected
  board flash size instead of a hardcoded 8MB filename.
* Host coverage: CORE-03 53 allocation positions, LLM media guards, AUTO-04
  ASan reproduction, PERF-01 25 CMake fixtures, storage recovery. Firmware and
  frontend builds pass. STO-02/CORE-02/CORE-04/SEC-02/03 and remaining gates
  stay open; no device DATA or NVS was changed.

### Incremental session summaries

* Add bounded, semantic incremental summaries through the existing Smart memory
  worker and model, with verified raw-history coverage and alternating SHA-256
  checkpoint slots. Ignore unverified legacy markers; preserve raw history.
* Adapt history windows to the configured context target, preserve whole turns,
  request auxiliary cancellation on interactive ingress and expose summary
  settings in both UI languages. Extra provider usage is possible.
* Isolated checkpoint host tests passed (ASan/UBSan, OpenSSL hash adapter).
  Full worker/firmware/frontend and device checks remain pending; embedded gzip
  unchanged. See docs/development/session-summary.md.

### Estimated context budget

* Enforce the existing context target in the production chat path under the LLM
  lock. Account for instructions, messages, tool schema/results and an estimated
  image reserve without a serialized copy. Cap output or reject before HTTP;
  leave stored history and the separate heap checks unchanged.
* Add validated bilingual Memory settings and host estimator/parser tests with
  ASan/UBSan and cJSON. Incremental summarization, adaptive turn selection,
  canonical frontend rebuild, SDK build and hardware verification remain open.

### MCP client access policy

* Add opt-in exact origin/endpoint/tool allowlist, list-only entries and default
  deny. Validate before remote transport creation, reject malformed or truncated
  inputs, preserve protocol/application errors, bound discovery, disable pooled
  ambiguous retry and automatic HTTP redirects. Reuse existing HTTP MCP client;
  attach the IDF certificate bundle for HTTPS builds.
* Add bilingual Internet & Search settings backed by an additive NVS key;
  changes require restart. Do not accept credentials in URLs or policy.
* Host policy/parser checks passed with ASan/UBSan and real cJSON. No live
  MCP requests; full SDK/frontend build, transport validation, dedicated
  connection-test UI and credential management remain pending. Canonical gzip
  unchanged until standard frontend build.

## 2026-12-09

### Offline DATA recovery planning and inventory

* Add a host-only recovery planner that merges verified whole-root selections
  with a full current backup, reports exact changes and estimates FATFS cluster
  and directory usage. Require the reviewed plan ID and a new local destination;
  reverify the resulting tree and completion record.
* Add read-only storage inventory from a verified archive. Names and locations
  do not prove temporary ownership; no deletion candidates are inferred.
* All 16 new host tests pass against the relevant byte-identical validation
  helpers from the backup utility. No device write, live restore, automatic
  cleanup, firmware or Web bundle change. Actual image capacity and a safe
  device recovery protocol remain pending.

### Optional onboard RGB status indicator

* Add a compact additive LED setting (default off) and bilingual System controls for
  automatic/manual colours and brightness. Apply through the existing Status sampler;
  indicator-only saves do not require a reboot. No new task, timer or polling endpoint.
* Reuse the N16R8 WS2812 on GPIO38 and the existing hardware registry, so Lua and the
  indicator cannot simultaneously own the driver. Clear and release on OFF; bound
  retries and report actual successful writes or errors, not optimistic UI state.
* Compile the production parser/controller against hardware fakes with ASan/UBSan;
  verify the production TS codec with strict compilation and contract tests.
  Full SDK/frontend builds, actual device UI and LED tests remain pending. The
  canonical frontend gzip is intentionally unchanged; regenerate with pnpm build.

### Automation draft integration and upload safety

* Route ordinary new reminders, agent tasks and monitoring through the bundled
  scheduled_task skill and Automation Manager confirmation. Keep explicit legacy
  scheduler administration and existing schedules unchanged. No automatic migration.
* Keep borrowed JSON query/instruction/owner strings alive until consumed; fill
  missing delivery chat IDs, require matching draft owners, guard draft IDs and
  journal paths, and use collision-checked random IDs rather than second-resolution
  timestamps. Do not remove drafts after ambiguous parse/allocation failure.
* Allocate the file upload scratch buffer before opening a destination with `wb`.
  OOM at this step cannot truncate or unlink an existing file. Upload remains
  nontransactional on subsequent transport/I/O failure; live restore is not enabled.
* Focused production-function host harnesses passed ASan/UBSan with system cJSON,
  mocked SDK/manager boundaries, and real temporary-file operations. The checked-in
  runner extracts functions from source for testing against the SDK cJSON sources.
  Full firmware build, real confirmation/delivery, and board tests are pending.
  No changes to DATA, NVS, the embedded Web bundle or installed firmware.

### DATA backup and offline recovery (stage 1)

* Add a standard-library host utility for full or explicitly scoped DATA export,
  SHA-256 manifest verification, and selective recovery to a new local directory.
  Use the existing challenge/proof login, bounded sequential file reads,
  strict pagination and path validation, repeated directory/file checks and
  non-overwriting output. No configuration/NVS read or device mutation.
* Reject damaged entries and changing files; a scoped backup is labeled as such.
  ZIP verification is integrity checking, not an atomic live snapshot or
  authentication of an archive. Direct device restore remains gated on a
  maintenance/write barrier and recoverable commit protocol.
* All 17 host tests pass with a mock HTTP device. No firmware or UI changes,
  hardware access, or new device resource requirements.

### Flash partition diagnostics

* Report default NVS occupancy in entries (used, available and total), not
  fabricated byte counts. Sample on the existing status collector at most
  once per minute; return unknown values on SDK errors.
* Distinguish the running app and the alternate OTA slot. Keep the existing
  running-image verification and verify the alternate once per boot, after
  10 seconds and while the sampled agent/LLM state is idle. Report verified
  image size and bounded app version; verification is not a rollback guarantee.
* Label read-only SYSTEM and reserved OTA metadata/PHY partitions instead of
  alarming on fixed SYSTEM occupancy. Distinguish physical partition sizes
  from usable FATFS totals/free space. Preserve the existing status API fields,
  add optional metadata, and keep the new RU/EN presentation compatible with
  legacy responses.
* Host checks: exact collector functions with mocked SDK operations under
  ASan/UBSan, and production partition presentation helpers with TypeScript
  transpilation. No new task, polling endpoint, dependency or Flash write.
* Source-only frontend change: the existing canonical gzip is unchanged.
  Run the standard `pnpm typecheck` and `pnpm build` before rebuilding the
  firmware. Full SDK build, real image-probe latency and device UI checks
  remain pending in this environment.


### Web UI 2.2.1 build verification and N16R8 hardware validation

* Root cause of the 128,704-byte growth: the ignored local `sdkconfig` had
  re-enabled nine Lua peripheral driver wrappers and `lua_module_lvgl`
  (board-only profile disables them), while the reported 2,741,088-byte
  baseline was a board-only build. A controlled board-only Debug build of
  `7e780fe3` measures 2,745,568 bytes, within 4,480 bytes of that baseline
  (the embedded Web UI is 4,514 bytes larger); the full-module Debug build was
  2,869,792 bytes. The application commit itself adds only the gzip delta.
* Restore the board-only profile: disable ADC/GPIO/I2C/MCPWM/PCNT/RMT/Touch/
  UART/LEDC Lua wrappers and LVGL, keep LED Strip, BLE, Display, Button and the
  software/network modules. Select size optimization in tracked defaults and
  fix a CPU-label format-truncation error exposed by `-Os`.
* Rebuild the embedded frontend with the standard `pnpm build`. The committed
  gzip was not reproducible from the checked-in sources (221,809 vs 218,372
  bytes), so the firmware now embeds the regenerated bundle. Browser review:
  129/129 checks pass, including all 13 workspace routes, RU/EN, 320/390/768/
  1280/1920 widths, expanded/compact sidebar, login and the setup wizard.
* Firmware is 2,513,840 bytes (previously 2,869,792); .text 1,780,420,
  .rodata 722,540, IRAM 104,192 and PSRAM heap-region budget 5,873,544 bytes.
* Installed on `ota_0` while preserving `ota_1` with the verified `f081ba18`
  rollback. DATA hashes for identity/soul/user, memory records/index are
  unchanged. Wi-Fi is connected; Telegram gateway is idle/configured; Lua
  modules include LED Strip and BLE. No LLM requests were made.
* Limitations: the setup wizard was exercised with the synthetic production
  bundle (the device is configured), and Telegram/image/tool-round flows were
  not re-exercised. No DATA repair, erase, NVS reset or Scheduler/profile/
  automation changes were performed.

### Web UI 2.2.1 — consistent workspace layout

* Replace page-dependent width caps with a shared responsive workspace, using
  12/16/24 px outer gutters. Keep form controls compact and memory editors wide;
  use the same 1000 px content measure for the chat header, messages, progress,
  notices and composer.
* Use a DOM-owned compact-sidebar label instead of native navigation titles.
  Improve muted text contrast, contain mobile model menus and dialogs, prevent
  clipped file tables and long paths, and adapt status, skills, automation
  metrics and execution history to available width. Remove the duplicate file
  activation caused by the nested filename click handler.
* Extend the existing production-bundle browser review to all routes, both
  languages and viewport/sidebar combinations. The runner reads the actual
  embedded gzip. In this environment 90 Chromium geometry-fixture cases and
  focused tooltip/history/header checks passed; the full Vite build, TypeScript
  typecheck, production-app browser run and board checks remain pending.
* The embedded HTML was updated by exact, checked template/CSS substitutions
  against the preceding gzip, retaining the rest of the bundle. This is not a
  substitute for the normal `pnpm build`; regenerate it before the next flash.
  The interim gzip is 221,809 bytes (+4,514 bytes).


### Consolidate prepared work into main

* Integrate the unique memory-safety commit `0fbbce5` after `aeb3ca2`, retaining
  both parent histories and all later Vision, Telegram, UI and allocation fixes.
  The old Web Chat Vision tip was already an ancestor of main.
* Preserve complete turns under the 48 KiB history-context limit, validate
  legacy summary boundaries and reject an oversized newest turn.
* Serialize public memory writes and recall/list snapshots with the existing
  recursive mutex; invalidate stale extraction after partial write failures.
  Queue extraction only after a successfully persisted successful turn.
* Verify the merge with history/window, context-persistence, memory-transaction
  and LLM/Vision host checks, then build N16R8 firmware. Hardware validation
  remains pending; no device data was read or written.
* Document `main` as the only maintained branch; do not create feature/backup
  branches or PRs unless the owner explicitly changes that workflow.

### Preflash review and bilingual project guide

* Re-review the six main changesets since 08:00 Europe/Riga, including Web UI,
  Vision, Telegram identity/delivery, memory lifetimes, history safety and XIP.
* Fix Lua/Capability selection when saved unavailable IDs collide with the count
  of compiled entries: default-all now requires matching membership, and summary
  counts reflect available enabled entries. Preserve saved IDs and NVS format.
* Check required OpenAI-compatible Chat JSON construction and ownership transfers.
  Allocation failures now clean up instead of leaking message/image/tool trees
  or sending an incomplete request. Also release the model string if backend
  reasoning configuration allocation fails.
* Add targeted selection, Chat OOM and backend-init regressions, and a repeatable
  browser review runner. Successful Chat payloads are byte-identical; production
  frontend gzip grows by 25 bytes to 217,295 bytes, with no new dependencies.
* Replace stale README claims with matching English/Russian guides and real UI
  previews using demo data. Document verified first-build bootstrap and separate
  first installation from updates preserving DATA/NVS, including explicit OTA
  selection. Full flash writes the DATA seed and is not a preserving update.
* Record review evidence and an ordered device test plan. Hardware validation
  remains pending; host/build/browser checks do not replace board measurements.
* Final N16R8 firmware build passes at 2,740,160 bytes (+96). XIP remains
  29 instruction and 12 rodata pages; internal static sections and the main
  PSRAM region are unchanged. The returned rodata gap is 16 bytes smaller.

### Board-only N16R8 profile and transient memory safety

* Make the N16R8 defaults exclude raw Lua peripheral drivers and external
  sensor/audio/camera/IR/LCD/LVGL bindings. Keep the native WS2812 path, the
  existing button binding, BLE/Wi-Fi, software modules, Image/JPEG and incoming
  LLM image analysis. Other boards and saved NVS selections are unchanged;
  unavailable saved Lua IDs follow the existing warning/ignore behavior.
* Transfer children of locally parsed context arrays and tool schemas instead
  of duplicating them. Shrink significant HTTP response-buffer slack before JSON
  parsing, preserving a complete reply if shrinking fails and retaining PSRAM
  allocation capabilities. Request, response, history and image limits stay intact.
* Size Telegram Markdown exports to the actual loaded page, keeping the 240 KiB
  ceiling, formatting and truncation behavior. Release 12,544 bytes of temporary
  `/help` buffers before delivery. Production RU/EN output matches the baseline.
* Return history read, allocation, parsing and validation errors without
  reinitializing existing files. Reject one-sided, overlapping and out-of-order
  history/index pairs; create new pairs exclusively only when both are absent.
* Allocate one physical-compaction scratch buffer before mutation and preflight
  moved records. Existing in-place compaction remains non-transactional; the
  extra preflight reads at most 150 KiB and needs device latency validation.
* Add host regressions with allocation/I/O fault injection, real cJSON,
  ASan/UBSan and allocation accounting. History tests cover 92 allocation-failure
  positions and 338 byte-identity checks. Hardware validation remains pending;
  see the runtime memory development notes for build results and limits.
* The full ESP-IDF 5.5.3 N16R8 build passes: application 2,740,064 bytes
  (-123,760 versus a fresh baseline), one fewer XIP page and 101,828 bytes
  more combined geometric PSRAM budget before allocator/runtime overhead.
  Frontend typecheck/build and documentation checks pass; Web UI gzip remains
  byte-identical at 217,270 bytes.

### XIP footprint and no-display bindings

* Replace private Telegram localization keys with enum IDs and a bounds-checked
  constant-table lookup. All 497 EN/RU pairs and formatting strings remain
  byte-identical to the previous firmware; commands, callbacks and NVS are unchanged.
* Exclude unreachable screen implementations from builds without a configured
  built-in LCD. Keep the Lua module names, 43 LVGL functions, symbols/constants,
  pre-init utilities and working display color/font operations. LCD builds keep
  their original source set; display service, Image/JPEG/Vision and app registration
  are unchanged. Invalid pre-init message boxes report an explicit error.
* Add an ELF/map XIP report with explicit PSRAM capacity, page-boundary and
  rodata-gap accounting, plus host regressions for localization, Lua contracts
  and report arithmetic. Host tests are excluded from SYSTEM resources.
* Preserve the sdkconfig byte-for-byte, including `-Og`, XIP and 64 KiB pages.
  N16R8 firmware is 2,863,808 bytes (-500,336); frontend gzip stays at 217,270.
  XIP reserves nine fewer pages (576 KiB), increasing the combined geometric
  PSRAM heap budget by 532,320 bytes (519.84 KiB) before allocator overhead.
  Static DRAM/IRAM usage also falls. Firmware and host checks pass; hardware
  heap, stack and latency measurements remain pending. See the runtime memory
  development notes for the complete before/after accounting and limitations.

### Telegram conversation identity and delivery recovery

* Capture sessions before queued text/attachment work, validate their ownership
  at routing, and add bounded UTF-8 text Reply context.
* Replace the truncated global Retry buffer with pinned history receipts and
  full stored text. Retry confirmations retain their original session; Continue
  rejects an answer whose conversation has advanced. Fix `cfm:<token>` dispatch.
* Bind Stop to the exact run and progress message, including stale-button and
  reboot protection. Delayed photo work cannot replace a newer progress state.
* Add `/resend` for explicit redelivery of the last stored assistant message
  without running the LLM or tools. Already delivered parts may be repeated.
* Validate Bot API JSON acknowledgements, stop after the first failed plain-text
  chunk, and retry once only after a confirmed 429 with a one- or two-second
  delay. Ambiguous failures never trigger automatic replay.
* Add RU/EN errors and regression tests for history identity, callbacks,
  attachment ingress, progress races and transport failures. No new task,
  storage schema, model/provider, frontend dependency or audio backend.
  Host ASan/UBSan, frontend/documentation checks and the ESP-IDF 5.5.3 N16R8
  build pass. Firmware is 3,364,144 bytes (+13,632); frontend gzip stays at
  217,270 bytes. Internal BSS grows by 72 bytes. Preserved PSRAM XIP crosses
  MMU page boundaries: the calculated total heap budget falls by about 70,064
  bytes after rodata-gap recovery. See the Telegram development notes for the
  layout and limits; hardware performance/heap validation remains pending.

### Runtime memory allocation cleanup

* Size retained Web Chat receipt text to its actual length while preserving
  message limits, the 16-entry deduplication ring and retries after image cleanup.
* Borrow the prepared image data URL during OpenAI-compatible media request
  serialization, with explicit allocation-failure cleanup and unchanged payloads.
* Transfer automation response ownership and release completed iteration context
  and Telegram temporary buffers before subsequent processing.
* Derive the relevant-memory output capacity from the existing eight-fact limit
  and fact size: 2,065 bytes instead of 8,192, with unchanged selection and output.
* Preserve storage formats, configuration, image/context limits and XIP settings.
* Restore the existing endpoint host runner and add media serialization/ownership
  regressions, including allocation failures. Host ASan/UBSan, frontend checks,
  documentation checks and the ESP-IDF 5.5.3 N16R8 build pass. Firmware is
  3,350,512 bytes (+416); frontend gzip remains 217,270 bytes.
  Hardware measurements remain pending; see the runtime memory development notes.

### Web UI 2.2 navigation and settings

* Group the sidebar into Agent, Device and Settings. Keep the existing route
  IDs for bookmarks, including the two Developer subsections and the Skills catalog.
* Separate station and access point configuration, show shared Wi-Fi status, and
  move the timezone and restart action to System. The Riga example includes DST.
* Expose image quality and browser optimization in AI Models. Saving sends the
  changed fields, including the provider default for models without reasoning levels.
* Group Telegram controls by function. Memory includes session retention and
  explains its dependency on the running Telegram gateway.
* Keep settings, file edits and unsent chat attachments across in-console navigation.
  Show saved changes and boot-dependent settings separately.
* Verified both locales with mocked device APIs in Chromium, frontend typecheck and
  production build, and the ESP-IDF 5.5.3 build for `esp32_s3_n16r8`.
  The embedded UI is 217,270 bytes (+683 over a fresh build of `833c9995`).
  The application is 3,350,096 bytes. Hardware testing is pending.

### Web Chat Vision and Telegram photo lifecycle

* Carry actual validated Web Chat images through the queued OpenAI-compatible
  request, rather than asking the model to open HTTP paths as local files.
* Keep image bytes out of persisted chat messages; restore previews and retry
  attachments from compact references.
* Bound the combined raw image input to 512 KiB and preserve existing model,
  history, reservation and tool handling.
* Release newly downloaded ordinary Telegram photos only after analysis,
  bounded result journaling and successful text handoff. Keep image documents,
  failed analyses and pre-existing files; reply to an original photo to reanalyze.
* Source-only change: rebuild frontend and firmware locally. No board validation,
  automatic Web/failed-file TTL sweeper or bulk cleanup UI in this commit.

## 2026-12-08

### Memory 2.2 context-safety candidate (subsequently integrated into main)

* Enforce the selected history window's raw-byte and serialized JSON limits;
  retain whole turns including consecutive user messages and tool sequences.
* Serialize public memory mutation transactions and invalidate pending
  extraction on partial failures as well as successful writes.
* Distinguish successful final turns from failure traces and incomplete or
  cancelled turns before scheduling memory extraction.
* Add host history-window fixtures. ESP-IDF build, target flashing, automatic
  incremental LLM summaries and aggregate context budgeting remain unverified
  or outstanding; this is a source candidate, not a released firmware.

### Memory 2.2 completion hotfix

* Preserve all post-summary history while it fits the safe byte budget; only use
  a visible-message recent window when necessary, with an explicit omission note.
* Hold the existing history lock across index validation and reads to avoid
  reading a half-updated history/index pair.
* Keep auto-compaction disabled when the setting is off; no summarizer was
  started.
* Firmware 3 340 976 B (pending final build); frontend 215 433 B gzip.

### Intelligent Memory 2.2 adaptive context (partial)

* Set memory extraction output budget to 512 tokens.
* Build normal session context from the indexed recent range with compaction
  metadata and user-boundary selection instead of loading/serializing full
  history.
* Wire recent-message count and add Context Management settings to the Memory
  page (auto compaction, context target, recent messages, summary budget).
* Firmware 3 340 704 B; frontend 215 433 B gzip.
* Open: Context Budget Manager, automatic/incremental LLM summarization,
  diagnostics/token counters and live long-dialog validation.

### Intelligent Memory 2.1 hotfix

* Require a real query match before applying source/recency bonuses and scan all
  active records into a Top-8 selection; add RU/EN/LV UTF-8 case folding, pinned
  exclusion and a bounded summary-label catalog.
* Match acknowledgements/greetings as whole normalized messages; allow
  meaningful preferences with question marks.
* Add a shared memory write revision, captured by extraction jobs and checked
  under the write guard immediately before applying results; store/update/forget
  bump the revision.
* Firmware 3 339 216 B; no user memory records changed.

### Intelligent Memory 2.1 stabilization

* Defer automatic extraction until the turn is persisted, lower the memory worker
  priority, and prevent extraction from competing with the interactive LLM.
* Preserve manual memory operations: peek/consume lifecycle plus a generation
  guard that discards stale extraction results after forget/update.
* Add a local Smart filter for greetings, acknowledgements, questions, commands,
  service messages and automation sources; explicit memory requests bypass it.
* Add one title retry with backoff and keep title generation out of the persist
  callback.
* Add lightweight tag/keyword/content ranking of up to 8 memory records and
  1536 estimated tokens to long-term context; summary labels remain available.
* Preserve Memory Mode off/manual/smart and existing memory formats.
* Firmware 3 338 240 B; frontend 214 697 B gzip.
* Remaining: hard auxiliary cancellation, explicit title state machine, pinned/
  category retrieval weighting, metrics UI/counters, cross-session live test.

### Intelligent Memory & Context Management 2.0 (P0 increment)

* Pass stable purpose-scoped session ids to OpenCode Go for memory extraction
  and session title generation; verify other internal LLM call sites.
* Remove the blocking memory stage-note wait and move title generation out of
  the persist callback into a bounded one-shot low-priority task.
* Add persistent memory modes Off/Manual/Smart (default Smart) and a Web UI
  Memory settings block; gate automatic extraction in Off/Manual.
* Real OpenCode Go extraction verified in an isolated session; test memory
  records and derived index/MEMORY.md entries were removed afterwards.
* Title LLM test did not return a title; shortened fallback remained.
* Firmware 3 336 544 B; frontend 214 697 B gzip.

### Session management UX and retention

* Unified Telegram/Web titles through the Session Catalog; legacy `.titles.json`
  titles are backfilled. Rename keeps session IDs.
* Added UTF-8 `/rename` and a one-shot OpenCode Go title generation with a
  shortened first-message fallback; manual titles are never overwritten.
* Catalog now tracks `last_message_at`, `pinned`, `title_manual` and
  `title_generated`; views/renames no longer masquerade as message activity.
* Telegram `/sessions` shows title, current marker, localized last activity and
  pin state without technical aliases/IDs; added Pin/Unpin, Delete with
  confirmation, cleanup preview and confirmation.
* Added persistent `session_retention_days` (0/7/14/30/90, default 0) and Web UI
  settings/pin controls. Daily cleanup runs from the existing Telegram poll task
  and protects current, busy, pinned, automation/scheduler and unknown-date
  sessions; deletion uses the existing safe Session Manager APIs.
* Firmware 3 335 392 B; frontend 214 304 B gzip.

### Telegram diagnostics presentation

* `/diagnostics` now renders a compact localized HTML report by default.
* Added `/diagnostics full` with minimum heap, largest free block, allocation
  failures, LLM timing/status and agent details.
* Preserved `/diagnostics json` with the existing JSON schema and document
  fallback.
* Memory is shown in KiB/MiB with free percentages and text usage bars; uptime
  uses days/hours/minutes/seconds; phase and LLM status labels are localized.
* Diagnostics messages never attach Quick Action buttons.
* Added a read-only accessor for the existing allocation-failure counter; no
  new collection or JSON fields.
* Firmware 3 327 584 B (previous 3 327 440 B, +144 B).

### Image Optimization 1.0 hotfix

* Block photo downloads at effective limit zero and remove the 2 MiB download
  fallback; report localized storage/download errors.
* Retry at most two smaller Telegram PhotoSize variants on a download-limit
  overflow and always finish Live Progress on failure paths.
* Remove the secret Bot API URL from attachment download failure logs.
* Compress browser images to min(profile target, effective max) while leaving
  already-acceptable small images untouched.
* Clean up earlier uploads in the same Web Chat batch when a later image fails
  validation or optimization.
* Firmware 3 320 240 B (+1 520 B); frontend 213 841 B gzip (+29 B).

### Image Optimization 1.0

* Added Fast/Balanced/High image profiles (640/128 KiB, 1024/256 KiB,
  1600/512 KiB; Balanced default) and persistent `image_quality` /
  `image_auto_optimize` config, with Web UI LLM settings.
* Telegram PhotoSize selection now scores width/height/file_size against the
  active profile instead of taking the last array item; oversize known entries
  are excluded and missing file_size is handled.
* Image documents (JPEG/PNG/WebP/GIF) use the Vision path; HEIC/HEIF and
  oversize documents are rejected before download with localized messages.
* Browser-side optimizer (createImageBitmap/canvas/Blob) with EXIF orientation,
  PNG preservation when possible, bounded JPEG quality/resolution loops,
  sequential processing, source/pixel limits and attachment preview metadata.
* Photo analysis gets real Live Progress stages and compact diagnostics without
  image/prompt contents.
* Browser measurements: 4032×3024 5.64 MB → Balanced 70 696 B / Fast 83 879 B /
  High 484 575 B; PNG screenshot 339 217 B → 125 940 B; 48 MP 850 720 B → 12 007 B.
* Firmware 3 318 720 B (+6 224 B); frontend 213 812 B gzip (+2 020 B).
* Live Telegram photo and 128/256/512 KiB Vision tests were not available
  without a disposable token/chat; documented as a limitation.

### Telegram photo → inspect_image fix

* Pass root Core and the current Session Manager session ID into Telegram
  capability calls, fixing `ESP_ERR_INVALID_STATE` from `inspect_image`.
* Use the photo caption as the analysis instruction; keep the default prompt
  only when empty.
* Add localized core/session/timeout/too-large analysis errors and explicit
  result-size checks; publish the exact analysis text instead of silently
  truncating at 1024/1200-byte buffers.
* Start/finish the existing Telegram Live Progress during image analysis with a
  real “Analyzing image” label.
* Suppress the redundant generic “File received from telegram” reply for photos
  actually handed to inspect_image, while leaving Event Router rules and
  file/voice behavior unchanged.
* Build/flash complete; live Telegram photo test not possible without a
  disposable token/chat (bot token is masked).

### Telegram Live Progress visual polish

* Added compact emoji icons for the progress title, live Agent Core phase,
  elapsed time, model and tool-call count.
* Phase icon follows the real agent-loop phase; known tools map to search,
  files, images, scheduler/automation, memory and generic icons.
* Localized elapsed time (`17 сек.`, `1 мин. 24 сек.` / `17 sec`, `1 min 24 sec`).
* No new messages, timers, requests or percentage; Stop/finish and the single
  edited progress message are unchanged.
* Final firmware 3 310 784 B; frontend unchanged at 211 792 B gzip.

### Telegram formatting and quick actions

* Replaced the long-answer raw-Markdown fallback with an HTML stream splitter
  that measures visible UTF-16 units (4000-unit margin), prefers paragraph/
  newline/space boundaries, closes and reopens tags, and sends the final chunk
  only with quick-action markup.
* Added per-chunk HTML parse-error fallback to plain visible text; never resends
  the whole answer, never sends raw Markdown for an over-limit part, and treats
  timeouts as errors rather than delivery confirmation.
* Extended the Markdown renderer with italic, bullet lists, escaped link
  attributes and long Russian/Latvian/emoji coverage.
* Added persistent `tg_quick_actions` (default false) to app config, Web UI
  Settings → Telegram → Interface, and Telegram `/settings`; Retry/Continue/
  Save-as-skill markup is allocated only when enabled and attached only to the
  last interactive chunk. Previous quick-action markup is cleared when known.
* Host markdown tests pass; config persistence true/restart/true/false/restart
  verified. End-to-end Telegram delivery was not exercised because no safe
  disposable chat was available.
* Frontend 211 792 B gzip; final firmware 3 310 096 B, flashed to application partition.

### Phase 3 — XIP experiment, context budget and admission

* Fixed XIP experiment configs by unsetting `CONFIG_SPIRAM_XIP_FROM_PSRAM` (it
  selects both FETCH_INSTRUCTIONS and RODATA). A/B/C were built in separate
  build dirs; final `config/sdkconfig.h` and linker sections verified. B/C were
  not flashed because cache-disabled FATFS/NVS compatibility is unverified.
* Added pre-serialization context budget from system/history/tools/media and
  actual free/largest heap; no history deletion, no silent truncation.
* Skipped `raw_message_json` for plain final text when no tool call/reasoning
  is present; tool/reasoning replay preserved. PSRAM buffer growth now uses
  `heap_caps_realloc` once already in PSRAM.
* Added recursive heavy-operation reservation shared by runtime LLM/Vision and
  Files listing/problems; diagnostics fail fast, production waits bounded, and
  cancel releases.
* Moved heap statistics out of the RTC critical section, removed double failure
  counting, added minimum PSRAM/largest Internal/PSRAM/DMA fields, and added an
  authenticated controlled OOM test endpoint.
* Fresh-boot mock measurements: 128 KiB PSRAM min 4 137 704 B, 256 KiB
  3 608 216 B, 400 KiB 3 316 672 B, 600 KiB explicit 512 KiB error. Controlled
  OOM counted once without panic.
* Final firmware 3 306 624 B; before/after SHA-256: 56 files unchanged.

### LLM and Vision memory optimization

* Removed the LLM diagnostics software timer (and its raw job-pointer callback);
  timeout/cancellation now use the transport's per-call timeout, `abort_flag`
  and the monotonic job deadline. Verified cancel, 1 ms timeout, connection,
  tool and vision checks.
* Bounded LLM HTTP transport: 4 MiB request limit, 512 KiB response limit with an
  explicit error (no truncation), overflow-checked bounded growth, PSRAM above
  16 KiB, full cleanup, and zero-copy UTF-8 request bodies when already valid.
* Vision/JSON lifetime: OpenAI-compatible and Anthropic media paths free the
  prepared Base64/data URL and cJSON body immediately after serialization, and
  free `post_data` before parsing the response. Provider reasoning replay and
  tool-call data are preserved.
* `heap_caps_register_failed_alloc_callback()` records size/caps/count/tag from
  an IRAM callback; RTC diagnostics now expose `current` and `previous` boot
  separately. Added production serialize/TLS/response/parse/vision checkpoints.
* HTTP JSON responses are serialized into a reusable 64 KiB PSRAM buffer with a
  bounded 256 KiB fallback; request body limit is 32 KiB (WebIM text still 8 KiB,
  automation 24 KiB). Web UI and Telegram image limits are aligned to 512 KiB.
* Final firmware 3 304 080 B; short diagnostic: internal min 165 187 B,
  PSRAM min 3 330 464 B with a 256 KiB mock long response; no allocation failures.
  Over-limit mock (900 KiB) returns an explicit 512 KiB error, no panic.
* Before/after SHA-256 manifests: 56 accessible files unchanged; identity/soul/
  user untouched. Recovery image still not flashed.

### Memory optimization and runtime stability

* Files API: default listing now returns only valid accessible entries plus
  `invalid_count`/`inaccessible_count` and a compact problem descriptor; damaged
  details are opt-in via `/api/files/problems` with 20/50-item pages.
* Bounded normal listing (`offset`/`limit`, default 100, max 200), 512 KiB JSON
  response cap, 8 KiB request-body cap, 16-level `cap_files` recursion limit.
* `/automations/state` default JSON reduced from 24 305 to 376 bytes; 128 invalid
  objects removed from the normal path.
* RTC crash breadcrumbs and a failed-allocation recorder exposed as
  `/api/status.runtime_diag`; stack high-water marks already present at
  `/api/status?tasks=1`.
* Fixed main-task stack overflow on restart (6 144 → 8 192 B) and increased HTTP
  handler capacity 56 → 64 after `ESP_ERR_HTTPD_HANDLERS_FULL`.
* Data-safety work: fresh 3 MiB DATA backup, logical manifest of 58 files,
  isolated 250/150-file tests, exact-path Memory test IDs, SHA-256 before/after.
  The approved identity.md restoration is 1026 B, SHA-256 `7e1cf620…`.
* Offline recovered DATA image (WL and FAT) generated from the verified manifest;
  all 58 file hashes match; read-only fsck; not flashed.
* Final firmware 3 303 136 B, frontend 211 624 B gzip.

### FATFS corrupted directory entries — audit and containment

* Raw DATA backup (3 MiB) and extracted FAT12 image with SHA-256 checksums.
* `/automations/state`: 128 invalid erased-cluster entries identified via raw
  `readdir` bytes, `stat` errno, and offline `fsck.fat`; the entries are not real
  folders and not a Unicode-only issue.
* File API: strict UTF-8/path validation, invalid/inaccessible counts, safe
  `invalid_name`/`name_hex` representation, no actions on unusable slots, and
  percent-decoded downloads for Unicode/space names.
* `cap_files` rejects invalid UTF-8 before VFS operations.
* FATFS API switched to UTF-8 (with `sdkconfig.defaults`); ASCII, Cyrillic,
  Latvian, café and long names verified end-to-end.
* Files UI: localized corrupted-entry warning and count, damaged rows hidden
  behind an explicit toggle, no Folder/Open/Download/Delete for them.
* No blind deletion/repair: `fsck -a` on a copy removed valid files; the report
  proposes staged offline repair or a fresh DATA image after verified export.
* Final combined firmware 3 299 856 B; frontend 210 966 B gzip.

### Web UI 2.1 — targeted polish

* Memory editor: correct discard+refresh, in-flight edit protection, safe
  missing-file handling, snapshot-based saves and stale-response rejection.
* Automations: fixed actions-column width, 1020 px container-query switch,
  collapsible mobile KPI, header Create action, IDs moved to the editor.
* Web Chat: queued requests no longer show a Stop button that returns 409;
  localized system notices for cancelled/timed-out/failed runs; deduplicated
  model/agent chrome; global model changes locked during any active request.
* LLM Settings: provider selector, unified searchable model + manual ID, main
  reasoning/max-output/timeout fields, configured vs verified capabilities,
  active/saved/restart distinction, sticky SavePanel, and a fixed TDZ load bug.
* Skills: read-only detail dialog and safe SKILL.md content endpoint.
* Docs: web-ui-2.1-polish.md and new screenshots. Firmware 3 296 176 B, frontend
  209 803 B gzip.

### Web UI 2.0 — navigation, Web Chat, status and Skills

* New Agent / Device / Settings navigation with a persisted collapsed state,
  Settings flyout in collapsed mode, last-route restore and Chat as the default
  route. Top bar shows web/Wi-Fi/agent/model/queue and keeps IP/storage out.
* Web Chat 2.0: full-height workspace, session search and Web/Telegram/Automation
  filters, per-session drafts and scroll, dialog header with global model setup,
  real Agent Core lifecycle (queued → context → LLM → tool → result → response),
  elapsed time/model/iterations/tool calls, and per-session Stop that waits for the
  terminal state.
* Composer: auto-grow, IME-safe Enter, image paste/drag-and-drop, previews with
  size and removal, pre-upload limits, localized errors and no half-uploaded files.
* Messages: copy response/code, Retry with confirmation, Continue, timestamps when
  present, existing DOMPurify/Markdown pipeline. Automation drafts are scoped to
  the source session, show the next run and the real default tool set.
* Automations: visible Run Now/Stop, tools checkbox editor, container-query table
  vs cards, history head merge that keeps pagination/scroll/detail state.
* System Status: actionable warning strip and Restart in the actions menu.
* Skills: read-only `/api/skills` catalog backed by the device registry; Lua
  Modules remain separate.
* Accessibility: modal focus trap, initial/restore focus, Escape and
  `aria-labelledby`; shared unsaved-change confirmation.
* Bundle 205 008 B gzip; firmware 3 290 928 B; no new permanent task, no DATA
  format and no NVS/partition-table change.

### Web UI 2.0 — Stage A: truthful automation data

* Automation list and summary now expose the real last execution and live worker
  queue instead of scheduler publication status: separate definition, execution
  and delivery states, compact `last_execution` in state, `runtime` snapshot.
* KPI: Total / Scheduled / Running / Queued / Paused / Failed last run / Next run,
  each an interactive list filter; one-shot completed tasks no longer count as
  active.
* Scheduler capacity is read from the scheduler (`used/max/managed/legacy/free`),
  no hard-coded 32; creation warnings explain full/near-full limits.
* Automations summary and task list refresh together (active/idle intervals,
  visibility, CRUD, cross-tab revision); stale responses are ignored and last good
  data stays visible.
* Unsaved-change protection: shared confirm dialog, guarded route changes and
  Memory/Files/automation editor reloads; the automation editor no longer closes
  silently with edits.
* Web UI bundle 193 750 B gzip; firmware 3 275 424 B.

### Reconciliation lock microfix

* Acquire the automation recursive mutex before the `txn_checked`/`txn_dirty`
  check and the journal read, hold it through repair and dirty-flag updates, and
  unlock on every early return. This prevents a concurrent delete/update from
  racing a stale journal snapshot or losing `txn_dirty`.
* Verified on device: journal injected then task deleted → 404 after reconciliation,
  txn directory empty; following create/run succeeded (lock released).

### Final microfix (Automation Manager)

* Drain confirmation now accepts only `ESP_OK`; other receive errors (not just
  timeout) keep the slot blocked and the exact request id active.
* Transaction reconciliation handles equal revisions explicitly (definition,
  instruction and scheduler consistency), preserves scheduler runtime state when
  it already matches, removes the journal before deleting a definition, checks
  every `remove()` and serializes delete/enable/pause/resume with CRUD.
* Fault-injected equal-revision partial update and deleted-with-journal cases
  verified on device; firmware rebuilt.
* Documentation and firmware size updated.

### Final stabilization (Automation Manager)

* Queue pop is blocked while an execution slot awaits confirmation; the worker
  waits on the exact Agent Core request id, does not treat arbitrary receive errors
  as completion, merges drain usage into the execution record and avoids busy-looping.
* Cancellation before request-id assignment, before retries and after backoff is
  handled; the cancellation flag is kept until final completion.
* Token budget now subtracts a bounded content-based estimate of the actual next
  request context before choosing the output cap; iteration/tool-call/token usage
  accumulates across attempts and drain; `usage_estimated` is persisted.
* Transaction reconciliation is dirty-driven, locked and revision-aware; stale
  journals are discarded, unreadable journals are preserved, commit failures are
  retried, and scheduler state is re-synced after roll-forward.
* Firmware rebuilt (3 268 608 B); docs updated. Misfire `run_once` remains
  experimental.

### Final lifecycle fixes (Automation Manager)

* Execution results are persisted with `delivery=pending` **before** delivery; a
  result that cannot be saved is never sent, and the delivery status is updated
  and persisted afterwards.
* Agent cancellation: `cancel_requested` is not cleared on submission, the timeout
  drain result is checked, and the active slot is held until the Agent Core request
  is confirmed finished; unconfirmed requests block the slot and are recovered only
  when the core is idle.
* One monotonic deadline and one token budget are shared by all retry attempts;
  the next request's context size is included in the pre-call budget check and
  `usage_estimated` is stored in execution history.
* Per-automation tool lists are exclusive (global safe list is not an implicit
  grant) and capabilities are re-checked immediately before execution.
* `agent_task` with `on_change` receives the structured-result contract; an
  unstructured reply is not treated as a change.
* Definition, instruction and scheduler updates use a transaction journal
  (`txn/<id>.json`) with boot/worker reconciliation; the experimental
  `misfire: run_once` option is labelled as such in the UI.
* Web UI rebuilt (189 592 B gzip).

### Reliability audit (Automation Manager)

* **Data safety:** removed automatic DATA FATFS formatting and the boot repair
  path; `format_if_mount_failed` is now disabled. Low space produces a warning and
  only applies automation retention/temp cleanup.
* **Draft security:** fixed a use-after-free in confirmation, bound drafts to an
  owner with a 15-minute TTL and atomic one-time claim, removed LLM-callable
  create/update/delete/run/cancel/confirm paths, and added full instruction,
  schedule, destination and budget to the confirmation UI (Telegram and Web Chat).
* **Crash safety:** journaled atomic writes (`.new`/`.bak`) with boot recovery;
  create/update revision checks and definition/instruction/scheduler updates are
  atomic and roll back on sync failure.
* **Execution:** one critical section for duplicate validation + queue insertion;
  active execution slot held until the Agent Core confirms completion; cancellation
  during the interactive wait is honored and queued-cancel metadata is preserved;
  deadlines/durations use the monotonic clock.
* **Limits:** `max_iterations`/`max_tool_calls` enforced in the Agent Loop before
  operations, per-request `max_output_tokens`, remaining-budget-aware LLM calls,
  conservative token estimation when provider usage is missing.
* **Permissions:** explicit read-only capability allowlist for deterministic tasks,
  per-automation tool list for Agent runs, hard denial of automation/scheduler/
  router/files/Lua/app/MCP/system namespaces.
* **Delivery/results:** execution and delivery status are separate, result is saved
  before delivery, delivery retries twice without rerunning the agent, `notified`
  means successful delivery, threshold monitoring notifies only on state changes,
  baseline/state sizes are capped.
* **Web UI:** draft confirmation cards in Web Chat, capability catalog selector,
  storage/scheduler warnings, real queued/running/completed/failed and delivery
  badges, browser/device timezone notes, refreshed RU/EN strings and bundle
  (189 565 B gzip).
* Documentation: `docs/development/automations.md` and progress file updated with
  the audit results and the remaining experimental `misfire: run_once` caveat.

### Feature:

* Added the Automation Manager on top of the existing scheduler and event router: autonomous task definitions (`reminder`, `agent_task`, `monitoring`, `capability_task`), a single PSRAM-stack worker, a bounded execution queue, execution history with real states, notification policies, deduplication, execution limits and interrupted-run recovery. Definitions and instructions live under DATA/automations; the scheduler entry stays small.
* Added the authenticated `/api/automations` API (CRUD, enable/disable, pause/resume, run now, cancel, history, execution detail, schedule preview, summary, settings, read-only legacy scheduler entries).
* Added the **Automations / Автоматизации** Web UI section with Tasks, Execution history and Scheduler settings, a structured task editor with next-five-runs preview, filters/sorting, compact actions and detail modals.
* Telegram `/tasks`, `/schedule`, `/task_run` and `/task_edit` now use the Automation Manager; natural-language automation drafts are validated and require explicit confirmation (`automation_draft` capability + `auto:ok|no` keyboard).
* Added a read-only capability allowlist for autonomous Agent runs and creation-time rejection of side-effect capabilities for deterministic tasks.
* Extended the scheduler cron parser with comma lists (multi-day weekly), added `cap_scheduler_preview_next()`, per-request token budgets and run token/tool accounting.
* Added a boot-time storage repair for a critically full/corrupt DATA FATFS (PSRAM snapshot, format, restore, recovery defaults) and a free-space guard for automation creation.

* Telegram gained eleven workflow commands: `/schedule`, `/task_run`, `/task_edit`, `/notifications`, `/search`, `/recall`, `/summarize`, `/export`, `/pin`, `/compact` and `/health`. Scheduled tasks run through the agent via the `telegram_scheduled_task` router rule; the rest use existing capabilities or local state.
* Long-term memory can be pinned (`/pin`); pinned items are injected into every request context from a cached block that is rebuilt only when stored items change.
* `/compact` folds the oldest messages into a summary marker without rewriting the stored history; `/compact clear` restores the full context.
* All Telegram keyboards now go through an Interactive Message Manager: one message per interactive process, edited in place, replaced by a final status or deleted on completion. Menus reflect live state (session, model, reasoning, token limit, language, scheduler, skills, files), stale menus are removed, and expiry is enforced by the existing menu worker without a new task.
* Quick-action keyboards are stripped after use; confirmations no longer post extra messages; live progress is deleted on every outcome.
* Fixed a potential use-after-free in the system UI vibration timer: click callbacks and teardown now share a recursive mutex, so the timer handle can no longer be used after deletion.

* Telegram is now a full control surface: a declarative command registry drives dispatch, `/help`, and the native Bot API menu, so commands cannot drift between implementations.
* Added 35 commands covering sessions, LLM settings, memory, skills, scheduler, files and system diagnostics. Destructive operations ask for an expiring inline confirmation.
* Added RU/EN localization with `User.language_code` detection, `/language` (auto/RU/EN) and application-config persistence without per-message flash writes.
* Added `setMyCommands` registration for default, `ru`, `en`, and `BotCommandScopeChat` scopes, with signature-based refresh, three retries and a status snapshot exposed in `/settings` and the Web UI.
* Added inline keyboards, a bounded callback store with TTL, and paginated session/task/file navigation.
* Added one editable live-progress message driven by real Agent Loop phases (stage, elapsed time, model, tool, tool-call count) with a Stop button.
* Added Markdown-to-Telegram-HTML rendering with a plain-text fallback, UTF-8-safe splitting and generated-file delivery for long reports.
* Added photo analysis through the existing media pipeline when the active model supports vision, document forwarding, and an STT provider seam for voice messages.
* Added a Telegram settings section to the Web UI: interface language, live progress, notifications, automatic command registration, registration status and command catalog.

### Fix:

* `setMyCommands`/`sendMessage` no longer require a response buffer, which previously made every Bot API call fail with `ESP_ERR_INVALID_ARG`.
* Command replies no longer pass through Markdown, so skill ids and file paths cannot be mangled by the formatter.
* Chat session display titles are stored in a sidecar file, keeping session ids and history stable.

## 2026-06-04

### Fix:

* Wi-Fi: fixed open-network STA connection by selecting `WIFI_AUTH_OPEN` when `wifi_password` is empty, instead of always requiring WPA2.
* Wi-Fi: validated STA SSID/password length in both app config validation and wifi manager validation, preventing silent truncation and invalid runtime apply.
* Wi-Fi: improved connection result semantics by distinguishing retry-exhausted failure from timeout in `wifi_manager_wait_connected` and startup wait handling.
* Wi-Fi: added startup/connection observability logs (sanitized config summary, disconnect reason/retry context, and fallback details) to speed up field diagnostics.

## 2026-05-19

### Feature:

* Added Markdown preview support in Web Chat. (Related to https://github.com/espressif/esp-claw/issues/36)

### Fixes:

* Web Chat:
  * Append messages immediately instead of waiting for send success. (Related to https://github.com/espressif/esp-claw/issues/36)
  * Use visual indicators for send status and allow retries.
  * Preserve Web Chat history when switching between tabs.
* Board: Adjusted partition table size to accommodate larger bootloaders on some development boards.

### Change:

* **Breaking change**: Renamed the Claw Core write-side session persistence API to context persistence for clearer semantics. Applications should migrate `persist_session` to `persist_context`, `persist_session_user_ctx` to `persist_context_user_ctx`, `claw_core_persist_session_fn` to `claw_core_persist_context_fn`, `claw_session_persist_batch_t` to `claw_core_context_persist_batch_t`, `claw_session_record_t` to `claw_core_context_record_t`, `claw_session_record_type_t` to `claw_core_context_record_type_t`, `CLAW_SESSION_RECORD_*` to `CLAW_CORE_CONTEXT_RECORD_*`, and `claw_memory_persist_session_callback` to `claw_memory_persist_context_callback`. `session_id` and `claw_memory_session_history_provider` are unchanged.

## 2026-05-18

### Feature:

* Added typed raw session history persistence for Claw Core and Claw Memory, preserving the full Agent turn flow: user input, raw assistant tool-call messages, tool results, final assistant messages, and failure notes.
* Preserved raw assistant messages from OpenAI-compatible and Anthropic-compatible backends so tool-call history can be replayed without reconstructing backend-specific message shapes.
* Added indexed append-only session history storage using JSON data records and paired `.idx` entries with offset, length, record type, and backend format.
* Added size-based session compaction and oversized-session blocking. Compaction keeps user and final assistant records, recent tool-turn records, and unfinished current-turn records; blocked sessions return `/new` guidance instead of growing history further.
* Added a Claw Core request gate callback and request-start-only context provider flag for blocked-session rejection and once-per-request history collection.
* Degraded final assistant records to plain text across incompatible backend formats, while skipping unsafe backend-specific tool records.

### Change:

* Replaced `append_session_turn` with the `persist_session` typed record batch callback. Applications should migrate to `claw_memory_persist_session_callback` or provide an equivalent `claw_core_persist_session_fn`.
* Removed `max_session_messages` from `claw_memory_config_t`; session retention now uses size limits and compaction.
* Removed the Claw Memory `mbedtls` private dependency previously used for encoded session headers.

### Fix:

* Preserved Anthropic `redacted_thinking` blocks and propagated tool-result error state when converting tool messages for Anthropic-compatible requests.

## 2026-05-11

### Feature:

* Added Lua access to the SCI sensor for DFRobot-K10. (@rockets-cn, https://github.com/espressif/esp-claw/pull/32)
* Added configurable AP name and password settings for Wi-Fi. (@Karasukaigan, https://github.com/espressif/esp-claw/pull/63) (Related to https://github.com/espressif/esp-claw/issues/41)
* Used a more stable system prompt to improve cache hit rates. (ae_group/esp-claw!133)

### Board:

* Added movecall_cuican_esp32s3, movecall_moji_esp32s3, movecall_moji2_esp32c5. (@MoveCall, https://github.com/espressif/esp-claw/pull/50)
* Added Waveshare ESP32-P4 NANO. (@yuzheyi, https://github.com/espressif/esp-claw/pull/59)
* Added NologoTech Xingzhi-395. (@vaemc, https://github.com/espressif/esp-claw/pull/55)

### Fix:

* Improved patch version compatibility across different IDF versions. (ae_group/esp-claw!134)
* Fixed UTF-8 sanitization in the LLM request body to prevent HTTP 400 errors. (@yuzheyi, https://github.com/espressif/esp-claw/pull/58)
* Preserved thinking blocks and merged consecutive tool results to fix an Anthropic API compliance issue. (@zz6zz666, https://github.com/espressif/esp-claw/pull/40)
* Fixed missing `Console Output` declarations in some development builds. (ae_group/esp-claw!132)

## 2026-05-09

### Fix:

* LLM HTTP transport (`claw_llm_http_post_json`): copy and sanitize JSON request bodies so invalid UTF-8 sequences are replaced before POST, avoiding stack/client issues on malformed input. (https://github.com/espressif/esp-claw/pull/58, Thanks @yuzheyi.)

### Feature:

* Stabilized the system prompt:
  * `activate_skill` now accepts one `skill_id` per call and returns the full Skill markdown document in a `<skill_content>` tool result.
  * Removed automatic active Skill document prompt injection and the `deactivate_skill` flow.
  * Removed time context and part of session context from system prompt to keep it stable.
  * Removed lua async job information from system prompt.

## 2026-05-08

### Refactor:

* **Breaking change**: Removed the LLM Profile concept. You may need to update your LLM configuration accordingly.
  * A forward compatibility transition has been added for now and will be removed in a future release.

## 2026-05-07

### Tools:

* Online Flashing Tool: Supported flashing firmware with different console outputs

### Feature:

* Added the `take_picture` Lua module skill for camera-enabled boards, including a guarded JPEG capture script with filename/directory validation and saved-frame reporting.

* Added `system.heap` APIs to `lua_module_system` for heap capability constants, heap statistics, task stack high-water marks, and current-task stack inspection.

* Added Lua test scripts for web search and IM send capability calls.

* Added Skill Creator guidance and reference material for authoring Lua-backed Skills, including script creation workflow, file tool usage, and runnable script conventions.

### Fix:

* Added WebSocket heartbeat support to Web Chat for improved reliability. (https://github.com/espressif/esp-claw/issues/36)

* Disabled default Lua and system capability registration in shared app capability wiring so applications only enable them explicitly.

### Change:

* Merged Feishu, QQ, Telegram, WeChat, and IM attachment sources, Skills, and docs into the unified `cap_im_platform` component while keeping existing per-platform runtime group IDs and tool names.

* Removed the standalone `lua_module_esp_heap` module and folded its heap introspection APIs into `lua_module_system` as `system.heap`.

* Updated `cap_lua` script management to rely on file tools (`list_dir`, `read_file`, and `write_file`) for discovering and editing scripts instead of a dedicated Lua script listing tool.

### Refactor:

* Renamed six hardware-peripheral Lua modules from `lua_module_*` to `lua_driver_*` (adc, gpio, i2c, mcpwm, touch, uart) to distinguish low-level drivers from higher-level modules. Updated directory names, source filenames, all internal symbols, Kconfig options (`APP_CLAW_LUA_MODULE_*` → `APP_CLAW_LUA_DRIVER_*`), CMake dependencies, `idf_component.yml` entries, and documentation references.

## 2026-05-06

### Feature:

* Merged DHT-family single-wire sensor support into `lua_module_environmental_sensor`, allowing the same module to drive both BME690 (I2C) and DHT11/DHT22/AM2301/AM2302/AM2321/SI7021 sensors via separate Kconfig backends.

* Added MPU6050 chip support to `lua_module_imu`, including a standalone MPU6050 driver (`mpu6050.c`), configurable SDO pin level for I2C address selection, and accelerometer/gyroscope read APIs.

* Reorganized `lua_module_magnetometer` BMM350 driver sources into a dedicated `bmm350/` subdirectory for clearer module structure.

* Added a shared `http_reuse` component that wraps `esp_http_client_init`, `esp_http_client_cleanup`, and `esp_http_client_perform` to transparently reuse persistent HTTP clients across requests to the same endpoint.

* Added Kconfig options for HTTP client reuse, including feature enablement and configurable pool sizing.

* Added pooled client LRU eviction and one-time retry-on-failure handling for reused connections to reduce repeated connection setup and improve robustness.

* Wired `http_reuse` into `claw_core`, `cap_mcp_client`, `cap_web_search`, `cap_im_attachment`, `cap_im_feishu`, `cap_im_qq`, `cap_im_tg`, and `cap_im_wechat`.

* Added an indexed session history file header for Claw memory sessions to retain recent records by offset and rebuild session JSON without scanning legacy tab-delimited lines.

### Fix:

* Improved file descriptor management for WebSocket connections to reduce the issue where Web Chat did not receive reply messages. (https://github.com/espressif/esp-claw/issues/36)

* Adjusted `cap_im_qq` HTTP TX buffer sizing when HTTP reuse is enabled so reused clients keep compatible buffer settings.

* Fixed Feishu inbound image attachment saving to derive file extensions from the downloaded MIME type instead of assuming JPEG. 

## 2026-05-03

### Fix:

* Increased baudrate during flashing to speed up the process.

* Fixed an issue where the device could fail to enter network provisioning after online flashing. (https://github.com/espressif/esp-claw/issues/34)

* Fixed an issue where Web Chat might not receive reply messages from ESP-Claw.

## 2026-04-30

### Feature:

* Added `esp_SensairShuttle` board support for `edge_agent`, including board metadata, peripheral definitions, default board config, and device setup wiring.

* Added shared `app_claw` integration for the new Lua environmental sensor and magnetometer modules, including Kconfig, component dependencies, and Lua module registration.

* Added the `lua_module_environmental_sensor` module with Lua-facing sensor APIs and an `environmental_read.lua` example script.

* Added the `lua_module_magnetometer` module with bundled `bmm350` driver sources, Lua bindings, example scripts, and skill metadata.

* Renamed the `lua_module_bq27220` module to the more generic `lua_module_fuel_gauge`, and refreshed its Lua examples, helper library, and skill docs.

* Added `esp32_p4_eye` board support for `edge_agent`, including board device/peripheral definitions, board defaults, CI build coverage, and early board bring-up for camera, SD power, and LCD panel initialization.

* Added shared `app_claw` support for `lua_module_knob`, including Kconfig and dependency wiring, Lua module registration, a basic rotary encoder demo script, and the related skill metadata.

* Make max tokens configurable

* Sent Feishu `feishu_send_message` responses as Markdown-capable interactive cards with plain-text fallback. Added Feishu inbound rich text `post` message flattening to Markdown text, including styled text, links, mentions, code blocks, horizontal rules, and image/file placeholders.

* Preserved Feishu inbound file names in saved attachment paths while keeping the message hash prefix for uniqueness.

* Added Feishu rich text `post` embedded attachment handling so inline images and media/file elements are queued through the existing attachment save flow.

* Added a guided Edge Agent setup wizard for first-run configuration, covering LLM provider presets, search provider keys, and IM platform setup with built-in WeChat QR login flow.

* Enhanced the Edge Agent web chat experience with local chat session persistence, file upload support, richer status and restart feedback, and updated configuration editing UI.

* Refactored the docs online flashing workflow with a redesigned multi-step flash page, refreshed localized copy, and updated firmware metadata generation for the new tool flow.


### Change:

* Removed the deprecated `application/basic_demo` app and its CI/build rules.

* Simplified the docs flash tool implementation by consolidating firmware selection and flashing logic into the main page flow and removing the old helper modules.

### Fix:

* Fixed the `wifi --apply` flow so updated STA settings are applied immediately, with more reliable AP fallback and reconnect handling in `wifi_manager`.



## 2026-04-29

### Feature:

* Updated the emote layout asset to change the GFX label scroll speed.

* Refactored the Web Config interface:
  * Introduced support for fine-grained configuration controls 
  * Added a basic online chat module.

* Added a boot-complete startup trigger event in the shared app and Basic Demo startup flow, plus a disabled-by-default router rule example that runs `hello.lua` on boot.

* Added support for the following third-party development boards:
  * `m5stack_cores3` (PR #5, contributed by @imliubo)
  * `m5stack_sticks3` (PR #6, contributed by @imliubo)
  * `dfrobot_k10` (PR #28, contributed by @wxzed)
  * `lilygo_t_display_s3` (PR #14, contributed by @terry-cook)

* Added shared `app_claw` support for the pure-Lua SSD1306 module, including Kconfig and dependency wiring so SSD1306 scripts and skills can be pulled into app builds that enable Lua support.

* Enhanced CI board builds to support optional brand-specific board paths, emit `board_brand` in merged binary metadata, and append ESP32-P4 revision suffixes to generated merged binary artifacts while recording `rev` in the output JSON.

* Added shared `app_claw` support for `lua_module_lcd`, including Kconfig, component dependency, and Lua module registration wiring so LCD scripts can be enabled from shared app builds with Lua support.

* Increased the Claw capability tool result buffer to 32 KB so larger tool responses can be returned. Updated `cap_files` file reads to reject oversized files before reading and return an explicit error when the file exceeds the max read limit.
  
* Increased Claw memory session message buffers to 4096 chars.
  
* Raised the Edge Agent tool iteration limit to 32 for longer multi-step interactions.

* Updated Claw memory Session History collection to size its JSON buffer from retained session records instead of worst-case configuration limits, reducing unnecessary heap usage for short histories.

* Added the `edge_agent` demo application with Wi-Fi setup, HTTP management UI, FATFS image content, Lua script examples, skill assets, router rules, scheduler rules, and partition defaults.

* Added shared application components for Claw capability wiring, CLI support, Lua module registration, captive DNS, display arbitration, emote rendering, settings storage, and Wi-Fi management.

* Added Edge Agent web APIs and frontend pages for configuration, status, file access, capabilities, Lua modules, and WeChat integration.

* Added I2C Lua module: Introduced support for hardware I2C bus initialization, device scanning, and standard register read/write operations.

* Added UART Lua module: Introduced UART port open/close, polling-based read/write and line reads, with a basic demo script.

* Added ADC Lua module: Introduced ADC channel creation, reading, and closing operations, with a basic demo script.

* Added file copy and move operations to `cap_files`, including automatic parent directory creation and rename fallback when direct moves are not available.

* Reworked `cap_time` to use SNTP-based synchronization, added on-demand current time retrieval, and injected a time context provider for relative date reasoning in `claw_core`.

* Added standard directory-based skill packaging with JSON frontmatter, generated skill sync tooling, and migrated shipped capability, memory, and Edge Agent skills from flat markdown files to `SKILL.md` directories.

* Added Lua module build and sync tooling for generated builtin Lua module/script skills, including module docs, script source metadata, shared Lua sync helpers, and the `lua_led_strip_switch` skill.

* Updated the ESP32-S3 DevKitC-1 breadboard UAC codec lifecycle to separate open/start/stop/close handling, track stream state, reuse device handles, and close devices on delete or disconnect.

### Change:

* Migrated selected Basic Demo updates into Edge Agent, including app configuration handling, HTTP UI updates, Lua module wiring, and default SDK configuration changes.

* Moved `dfrobot_k10` and other shipped board definitions into vendor-specific subdirectories, and relocated the LilyGO T-Display-S3 board assets from `basic_demo` to `edge_agent`.

* Reorganized Lua module documentation and examples into `docs/`, `lua_scripts/test`, and `lua_scripts/lib`, replacing per-module `skills_list.json` files with generated skill sources.

### Fix:

* Persisted failed `claw_core` agent turns to session history so follow-up turns can see prior failure traces.
* Cleared context outputs before collection across Lua jobs, tool catalogs, memory providers, and skill prompts so failed collection paths do not leak stale content.

* Fixed LilyGO T-Display-S3 LCD startup behavior.

## 2026-04-28

### Fix:

* Reduced `httpd` task stack pressure in Edge Agent by moving large configuration and WeChat login status structures from stack allocation to heap-backed buffers across the config and WeChat HTTP handlers.

## 2026-04-27

### Feature:

* Added microsecond delay support to `lua_module_delay`.

* Extended `lua_module_mcpwm` with dual-channel output support, updated the MCPWM demo script, and refreshed the related skill guide.

## 2026-04-21

### Refactor:

* Simplified skill activation and deactivation inputs from single `skill_id` to batch-oriented `skill_ids`, and added `all=true` support for clearing active skills.
* Updated skill manager results to echo requested skills and keep session-visible capability groups in sync after batch operations.
* Updated the display skill guidance.

### Feature:

* Synced builtin Lua scripts from component `lua_scripts` directories into `basic_demo`, replacing the old scattered `fatfs_image/scripts/builtin` layout.
* Added `sync_component_lua_scripts.py` and extended CMake sync flow so builtin scripts and generated manifests can be maintained automatically.
* Added router example scripts for LLM analyze and message/file publishing, then removed the send-message and send-file examples to narrow the shipped set.

### Fix:

* Preserved reasoning content in tool-call history across `claw_core` and OpenAI-compatible LLM backend flows.
* Updated `cap_lua` skill docs to prefer reusing existing scripts before creating new ones.
* Refined capability skill documentation and tightened `cap_router_mgr` guidance to reduce ambiguous tool usage.

## 2026-04-20

### Refactor:

* Simplified `cap_lua` argument handling so `lua_run_script` and `lua_run_script_async` only forward explicit `args` payloads instead of auto-merging agent session context.
* Simplified `event_publisher.publish_message` to require a table input with explicit `source_cap`, `channel`, `chat_id`, and `text` fields.
* Removed runtime `taskYIELD` behavior from the Lua timeout hook and relaxed the hook cadence to run every 1000 instructions.
* Normalized JSON number handling in Lua runtime to always push numbers as Lua numbers instead of preserving integer form.
