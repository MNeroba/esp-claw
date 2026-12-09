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

Final combined image: **3 306 624 B** firmware, **211 624 B** frontend gzip.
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

Final image: **3 306 624 B** firmware, **211 624 B** frontend gzip.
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

## 8. Phase 3 — XIP, context budget, admission and diagnostics (baseline `ac422785`)

### XIP experiment

The previous override failed because `CONFIG_SPIRAM_XIP_FROM_PSRAM=y` is a
Kconfig helper that selects **both** `SPIRAM_FETCH_INSTRUCTIONS` and
`SPIRAM_RODATA`. Overriding only the two child options was immediately undone.

The corrected method is a separate SDKCONFIG and build directory; reproducible
fragments and commands are in
[`docs/development/xip-experiments/`](xip-experiments/README.md).

```bash
idf.py -B /tmp/xipB -D SDKCONFIG=/tmp/xipB-config build
idf.py -B /tmp/xipC -D SDKCONFIG=/tmp/xipC-config build
```

The final `build/config/sdkconfig.h` was checked, not the inputs:

| Config | XIP_FROM_PSRAM | FETCH_INSTRUCTIONS | RODATA | Result |
| --- | --- | --- | --- | --- |
| A production | y | y | y | current default |
| B instructions PSRAM | n | y | n | built |
| C both Flash | n | n | n | built |

Build results (same source, separate build directories):

| Config | Firmware | `.flash.text` | `.iram0.text` | `.dram0.data` | `.dram0.bss` | `.ext_ram.bss` |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| A | 3 306 624 B | 2 327 126 | 119 383 | 27 548 | 46 248 | 25 544 |
| B | 3 305 712 B | 2 326 926 | 118 995 | 27 408 | 46 232 | 25 544 |
| C | 3 304 928 B | 2 326 754 | 118 615 | 27 228 | 46 216 | 25 544 |

Linker-reserved instruction ranges are 2 327 126 / 2 326 926 / 2 326 754 B
for A/B/C; rodata ranges are 831 368 / 831 192 / 831 144 B. The static section
delta is small; the meaningful difference is the runtime XIP copy into PSRAM.

A is the only runtime-measured configuration:

- registered PSRAM heap 5 172 368 B;
- PSRAM free 4 666 776 B, largest 4 587 520 B;
- Internal RAM free 174 523 B, minimum 165 423 B, largest 90 112 B.

B/C were **not flashed**. Their runtime Internal RAM, registered PSRAM heap,
free PSRAM/largest block and stack behavior were therefore not measured.
Stack constants are unchanged: main 8 192 B, httpd 12 288 B, llm_test 8 192 B;
httpd may use a PSRAM stack, but B/C stack compatibility was not exercised. The
link-reserved ranges suggest up to ~3.16 MiB less PSRAM copy, but this is an
estimate, not a device measurement. FATFS/NVS/cache-disabled compatibility,
which is the reason for the warning in the task, remains unverified; production
default is unchanged.

### Context memory budget

`claw_llm_runtime_chat()` and `claw_llm_runtime_infer_media()` now estimate the
request **before** the backend serializes it:

- system prompt bytes;
- messages JSON tree (saturating recursive estimate);
- tools JSON;
- inline media bytes and base64 growth;
- fixed envelope.

The estimate is compared with the actual `heap_caps_get_free_size()` and
`heap_caps_get_largest_free_block()` for PSRAM (internal fallback), with 192 KiB
general headroom and 128 KiB largest-block headroom. A request above 4 MiB, or
one that cannot fit the current heap/largest block, returns a clear error before
building the full JSON. History is not deleted or truncated; only the request is
refused.

Normal connection/tool/vision diagnostics still pass with the budget enabled.
A forced over-budget long history was not created because the HTTP JSON body is
limited to 32 KiB and no production session was used for this test.

### JSON ownership

The OpenAI-compatible parser now keeps `raw_message_json` only when the next
iteration truly needs it:

- non-empty `tool_calls`;
- non-empty provider `reasoning_content`;
- legacy `function_call`.

A plain final text answer is persisted through its `text` field (the session
layer already supports a null `message_json` with role/text fallback), so a
second full-size raw JSON copy is not kept. Tool and vision diagnostics still
pass; tool messages retain raw JSON for replay.

Measured effect on peak PSRAM with fresh boot per scenario and plain mock text:

