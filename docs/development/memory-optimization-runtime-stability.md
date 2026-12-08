# Memory optimization, runtime stability and data safety

Baseline: `main` after `204f0cdc` (FATFS containment `bc1dd7be` plus docs).
Device: ESP32-S3 N16R8, appended firmware only; DATA/NVS/SYSTEM/partition
table were not rewritten.

## 0. Data safety first

### Backups

Before changing firmware or filesystem code:

| Artifact | Path (outside the repo) | Size | SHA-256 |
| --- | --- | ---: | --- |
| Raw DATA storage (WL+FAT12) | `/Users/mneroba/EspClawBackups/memory-opt-2026-12-08/data-storage-pre-memory-opt.bin` | 3 145 728 B | `d103c471b68135e9858ec883cc41ed665fc3e8353198418a838dabb252796ebe` |
| Logical export before changes | `.../logical/manifest.json` | 58 files / 148 875 B | per-file SHA-256 in manifest |
| Logical export after changes | `.../logical-final/manifest.json` | 58 files / 149 592 B | per-file SHA-256 in manifest |

The logical export contains only accessible, valid paths; the 128 corrupt
`/automations/state` slots are counted but never downloaded or used.

### Test isolation

- Test files were created only in `/test-memory-opt` (250 files) and
  `/test-pagination` (150 files); both directories were deleted after the tests.
- No real user file was used for save/delete/concurrency tests in this pass.
- Memory editors now expose stable test IDs based on the **exact path**:
  `data-testid="memory-editor-/memory/identity.md"`,
  `memory-save-/memory/identity.md`, `memory-discard-/memory/identity.md`.
  The prior index-based lookup that caused the identity incident was removed
  from the test approach.

### User file verification

Before/after logical exports were compared by path and SHA-256:

- 57 of 58 files unchanged, including `soul.md` and `user.md`;
- only `/memory/identity.md` changed, intentionally and with explicit approval.

The user supplied the original Identity Card. It was stored first as a
candidate (1026 B, SHA-256
`7e1cf62029f7baebe0c8696fc992baf6bf925bd963fa12c09cf30bfe6bb7f990`), then
written to `/memory/identity.md` only after approval. The device reads back
exactly that hash. Earlier local backups and development images were searched;
they contained only the 309 B recovery seed, not the 1023 B editor content.

## 1. FATFS listing memory safety

The old default listing built one cJSON object for every damaged slot: 129
objects for `/automations/state`, 24 305 bytes of JSON. The new default:

- returns only valid accessible entries;
- returns `invalid_count`, `inaccessible_count` and a compact `problem` object;
- never builds a path or stats damaged slots during the default listing.

Measured response for `/automations/state`:

| | Old | New |
| --- | ---: | ---: |
| JSON bytes | 24 305 | **376** |
| Entry objects | 129 | **1 valid** |
| Invalid entry objects | 128 | 0 |

Detailed damaged entries are opt-in:

```http
GET /api/files/problems?path=/automations/state&offset=0&limit=20
```

Each page is bounded (default 20, maximum 50) and includes `name_hex`,
`encoding_lossy`, `stat_ok`, `stat_errno`, `stat_is_dir`, `stat_size`,
`error`, `total`, `offset`, `limit`, `has_more`. A 5-entry page is 1 020 B;
a 50-entry page is bounded by the same limit.

Normal listing pagination:

- `offset`/`limit`, default 100, maximum 200;
- `total` and `has_more`;
- Files UI loads further pages on demand and shows a “Load more” control;
- 250-file isolated directory: page 1 = 100 rows, page 2 = 250 rows.

Other bounds:

- JSON response hard cap: 512 KiB (`HTTP_SERVER_JSON_MAX_RESPONSE`); oversized
  responses are rejected instead of silently truncated;
- JSON request body remains capped at 8 KiB;
- `cap_files` recursive listing depth capped at 16;
- client folder archive already capped at depth 3 and 50 files.

Repeated 100× default listing + 20-entry problem page:

- internal free before/after: 174 067 → 173 911 B;
- minimum internal free stayed 166 219 B at that measurement (before the
  main-stack increase);
- no monotonic growth; no alloc failure recorded.

## 2. Runtime stability

### Crash breadcrumbs

New RTC-backed, allocation-free breadcrumb (no task, no flash writes):

| Stage | Meaning |
| ---: | --- |
| 1 | application boot after HTTP start |
| 10 | JSON response start |
| 11 | JSON response sent |
| 20 | JSON body parse start |
| 21 | JSON body parsed |
| 30 | LLM diagnostics worker start |
| 31 | LLM diagnostics worker done |

Exposed as `/api/status.runtime_diag` alongside `free/minimum internal`,
PSRAM, sequence, uptime and reset reason. After a panic the last stage survives
a software reset. Current sample reports stage 11 and no allocation failures.

### Failed allocation recorder

