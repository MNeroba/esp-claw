# Stabilization pass — 2026-12-11

Base audit: `7b743c0985f1bc44a1e53af017a0dbe9d2ccafa3`.
Target: ESP32-S3 N16R8, ESP-IDF 5.5.3. This pass does not change the flash
layout, XIP/PSRAM/GPIO38 configuration, LLM providers/models, DATA/NVS format,
or the C/ESP-IDF/FreeRTOS architecture. Hardware/destructive gates remain
separate and require owner agreement.

## Status

| # | Priority | Area | Status | Evidence / residual |
|---|---|---|---|---|
| 1 | P0 | Memory compaction | **DONE** | `60dcf2e4`, `94606b25`: bounded builder, lossless serialization, long-line reader, fail-closed OOM/I/O/full-FS tests, ASan/UBSan. |
| 2 | P0 | Memory source of truth | **DONE** | `e7d3ef21`, `d5c88980`, `92b22f06`: `records_revision` in the index, boot/write reconciliation from `memory_records.jsonl`, degraded health exposed in `/api/status` and the Status UI, health snapshot under the write lock, duplicate-store and compaction-boundary tests. Device: index revision matched an independent FNV-1a 64 of the 485-byte records file after reboot. |
| 3 | P1 | Pair transactions | **DONE** | `45519074`: journal v2 with prior CRCs; conservative v1 recovery; same-size/corrupt/truncated tests. |
| 4 | P1 | Automation consistency | **DONE** | `e68e1337`: readdir errors fail closed; store mutex around definition/instruction publication and execution snapshot; recovery tests. |
| 5 | P1 | Agent Core lifecycle | **DONE** | `4cefeb9f`, `c079be98`: per-receiver wake bits, teardown mask, multi-receiver dispatch and lifecycle/tool-loop tests; `out_message` now carries an additive `incomplete` flag. |
| 6 | P1 | API/config security | **DONE** | `e745cebb`: 16-container/2048-token pre-parse bound, config rollback fail-closed, endpoint matrix and fault tests. |
| 7 | P1 | Attachment lifecycle | **HOST-VERIFIED** | 48-row table is statically bounded at 448 B/row and 21 KiB/handle; store recursive lock, TTL/GC, quarantine, corrupt/missing manifest, fence reuse and pin tests pass. Residual: non-cooperating writers bypass the store lock. |
| 8 | P1 | Backup/export | **HOST-VERIFIED** | 17 backup tests + 24 folder-archive tests pass: pagination, readdir/stat errors, Unicode/long names, TAR bounds, hash budget, post-download re-list and replacement rejection. Residual: mutation after the final re-list; files above the 8 MiB per-request hash budget force an explicit export error. Streaming SHA-256 is covered for 0 B–8 MiB by `tools/tests/files_hash_budget` (`789857f5`). |
| 9 | P1 | RGB indicator | **DONE (host)** | `e167f103`, `0aa02fad`: 1/50/100% scaling and channel order tests; RU/EN wording clarifies "Applied" is driver acknowledgement, not physical brightness; Status UI shows a degraded memory card. Device visual check pending. |
| 10 | P1 | Memory/perf | **HOST-VERIFIED / PARTIAL** | Context-budget, session-memory and history-checkpoint suites pass; estimators reject oversized/deep input and preserve messages. Encoded-image payloads are measured in [media-memory-bounds](media-memory-bounds.md): 128/256/512 KiB inputs produce 174,786/349,550/699,074 B data URLs (1.33x), with raw+payload peaks ≈305/605/1.21 MiB. Device idle-after-boot evidence is recorded in [hardware-validation](hardware-validation-2026-12-11.md): internal free 184,463 B, PSRAM free 5,364,044 B, largest 5,242,880 B. Request-peak PSRAM/heap and visual RGB still require the interactive pass. |

## Memory consistency contract