| Response | Before raw-copy skip | After | Improvement |
| ---: | ---: | ---: | ---: |
| 128 KiB | 3 998 424 B min | 4 137 704 B min | +139 280 B |
| 256 KiB | 3 329 952 B min | 3 608 216 B min | +278 264 B |
| 400 KiB | 2 885 648 B min | 3 316 672 B min | +431 024 B |
| 600 KiB | — | explicit 512 KiB limit error | no truncation |

The 256/400 KiB figures are from separate fresh boots. The 400 KiB case is the
largest successful mock body; it is above 32K tokens of plain text.

`response_buffer_grow()` now uses `heap_caps_realloc(..., MALLOC_CAP_SPIRAM)`
once the buffer is already in PSRAM, avoiding an explicit second full-size
allocation/copy. The internal→PSRAM transition still needs one allocation and
copy.

### Admission control

A compact recursive mutex in `claw_llm_reservation.c` reserves heavy
LLM/Vision work atomically:

- diagnostics acquire with a zero timeout; production with a 2 s timeout;
- same-task nested acquisition increments a refcount (Vision tool call inside a
  reserved agent loop does not deadlock);
- release is in the public runtime wrappers, so every success/error/cancel path
  releases;
- Files listing/problem handlers acquire the same reservation and return 503
  `busy` instead of starting a concurrent heavy scan;
- Stop/Cancel, status, auth and Telegram polling do not acquire it.

Test: a 6 s slow diagnostic held the reservation; `/api/files` returned
`503 {"error":"busy",...}`. After cancel, the same Files request succeeded and
the diagnostic reached `cancelled`. No deadlock or panic occurred.

### Runtime diagnostics refinement

- Heap statistics are collected **before** entering the critical section; the
  lock only updates/copies the snapshot.
- Failure counters are `__atomic` 32-bit fields; the global callback increments
  them, while targeted paths only set the tag through
  `http_server_runtime_diag_note_alloc_tag()`. This removes double accounting.
- Added `minimum_psram_bytes`, `largest_internal_bytes`, `largest_psram_bytes`,
  `free_dma_bytes`, `largest_dma_bytes`.
- `previous` is preserved across restarts; after a restart it showed the prior
  boot's sequence and minimum PSRAM.

Controlled allocation failure test (authenticated
`POST /api/diagnostics/oom-test`):

```json
{"requested_bytes":67108864,"allocated":false,
 "failures_before":0,"failures_after":1,
 "last_size":67108864,"last_caps":2052,
 "largest_internal":90112,"free_dma":166567}
```

The IRAM callback recorded the request, no panic occurred, and the count was
incremented exactly once.

### Target measurements

| Scenario | Status | Result |
| --- | --- | --- |
| mock 128 KiB | completed | duration 568 ms; PSRAM min 4 137 704 B |
| mock 256 KiB | completed | duration 1 258 ms; PSRAM min 3 608 216 B |
| mock 400 KiB | completed | duration 2 087 ms; PSRAM min 3 316 672 B |
| mock 600 KiB | explicit error | `LLM response exceeds 524288-byte limit` |
| connection diagnostic | completed | tool/vision also pass |
| tool round trip | completed | 6 639 ms |
| vision diagnostic | completed | 3 960 ms |
| cancel | cancelled | reservation released |
| controlled OOM | counted | 64 MiB request, no panic |

Internal minimum stayed around 165 KiB; largest Internal block 90 112 B; no
allocation failures in normal scenarios.

Not executed:

- exact 16K/32K provider token responses;
- vision images 128/256/512 KiB (only the 96×96 synthetic diagnostic);
- production Agent Loop with Web UI and Telegram concurrently;
- production request versus diagnostics with real sessions;
- production final-persist with null `raw_message_json` (code path supports
  text fallback, but no production session was used).

### Data safety

Phase-3 before/after manifests: **56 accessible files, 0 changed, 0 added,
0 missing** by path + SHA-256. `identity.md` 1026 B
`7e1cf620…`, `soul.md` 1706 B, `user.md` 2299 B. No user session was created.
The prepared recovery DATA image was not flashed; DATA/NVS/SYSTEM/partition
table were not changed.

### Resource result