`http_server_runtime_diag_note_alloc_failure(size, tag)` records a bounded
count, size and tag at JSON print/body allocation and LLM test-job allocation
failure points. This is deliberately not a global allocator replacement; it
covers the HTTP/LLM paths where peak memory is most likely to fail.

### Stack high-water marks

`/api/status?tasks=1` already reports per-task
`stack_high_water_mark_bytes`. Sample: `httpd` 7 932 B, `automation` 12 480 B.
No new stack telemetry task was added.

### Main-task stack overflow found and fixed

A real restart regression was reproduced from serial logs:

```text
***ERROR*** A stack overflow in task main has been detected
```

after the root agent started, before HTTP was available. The critical finding
was `ESP_ERR_HTTPD_HANDLERS_FULL` in an earlier boot: adding
`/api/files/problems` and `/api/skills/content` exceeded the old 56-handler
limit. The handler limit is now 64. The main task stack was raised from
6 144 to 8 192 B. Two consecutive API-triggered restarts then completed with
`Software restart` and no stack overflow.

This costs about 2 KiB internal RAM; it is a deliberate stability tradeoff and
is visible in the lower minimum-internal measurement below.

### LLM diagnostics timer

Reviewed the existing timeout timer:

- `timeout_timer_cb` only touches the job while it is alive;
- `stop_timeout_timer()` calls `xTimerStop(..., portMAX_DELAY)` and
  `xTimerDelete(..., portMAX_DELAY)` before `release_job_resources()` and before
  the job is freed;
- no callback can run after the stop command is processed.

No additional timer/UAF change was necessary. Streaming and a new runtime were
not added.

### JSON/Base64 and concurrency

- JSON object count for damaged listings is reduced by 128 objects and the
  response is 98.5 % smaller.
- JSON response size is capped.
- Base64 image paths were not duplicated/refactored in this pass; this remains a
  known follow-up.
- Heavy file scans are bounded by pagination/depth, but there is no global
  serialization mutex; concurrent HTTP workers can still perform bounded scans.

## 3. Offline DATA recovery image

Prepared **offline only**, on copies; nothing was flashed.

- Recovery tree rebuilt from the verified post-change logical manifest
  (58 files, 149 592 B).
- Generated raw WL image: `data-recovered-wl.bin`, 3 145 728 B,
  SHA-256 `72855fb1d55b877643780e35e1bdb6781c54d3bde3e2e211fc45b37250991734`.
- Extracted FAT image: `data-recovered-fat.img`, 3 104 768 B,
  SHA-256 `ad2021c53f513e59eba02b8fd3f8790ef7c6cd561f0038f91cd4a06c0ff6d225`.
- `mtools` extracted all 58 files; every size and SHA-256 matches the manifest.
- Read-only `fsck.fat -vn` reports only generated-directory `.`/`..` warnings;
  it does not report the old 128 bad entries. It is not flashed.
- `recovery-manifest.json` records all hashes and `flashed: false`.

The old corrupt entries remain on the device and were not deleted, repaired or
formatted.

## 4. Checks

| Check | Result |
| --- | --- |
| Raw DATA backup | 3 MiB, SHA-256 recorded |
| Logical export | 58 files, 58 hashes verified |
| Before/after user files | only approved `identity.md` changed |
| Isolated 250-file pagination | API 100 + 150; UI 100 → 150 |
| Damaged listing | 376 B, 1 valid object, 128 counted |
| Problem pagination | 5/50 caps, total 128, has_more |
| Repeated listing | internal free stable, no alloc failures |
| Runtime breadcrumbs | present, persist across restart |
| Main-stack restart | two restarts, no panic |
| Handler limit | 64; boot regression fixed |
| Stack HWM | reported for 22 tasks |
| Recovered image | 58 files hash-identical; read-only fsck |
| DATA/NVS/partition changes | none; app partition only |

## 5. Resource result

Final combined image: **3 303 136 B** firmware, **211 624 B** frontend gzip.
After the final restart: internal RAM free **174 387 B**, minimum free
**165 191 B**, PSRAM free **4 731 752 B**, DATA free **2 646 016 B**.
The main-task stack increase costs about 2 KiB; the minimum is about 1.1 KiB
below the pre-change measurement, while the FATFS listing path no longer
allocates 128 objects for the damaged state directory.

## 6. Limitations

- The 128 damaged directory entries remain; containment is not repair.
- The offline recovered image is not flashed and has non-fatal `.`/`..` fsck
  warnings from the image generator.
- The recovered `identity.md` is the user-supplied 1026-byte version; the old
  in-browser 1023-byte buffer is not available for byte-for-byte comparison.
- Crash breadcrumbs cover boot, HTTP JSON and LLM diagnostics; they do not yet
  cover every scheduler/automation/capability path.
- The allocation recorder is limited to selected HTTP/LLM allocation sites, not
  a global allocator wrapper.
- Base64 copies were not reduced in this pass.
- Bounded scans reduce peak memory but do not globally serialize concurrent
  filesystem operations.
- Main-task stack was increased by 2 KiB; this is a stability/RAM tradeoff.