* `memory_records.jsonl` is the append log and the only source of truth.
* `memory_index.json` carries `records_revision` =
  `fnv1a64:<16 hex>:<decimal byte size>` computed from the exact retained bytes.
* `memory_index.json` and `MEMORY.md` are one recoverable pair.
* At boot, after pair recovery, a missing/mismatched revision rebuilds the
  derived pair from records. Summary ids/labels, `next_summary_id` and the
  digest watermark are preserved where valid; raw records are never rewritten.
* A failed rebuild does not abort boot. `claw_memory_get_health()` reports
  `DEGRADED`, `claw_memory_is_ready()` is false, and writes/memory reads return
  explicit errors until a later write/boot reconciles successfully.
* Store/update/forget reconcile before mutation, so a duplicate-store early
  return cannot report success over stale derived files. An append that cannot
  publish the pair returns an error and marks degraded.
* Compaction publishes the index/MEMORY.md pair carrying the revision of the
  exact new records bytes, then rewrites records atomically. If the rewrite
  fails, the old records remain and the next boot/operation rebuilds from them.
* Residual: host tests do not prove FATFS rename durability/power-loss
  ordering; FNV detects accidental divergence, not adversarial writers; a
  failed compaction digest watermark can be newer than the retained records.

## Core response wake-up contract

A completed response push broadcasts one event-group bit per registered
receiver. Receivers clear only their own bit; the shared bit remains the
teardown/fallback signal. Teardown signals the whole registered mask before
waiting for readers. The fallback path (24th receiver or busy mailbox lock)
re-scans every 50 ms within the caller's deadline.

## Core out_message truth

The `agent/out_message` event payload now always carries
`incomplete: true|false` alongside `status`, so Telegram/Web Chat/automation
consumers can distinguish a truncated final answer from a complete one. The
core outcome fields remain the authority; the event flag is additive and does
not change the text or delivery order.

## API bounds

Every HTTP JSON body is a complete object, duplicate-key-free, NUL-free and at
most 32 KiB. Before cJSON parses it, the shared reader rejects more than 16
nested containers or 2048 structural tokens (containers, strings, commas,
colons), counting outside strings only. This bounds recursion on the 12 KiB HTTP
task stack and worst-case cJSON allocation. Config saves refuse to start when
the previous 45-field snapshot cannot be read, so rollback is never silently
unavailable.

## Scheduler UTF-8 truncation (device finding)

`cap call scheduler_list {}` on the device showed long Russian schedule text
ending in a replacement glyph (`Ф�`). The fixed 256-byte scheduler text was
copied with byte-wise `strlcpy`, splitting a UTF-8 sequence. `cap_scheduler_store`
now copies with a validating UTF-8 bounded copier: complete sequences are kept,
an incomplete or invalid source sequence truncates the field instead of being
emitted. A host regression covers ASCII boundaries, Cyrillic boundaries and
pre-existing invalid source bytes.

## Scheduler payload bound

A scheduler `payload_json` field is an opaque JSON document; silently truncating
it to 511 bytes could produce invalid JSON. The loader now keeps it only when it
fits and otherwise drops it explicitly (event default `{}`), with one warning.
The device `scheduler_list` re-check returned 6 entries whose payloads all parse
as JSON, with no replacement characters.

## Automation recovery hardening (device finding)

During the hardware pass, `/automations/state` contained at least one FATFS
directory entry whose name cannot be represented as a path (`readdir` returns
`?`, `opendir` fails with `EINVAL`). The legacy recovery walker now validates
entry names and `stat()`-confirms a child directory before recursing, logs one
warning for unrecoverable names, and continues instead of failing the whole
automation manager. Valid entries are still recovered; the unreadable entry is
left untouched for an operator. The observed DATA entry itself is not modified
by this change.

## Hardware gates still open

FATFS power-loss/rename durability, BLE presence, Wi-Fi reconnect stress,
Telegram live send/retry, MCP SDK, restore/migration and MODE-01 semantics need
the board or owner decisions. No hardware test is implied by the host evidence
above.