Final production A image: **3 306 624 B** firmware, **211 624 B** frontend gzip.
After the final restart: Internal RAM free **174 403 B**, minimum **164 959 B**,
largest **90 112 B**; PSRAM free **4 665 764 B**, minimum **4 543 056 B**,
largest **4 587 520 B**; DATA free **2 666 496 B**. Production remains
config A; B/C are experiment artifacts outside the repository.

## 9. Allocation and lifetime cleanup (baseline `1a0fb8a`, 2026-12-09)

This package removes redundant allocation capacity and short-lived copies. The
earlier device measurements in this document belong to their stated revisions;
they are not measurements of this package. The board was unavailable for this
work, and no firmware, DATA, NVS or SYSTEM image was flashed.

### Changes

| Path | Change | Allocation effect |
| --- | --- | --- |
| Web Chat send receipts | Validate text and file-reference lengths before allocating the combined string; retain the exact allocation in the existing ring. | Sixteen 100-byte payloads retain 1,616 bytes instead of 131,088, excluding allocator metadata. |
| OpenAI-compatible `infer_media()` | A cJSON string reference borrows the prepared data URL until serialization finishes. All JSON nodes are deleted before the prepared asset on every cleanup path. | One fewer Base64 string during serialization: approximately 341 KiB for a prepared 256 KiB image. |
| Automation `run_agent()` | Transfer the received response text to the result and clear the old owner. | Removes one allocation and copy of the complete successful response. |
| Agent loop | Free the completed request's messages, system prompt and tool schemas after usage accounting; clear all three pointers. | Releases the iteration context before tool execution and final persistence. |
| Relevant-memory output | Derive capacity from the existing Top-8 count, 255-byte maximum fact content and line formatting. | 2,065 bytes instead of 8,192: 6,127 fewer bytes per allocation. |
| Telegram send/photo handoff | Release the source text chunk after cJSON copies it; release photo analysis after the journal's final use and before handoff/error delivery. | Up to 4,097 bytes during text sending, or 8,192 bytes during the later photo-handoff phase. |

These are requested allocation sizes or shorter lifetimes, not additive measured
reductions in the whole-request peak. The existing allocator normally prefers
PSRAM for these buffers and can fall back to internal memory. Image preparation,
HTTP response parsing or another concurrent task may still set the overall peak.

### Preserved behavior

- Web Chat keeps the 8,192-byte combined text/reference limit and all 16 receipts.
  Duplicate detection still precedes physical image validation, so an accepted
  request can be retried after temporary uploads disappear. A rejected post does
  not evict an existing receipt, and no new allocation is required to retain the
  receipt after a successful post.
- Media requests keep the same model, prompts, token limit, image bytes, session
  headers and serialized field values. Direct Web Chat image attachment building
  is unchanged; its prepared-asset lifetime differs from `infer_media()`.
- The agent retains runtime messages and request-start context caches needed for
  subsequent tool rounds. Existing failure/continue/final cleanup accepts the
  cleared iteration pointers.
- Memory ranking, byte/token limits, journal loading and user files are unchanged.
  The new output capacity follows the existing fact-size and Top-K constants.
- Telegram delivery, photo journaling and deletion conditions are unchanged.
- Response-parser string transfers, general cJSON tree transfers, cold-data
  placement, DNS task lifecycle, Lua argument sharing and display profiles are
  separate follow-up candidates. In particular, transferring parsed Unicode
  strings requires handling cJSON's excess capacity for `\uXXXX` input.

### Validation

Temporary host comparisons executed the actual production functions with mocked
storage/network boundaries. Web Chat checks covered exact and over-limit payloads,
image-only messages, receipt conflicts and retries, rejected posts and allocation
failures. Sixteen `short` messages retained 96 bytes after the change, instead of
the previous 131,088-byte capacity. Memory checks compared baseline/current output
in 45 scenarios, including eight full 255-byte ASCII/RU facts. Automation checks
covered 12 success, cancellation, timeout, failure and ownership scenarios.

The repository's endpoint harness was updated for the current host dependencies
and now includes media request ownership regressions. It compiles the real LLM
backends and media pipeline:

```bash
python3 components/claw_modules/claw_endpoint/test_host/run_tests.py \
  --cjson-dir "$IDF_PATH/components/json/cJSON"
```

