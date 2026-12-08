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

- JSON response hard cap: 256 KiB (`HTTP_SERVER_JSON_MAX_RESPONSE`), serialized
  into a bounded buffer; oversized responses are rejected instead of silently
  truncated;
- JSON request body cap: 32 KiB (`HTTP_SERVER_JSON_MAX_BODY`); WebIM text is
  separately capped at 8 KiB and automation at 24 KiB;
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

Final combined image: **3 304 080 B** firmware, **211 624 B** frontend gzip.
After final boot: internal RAM free **174 251 B**, minimum free
**164 867 B**, PSRAM free **4 612 556 B**, minimum **4 543 180 B**, DATA free
**2 646 016 B**.
The main-task stack increase costs about 2 KiB; the minimum is about 1.1 KiB
below the pre-change measurement, while the FATFS listing path no longer
allocates 128 objects for the damaged state directory.

## 6. Limitations

- The 128 damaged directory entries remain; containment is not repair.
- The offline recovered image is not flashed and has non-fatal `.`/`..` fsck
  warnings from the image generator.
- The recovered `identity.md` is the user-supplied 1026-byte version; the old
  in-browser 1023-byte buffer is not available for byte-for-byte comparison.
- Crash breadcrumbs cover boot, HTTP JSON, LLM diagnostics and production
  serialize/TLS/response/parse/vision hooks; automation/tool execution still
  has no dedicated checkpoint.
- The allocation recorder is limited to selected HTTP/LLM allocation sites, not
  a global allocator wrapper.
- Base64 copies are reduced in the OpenAI-compatible and Anthropic media paths, but one serialized JSON copy is still unavoidable.
- Bounded scans reduce peak memory but do not globally serialize concurrent
  filesystem operations.
- XIP-off experimental build was not completed: the production config already
  enables PSRAM instruction/rodata placement, and the isolated build-dir
  override did not change the generated sdkconfig. No incompatible build was
  flashed.
- Main-task stack was increased by 2 KiB; this is a stability/RAM tradeoff.

## 7. Phase 2 — LLM, Vision, OOM diagnostics (baseline `3fb20d33`)

### FreeRTOS timer lifecycle

The diagnostic job no longer owns a `TimerHandle_t`. The previous
`xTimerStop(..., portMAX_DELAY)` / `xTimerDelete(..., portMAX_DELAY)` did not
guarantee that a running Timer Service callback had returned. The timer and its
raw `llm_test_job_t *` callback are removed.

Timeout is now bounded by:

- the transport's per-call `timeout_ms`, enforced by `claw_http_send()`'s
  100 ms polling loop and `esp_http_client` timeout;
- `allow_request()` checking the monotonic job deadline between calls;
- cancellation through the existing `abort_flag`.

There is no timer command queue, no callback-after-free window, and no error
path for failed timer commands. A call can start just before the job deadline
and run up to one per-call timeout; the job budget is therefore a bound with a
documented one-call overshoot rather than a hard interrupt.

Observed checks:

| Check | Result |
| --- | --- |
| Cancel immediately after start | `cancelled`, done, no panic |
| Provider timeout (`llm_timeout_ms=1`) | `timeout`, done, no panic |
| Normal connection check | completed in 3 044 ms |
| Tool round trip | completed in 5 617 ms |
| Vision diagnostic | completed in 4 771 ms |

### Bounded LLM transport

`claw_llm_http_transport.c` now:

- rejects request bodies above **4 MiB** before allocation;
- rejects response JSON above **512 KiB** without truncation, returning
  `LLM response exceeds 524288-byte limit`;
- checks `size_t` overflow and the remaining capacity before each append;
- grows 4 KiB → 8 KiB → 16 KiB internally, then moves buffers above
  **16 KiB** to PSRAM with `heap_caps_malloc(MALLOC_CAP_SPIRAM)`;
- uses `heap_caps`-backed PSRAM for large response bodies and frees every
  temporary buffer on success and failure;
- validates UTF-8 first and borrows the caller's immutable body when it is
  already valid; `sanitize_utf8_body_copy()` is only called for invalid input;
- does not silent-truncate JSON and does not reduce the user's `max_tokens`.

### JSON / Vision copies

- `build_chat_body()` still owns a cJSON tree and one serialized `post_data`;
  the tree is deleted immediately after serialization.
- OpenAI-compatible media path now frees the cJSON body and
  `claw_media_prepared_t` (including the first Base64 data URL) immediately
  after `cJSON_PrintUnformatted()`, then frees `post_data` immediately after the
  HTTP call — before response parsing. At network time only the serialized body
  remains.
- Anthropic media path frees the prepared data URL after `parse_data_url()`,
  frees the detached Base64 string after it is copied into cJSON, and frees the
  cJSON body before the request.
- OpenAI Responses media path already frees each prepared asset after adding
  its URL copy.