The endpoint suite passed JSON body equivalence, all 42 pre-HTTP cJSON allocation
failure positions, synthetic 128/256/512 KiB payloads without a full duplicate
data URL allocation, and remote URLs. The large inputs use a PNG signature with
padding to test encoding and serialization; no production image/provider request
was made. ASan/UBSan passed. LeakSanitizer cannot run under the host's ptrace
environment, so these runs used `ASAN_OPTIONS=detect_leaks=0`; the runner keeps its
default sanitizer configuration. The receipt and automation harnesses separately
asserted balanced tracked allocations. These checks do not test FreeRTOS
contention, TLS behavior, or hardware timing.

| Build/check | Result |
| --- | --- |
| ESP-IDF 5.5.3, regenerated `esp32_s3_n16r8` board configuration, `idf.py build` | PASS; application 3,350,512 bytes, +416 over baseline; 36% of the application partition remains free. |
| Static memory sections | `.dram0.data` 27,580 bytes, `.dram0.bss` 46,496 bytes, `.ext_ram.bss` 25,544 bytes: all unchanged. |
| Frontend `pnpm typecheck` and `pnpm build` | PASS; gzip unchanged at 217,270 bytes and verified byte-for-byte inside the firmware. |
| Documentation alignment checker and `pnpm build` | PASS; the alignment checker ran through `node --import tsx` because the `tsx` CLI's IPC socket is restricted in this host. |
| `git diff --check` | PASS. |

Device validation remains open in `TODO.md`: compare minimum free heap and the
largest free block during concurrent Web Chat/Telegram/automation activity,
exercise multiple tool rounds and cancellation, and verify recovery from failed
allocations with the same limits and configuration.

## 10. XIP footprint cleanup (baseline `c9aa25a`, 2026-12-09)

This package keeps the ESP32-S3 N16R8 configuration, ESP-IDF 5.5.3, `-Og`,
instruction/rodata XIP and 64 KiB MMU pages. It changes what must remain linked
into this board's firmware. No new runtime task, poll, model request, storage
schema or frontend dependency is introduced. The board was unavailable; the
measurements below come from the compiled application and linker layout.

### Telegram localization

The 497 private string keys become build-local enum IDs generated from the same
X-macro list as the immutable EN/RU table. Each entry holds only its two texts;
lookup checks the ID range and indexes the table without a linear string search
or heap allocation. IDs are never persisted or sent as commands/callbacks.
All 994 localized texts and their printf formats match a frozen `c9aa25a`
fixture byte-for-byte. The existing language fallback and formatting behavior
are retained. Invalid internal IDs return an empty translation or an explicit
formatting error, without indexing outside the table.

An intermediate localization-only build reduced `.flash.text` by 2,076 bytes
and `.flash.rodata` by 10,272 bytes. It reclaimed one rodata page for the main
region, but increased the combined geometric heap budget by 10,272 bytes,
because the old rodata tail was already a separate heap pool.

### Boards without a built-in LCD

`CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT` selects the Lua binding sources.
The LCD build keeps its original implementation source set and dependency list.
The no-LCD binding retains `require("lvgl")`, all 43 module functions, panel
constants, the original SYMBOL table, configured demo enumeration and deinit.
Valid `lvgl.init()` and `display.open()` requests still report
`ESP_ERR_NOT_SUPPORTED`. Argument validation and async-job checks precede that
error as before. Screen/widget calls remain unavailable without initialization.

`display.color()` and `display.load_font()` keep their real implementations,
including font close and garbage collection. Image/JPEG/Vision, `display_service`,
`system_ui` and app registration are unchanged. No native screen mutex, renderer
or display task is created for the no-LCD path. A pre-init `msgbox(nil, ...)`
call now returns an explicit runtime-uninitialized error instead of attempting
to enter LVGL without a default display.

Host-only C/Python/Lua regression assets live in `tools/tests/headless_display`,
outside the module's device-facing `test/` resource tree. They are not bundled
into SYSTEM.

### Reproducible accounting

`tools/xip_footprint.py` reads ELF symbols/sections, checks an optional matching
map and requires the physical PSRAM capacity explicitly. It reports page
counts, boundary distances, external static storage, the main region and the
reclaimable rodata tail, with optional JSON baseline comparison. It rejects
unsupported targets, SDK versions, ECC and one-sided XIP configurations.
See [the tool guide](../../tools/README.md) and
[PSRAM accounting](ram-psram-accounting.md).

These are geometric region budgets before allocator metadata and boot/runtime
allocations. They do not measure free heap, its low watermark, fragmentation,
largest free block or execution latency on a running device. The separate
rodata pool cannot satisfy a single allocation spanning it and the main region.

### Build result

The final sdkconfig is byte-identical to the saved `c9aa25a` build. All 32
changed production source/header/CMake inputs were compared byte-for-byte
between the source checkout and the successful firmware build checkout.

| Measurement | `c9aa25a` | Updated | Change |
| --- | ---: | ---: | ---: |
| Application binary | 3,364,144 B | 2,863,808 B | -500,336 B (-14.87%) |
| Embedded Web UI gzip | 217,270 B | 217,270 B | Unchanged |
| `.flash.text` | 2,362,206 B | 1,937,842 B | -424,364 B |
| `.flash.rodata` | 853,544 B | 780,808 B | -72,736 B |
| Instruction / rodata MMU pages | 37 / 14 | 30 / 12 | -7 / -2 |
| Whole-page XIP reservation | 3,342,336 B | 2,752,512 B | -589,824 B (576 KiB) |
| External BSS | 25,544 B | 24,712 B | -832 B |
| Main geometric PSRAM region | 5,020,728 B | 5,611,384 B | +590,656 B |
| Reclaimable rodata tail pool | 63,672 B | 5,336 B | -58,336 B |
| Combined geometric PSRAM budget | 5,084,400 B | 5,616,720 B | +532,320 B (519.84 KiB) |
| Internal `.dram0.data` | 27,580 B | 27,500 B | -80 B |
| Internal `.dram0.bss` | 46,568 B | 45,368 B | -1,200 B |
| Sum of `.iram0.*` sections | 120,576 B | 117,504 B | -3,072 B |

The total PSRAM increase is also independently expressible as seven freed
instruction pages plus the rodata and external-BSS reductions:
`7 * 65536 + 72736 + 832 = 532320 B`. The main region grows by nine pages
plus 832 bytes, but the previously returned rodata pool shrinks; those pages
must not be counted again as additional total heap. The application partition
has 45% free space. Internal section reductions are static measurements, not
measurements of the running internal allocator.

### Validation

- The five Telegram host suites and Markdown renderer pass with ASan/UBSan.
  The localization suite executes the actual production lookup/formatter and
  checks every baseline translation, ID mapping, language fallback, formatting
  and invalid/boundary inputs. Existing ingress, history, HTTP and progress
  behavior remains covered.
- The no-LCD contract executes production bindings, the real Lua VM and the
  real DFN1 font reader. It checks both CMake source selections, public exports,
  symbols, argument/error ordering, registration, font loading/closing/GC and
  failure paths. Two configurations cover TinyTTF and a widget enabled/disabled
  plus configured demo enumeration. Linking omits the native renderer, display
  service and FreeRTOS implementations, so leftover references fail the test.
- Eight footprint arithmetic/parser tests cover page boundaries, gap recovery,
  stale maps, baseline compatibility and unsupported configurations.
- ESP-IDF 5.5.3 N16R8 firmware compilation and partition-size checks pass with
  the preserved configuration. Only existing unused-symbol and duplicate/unknown
  Kconfig warnings remain. Frontend typecheck/build pass; gzip SHA-256 remains
  `6fd815034e807d6381c0576718e4b812f9ef2c861ecb934b7ecf203527819abc`.
- Independent ELF/map comparison confirms the screen runtime is no longer linked,
  while all 35 Lua module entry points and the Image/JPEG/Vision paths remain.
  All 29 dependency versions match the baseline build logs; 2,884 shared input
  code sections from the reviewed libraries retain their pre-relaxation sizes.
- The documentation alignment checker and production site build pass. The checker
  uses `node --import tsx` because the CLI IPC socket is restricted on this host.
- LeakSanitizer cannot run under this executor's ptrace restrictions. The host
  commands explicitly use `ASAN_OPTIONS=detect_leaks=0`; ASan/UBSan remain active
  and the runners retain normal sanitizer defaults on other hosts.

Hardware follow-up remains in `TODO.md`: minimum/free/largest PSRAM and internal
heap, image/context peaks, cancellation, Wi-Fi recovery, stack watermarks and
latencies. No device or user DATA/NVS/SYSTEM partition was written. `-Os` remains
a separate experiment requiring comparison on the board.