- Provider-specific reasoning replay, tool-call arrays and session-history
  fields are retained; only already-serialized temporary structures are
  released earlier.

### HTTP JSON limits

- Response serialization uses a reusable **64 KiB PSRAM** buffer for ordinary
  responses and a bounded **256 KiB** buffer for larger pages. It never calls
  the unbounded `cJSON_PrintUnformatted()` for response bodies.
- JSON request body limit is now **32 KiB** (was 8 KiB hard-coded). WebIM text
  remains capped at 8 KiB and automation has its own 24 KiB reader; 12 KiB JSON
  test bodies are accepted and validated.
- Responses over 256 KiB fail explicitly instead of being silently truncated.

### OOM and panic diagnostics

- `heap_caps_register_failed_alloc_callback()` is registered at boot.
- The callback is `IRAM_ATTR`; it records size, caps, count and a subsystem tag
  with atomics only. It does not allocate, log, read flash or block. The
  callback receives a function-name pointer that may be in flash, so it is not
  dereferenced; targeted callers supply tags (`JSON`, `PARS`, `LLMT`).
- RTC diagnostics are split into `current` and `previous`; `http_server_diag_boot()`
  rotates them before new breadcrumbs. At restart, `previous` contained the
  prior boot's stage 11 / sequence 63 / min 164 531 B, proving preservation.
- New checkpoints: context/serialize 41, TLS/HTTP 42, response received 43,
  JSON parse 44, vision 46. A weak core hook is overridden by the HTTP
  diagnostics component, so core does not depend on the HTTP component.

### Image limits

Web UI and Telegram inbound image limit are now **512 KiB**, matching the
media pipeline/default LLM image limit. The diagnostic image is synthetic and
small; 128/256/512 KiB production images were not exercised.

### Measurements (same device, diagnostic and mock scenarios)

| Metric | Short connection | Tool round trip | Vision diagnostic |
| --- | ---: | ---: | ---: |
| --- | ---: | ---: | ---: |
| Duration | 3 044 ms | 5 617 ms | 4 771 ms |
| Internal free | 174 511 B | 174 511 B | 174 511 B |
| Internal minimum | 165 187 B | 165 187 B | 165 187 B |
| Internal largest block | 90 112 B | 90 112 B | 90 112 B |
| PSRAM free | 4 662 352 B | 4 659 956 B | 4 659 956 B |
| PSRAM minimum | 4 543 080 B | 4 543 080 B | 4 543 080 B |
| PSRAM largest block | 4 587 520 B | 4 587 520 B | 4 587 520 B |
| Allocation failures | 0 | 0 | 0 |
| Panic/reset | none | none | none |

Mock long-response checks used a local OpenAI-compatible endpoint (no user
session, no provider cost). The mock returned valid `choices[].message.content`
with the connection marker:

| Mock content | Result | Duration | PSRAM minimum | PSRAM free after | Internal min |
| ---: | --- | ---: | ---: | ---: | ---: |
| 256 KiB | completed | 1 360 ms | 3 330 464 B | 4 666 648 B | 161 099 B |
| 900 KiB | explicit `524288-byte limit` error | 2 806 ms | 3 330 464 B | 4 118 160 B (transient) | 161 099 B |

The 256 KiB mock is larger than 32K tokens of plain text and exercises the
bounded growth / PSRAM / parser path. The 900 KiB over-limit case returns a
clear error instead of truncating; its PSRAM free value settles back toward
baseline. The earlier 1.2 MiB run belonged to the previous 1 MiB-cap build and
is not counted as a 512 KiB-cap result. Exact 16K/32K-token provider responses and 128/256/512 KiB vision
images were **not** executed; no production session was created.

### Resource result

Final image: **3 304 080 B** firmware, **211 624 B** frontend gzip.
After the peak tests: internal free **174 543 B**, minimum **161 099 B**,
largest **90 112 B**; PSRAM free **4 666 576 B**, minimum **3 330 464 B**,
largest **4 587 520 B**; DATA free **2 646 016 B**. The minimum PSRAM includes
the 256 KiB mock response parse; idle free returns to ~4.66 MiB.

The 64 KiB reusable JSON buffer and the 2 KiB main-stack increase are fixed
costs; the response and request paths are now bounded instead of growing with
the provider body. The observed internal minimum is about 0.4 KiB below the
previous phase and the PSRAM free value is about 64 KiB below it, which is the
expected fixed-buffer tradeoff.

### Data safety

Before phase-2 tests a fresh logical manifest was taken (56 accessible files,
134 076 B). After all diagnostics it was compared by path and SHA-256:
**no file changed, none added, none missing**. `identity.md` remains 1026 B
`7e1cf620…`, `soul.md` 1706 B, `user.md` 2299 B. No test session or user chat
history was created by the diagnostic tests. The prepared recovery image was
not flashed.