## 11. Board-only profile and temporary allocation safety (baseline `7ae79bc`, 2026-12-09)

This package uses the user's N16R8 configuration without external devices. It
keeps ESP-IDF 5.5.3, the 240 MHz CPU, 80 MHz Octal PSRAM, `-Og`, instruction and
rodata XIP, and 64 KiB MMU pages. It adds no runtime task, poll, protocol, model,
NVS schema or frontend dependency. The board was unavailable; compiled layout
and host behavior are distinguished from device measurements below.

### Board-specific module selection

The changes live in `boards/community/esp32_s3_n16r8/sdkconfig.defaults.board`,
using the existing conditional dependency and registration mechanisms. All nine
raw Lua peripheral drivers are disabled: ADC, GPIO, I2C, LEDC, MCPWM, PCNT, RMT,
Touch and UART. The profile also explicitly disables external audio, camera,
sensors, IR, encoder, LCD, LVGL and local-camera Vision modules. Of the 21
explicitly disabled settings, ten were enabled in the baseline build: the nine
drivers and LVGL. The other eleven were already off.

The final component graph contains these 15 runtime modules, plus the build-only
Lua resource builder:

`ble`, `board_manager`, `button`, `capability`, `delay`, `display`,
`event_publisher`, `http_server`, `image`, `json`, `led_strip`, `mqtt`, `storage`,
`system`, `thread`.

The configured WS2812 on GPIO38 retains its native RMT/GPIO path. The existing
button binding remains available, without inventing a BOOT pin or a board device.
Wi-Fi, BLE, the serial console, Image/JPEG and incoming Telegram/Web Chat LLM
image analysis remain. `display.color` and the real font reader remain; there
is no LCD rendering path. Other board profiles and generic module sources are
unchanged.

Only those ten enabled Lua choices and four dependent configuration values
differ from the baseline: the touch threshold, I2C wait/dynamic configuration
and LVGL asset SW-JPEG option disappear with their components. This does not
remove the separate JPEG implementation used by Image/LLM media handling.
Compiler, XIP, task-stack, network/TLS and memory-limit settings are preserved.

An existing local `sdkconfig` can override board defaults, so existing build
configurations need an explicit review or a clean configuration in another
checkout. Runtime NVS is not reset. Unknown saved module IDs follow the existing
warning-and-ignore path; a list containing only unavailable IDs does not fall
back to enabling everything. A newly built SYSTEM image includes resources from
its selected component graph. An app-only update leaves installed SYSTEM files
in place; user DATA files are not changed by this patch.

The dependency graph removes those ten Lua components, `espressif/i2c_bus` and
`espressif/esp_lv_eaf_player`, adding none. All 84 remaining lock entries have
the same version and component hash as the baseline, including 27 managed/IDF
entries with concrete versions.

Actual SYSTEM staging contains 15 module documents instead of 25, 36 Lua tests
instead of 59, and four library files instead of eight. In total 39 files for
the excluded drivers/LVGL, SSD1306/Si12T helpers and the touch Skill disappear.
Of the 106 remaining files, 105 are byte-identical; only the generated module
catalog Skill changes. File payload falls from 1,736,074 to 1,596,603 bytes
(-139,471), while the fixed SYSTEM image stays at 2,662,400 bytes. This is not
additional PSRAM or partition capacity. New host test assets are not included.

### Temporary JSON and HTTP response lifetimes

Context array helpers transfer children out of their own parsed arrays instead
of deep-copying them. Provider JSON strings, request-start caches and runtime
messages retain their existing ownership. Wrapped capability tools similarly
transfer `input_schema` from the local raw-tools tree; registered descriptors
are not modified. Object construction and cleanup now check ownership transfers
and allocation results, including the registry lock. The old `{}` fallback for
a failed schema parse is preserved, including its limitations when parsing fails
because of a transient allocation error.

After the complete HTTP response is received, the transport attempts to reduce
its growth buffer to `length + 1` only when at least 4 KiB can be released. Large
buffers retain explicit `MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT`. A failed shrink
keeps the original response and does not turn a successful request into an error.
The 512 KiB response and 4 MiB request limits are unchanged. No explicit second
payload allocation/copy is introduced; allocator behavior and timing on ESP32
still need device validation.

For a synthetic 300 KiB response, requested buffer capacity falls from 524,288
to 307,201 bytes before the parser allocates its JSON tree: **217,087 bytes less
live capacity in that phase**. This is a host allocation result for that input,
not an additive increase to the static PSRAM budget or a universal peak saving.

### Telegram export and help

Markdown export counts the already-loaded page's bytes and allocates its actual
required capacity, saturating at the existing 240 KiB ceiling. Message selection,
format, Unicode bytes, file naming and truncation remain the same. The sizing
pass allocates no second page/tree. The short two-message fixture requests 123
bytes in EN and 180 bytes in RU instead of 245,760 bytes in either locale.

`/help` releases its 6,144-byte command text and 6,400-byte document before
delivery, once both have been copied into the final message. This removes
**12,544 bytes** from that phase without changing the final output buffer or
RU/EN content. These per-operation savings overlap with other allocations and
must not be added together as a guaranteed whole-device heap improvement.

### History preservation and compaction

History read, allocation, JSON parsing and index validation failures no longer
trigger destructive reinitialization. A missing member of an existing `.log` /
`.idx` pair is an error. Only a confirmed absence of both files permits creation,
and `O_CREAT | O_EXCL` prevents a file appearing between checks from being
truncated. Creation rollback only removes files created by that attempt.
Existing files are opened without create/truncate semantics. Index validation
rejects overlapping or out-of-order entries while allowing gaps.

Physical compaction reserves a single buffer for the largest moved record before
changing either file. It checks all moved records for read/framing failures
before the first write, then reuses that buffer instead of allocating one for
every moved record. The preflight adds at most **150 KiB of reads per physical
compaction**; larger planned retained data is rejected before that stage. This
is a deliberate safety cost outside ordinary context assembly, not a claim of
zero additional I/O or measured latency neutrality.

Compaction remains in place and is **not transactional**. A later write/read
failure or power loss after mutation starts can still leave an inconsistent
pair. This patch does not implement a new storage format or atomic recovery.
Context notices reuse the parsed message tree and check inserted notice nodes;
messages are no longer silently omitted because an intermediate deep copy failed.

### Firmware comparison

Both sides were rebuilt from clean N16R8 configuration with the same restored
SDK/toolchain and dependency inputs. The baseline is
`7ae79bcaff0826cfe4f2677993ddb9bb524cd48e`. This fresh baseline has 16 bytes more
rodata than the historical artifact in section 10; the table uses the fresh
pair throughout instead of combining measurements from different builds.

| Measurement | Fresh `7ae79bc` | Updated | Change |
| --- | ---: | ---: | ---: |
| Application binary | 2,863,824 B | 2,740,064 B | -123,760 B (-4.32%) |
| Embedded Web UI gzip | 217,270 B | 217,270 B | Unchanged |
| `.flash.text` | 1,937,842 B | 1,853,370 B | -84,472 B |
| `.flash.rodata` | 780,824 B | 744,532 B | -36,292 B |
| Instruction / rodata MMU pages | 30 / 12 | 29 / 12 | -1 / 0 |
| Whole-page XIP reservation | 2,752,512 B | 2,686,976 B | -65,536 B |
| External BSS | 24,712 B | 24,712 B | Unchanged |
| Main geometric PSRAM region | 5,611,384 B | 5,676,920 B | +65,536 B |
| Reclaimable rodata tail pool | 5,320 B | 41,612 B | +36,292 B |
| Combined geometric PSRAM budget | 5,616,704 B | 5,718,532 B | +101,828 B (99.44 KiB) |
| Internal `.dram0.data` | 27,500 B | 27,268 B | -232 B |
| Internal `.dram0.bss` | 45,368 B | 44,896 B | -472 B |
| Sum of `.iram0.*` sections | 117,504 B | 114,688 B | -2,816 B |

The PSRAM change is `65536 + 36292 = 101828 B`: one freed instruction page
and a larger returned rodata gap. The main region grows by 64 KiB; the gap is a
separate pool. These are geometric budgets before allocator overhead and runtime
allocations, not measured free/minimum heap or the largest free allocation.
The application partition has 48% free space. SYSTEM/DATA partition sizes and
the physical 8 MiB PSRAM capacity are unchanged.

The two ELF/map pairs were checked by `tools/xip_footprint.py` with explicit
`--psram-bytes 8388608`. Toolchain: ESP-IDF 5.5.3 with the project's existing
patches, Xtensa GCC `esp-14.2.0_20251107`, CMake 3.30.2 and Ninja 1.13.2.
Artifact SHA-256 values identify the builds used above:

| Artifact | Baseline SHA-256 | Updated SHA-256 |
| --- | --- | --- |
| Application ELF | `5cd2a6a4a849cbfa85057ca92aecb7ec70d2362c433b10c2e084b5989ed2413e` | `241e4f4318415b2d3fa9ec0d6a3b576163b8f70d919b10a9804718abb6728d90` |
| Application binary | `ae56290500ce1e0ecb537e64c7c7ffbd23cc4a587664369b69cceb9edbdd8d3e` | `ee77dab2b4cfc1344bb3ff7a06eadaaaac079b767fd96b127182a5761ba3a4c1` |

### Validation and remaining device checks

The new host suites compile production functions with the actual managed cJSON
`1.7.19~2`. The Telegram fixture freezes the corresponding functions from
`7ae79bc`; production i18n is used on both sides. Main commands from the repo
root, with a host C compiler available:

```bash
python3 tools/tests/session_memory_safety/run_tests.py \
  --cjson-dir application/edge_agent/managed_components/espressif__cjson/cJSON --sanitize
python3 tools/tests/llm_memory_lifetime/run_tests.py \
  --cjson-dir application/edge_agent/managed_components/espressif__cjson/cJSON --sanitize
python3 components/claw_capabilities/cap_im_platform/test_host/run_context_memory_tests.py \
  --cjson-dir application/edge_agent/managed_components/espressif__cjson/cJSON
```

- History suite: 39 production functions, 92 allocation-failure positions and
  338 byte-identity assertions. Covers missing/one-sided/invalid files, index
  overlap/order with valid JSON records, creation races, pre-write I/O failures,
  context notices and balanced tracked allocations. All files are temporary
  synthetic fixtures; no user history is used.
- LLM suite: array order/source-cache preservation, raw/wrapped tool construction
  with 42/70 allocation-failure positions, schema ownership, response limits,
  shrink capability/threshold/failure paths and real HTTP handoff. The existing
  endpoint/backends harness also passes all three protocols, credential refresh,
  bounded redirects/retries, cancellation, deadlines and media ownership cases.
- Telegram suite: byte-identical RU/EN output, missing/empty/invalid content,
  UTF-8, exact ceiling and truncation, saturating arithmetic, allocation failures,
  send/close failures and early `/help` release. Allocation accounting is balanced.
- Actual production Lua registration/catalog tables compile with the profile
  and agree on 15 modules. Existing selection parsing passes empty/default,
  `__none__`, mixed available/unavailable and unavailable-only cases.
- Independent decoding of both registration and Developer catalog tables in
  the final ELF confirms those same 15 entries. Symbol comparison preserves
  all 59 `lua_image_*`, 96 `jpeg_*`, 179 `lua_ble_*`, 20 `led_strip_*`, 11
  `iot_button_*` and nine `lua_display_*` functions, plus native GPIO/RMT,
  Wi-Fi and all three existing media-inference backends. Static presence is
  not a substitute for exercising them on the board.
- ESP-IDF board generation, full firmware build and partition-size checks pass.
  Frontend `pnpm typecheck` and `pnpm build` pass; the exact 217,270-byte gzip
  with SHA-256 `6fd815034e807d6381c0576718e4b812f9ef2c861ecb934b7ecf203527819abc`
  occurs unchanged inside both application binaries.
- Documentation alignment and the production site build pass. The checker uses
  `node --import tsx` because of the executor's CLI IPC restriction. English-only
  documentation follows this fork's existing locale selection.
- ASan/UBSan are enabled for the host suites. LeakSanitizer cannot run under
  this executor's ptrace restrictions, so invocations explicitly set
  `ASAN_OPTIONS=detect_leaks=0`; runners retain their normal defaults, and the
  allocation ledgers still check ownership balance.

Hardware follow-up remains unchecked in `TODO.md`: native LED/BLE, image flows,
multiple tool rounds, history/export errors, free/minimum/largest heap, stack
watermarks and compaction latency. No board, provider API, Telegram delivery or
user DATA/NVS/SYSTEM partition was accessed. Captive-DNS lifecycle, shared HTTP
buffers, parser string borrowing, lower stack sizes and `-Os` remain separate
changes requiring evidence beyond this package.
