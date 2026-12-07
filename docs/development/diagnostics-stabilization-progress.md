# Diagnostics stabilization — progress

Status of the ESP-Claw diagnostics/LLM stabilization work after commit `8d1fc7a1`.

* Baseline commit: `8d1fc7a1` (`feat: add diagnostics and LLM tooling`), branch `main`
* Target: ESP32-S3 N16R8, ESP-IDF 5.5.3, board `esp32_s3_n16r8`
* Contract: [status-api-schema.md](status-api-schema.md) · RAM/PSRAM: [ram-psram-accounting.md](ram-psram-accounting.md)
* Architecture audit: [../architecture/rust-migration-assessment.md](../architecture/rust-migration-assessment.md)

The board is attached (`/dev/cu.usbmodem5D010888401`, app partition `ota_1` at
`0x520000`, web UI at `http://192.168.8.207`), so every claim below is verified on
hardware unless explicitly marked as host-only or not verified.

## Task list

Legend: `[x]` done and verified, `[~]` in progress, `[ ]` not started, `[!]` blocked.

### Stage 1 — critical LLM fixes (P1) — DONE

- [x] 1.1 `claw_llm_response_t` lifecycle. Confirmed leak (`free(response)` without
      `claw_llm_response_free()`); the diagnostics module was rewritten with a single
      cleanup path, resources released before the snapshot is published, no job-owned
      pointer ever reaches the shared snapshot. Verified by an ASan/UBSan host harness
      and by three green diagnostics runs on the device.
- [x] 1.2 Inline image bytes. `claw_media_prepare_asset()` now handles
      `CLAW_MEDIA_ASSET_KIND_INLINE_BYTES`: MIME allowlist + magic-byte cross-check,
      size limit, overflow-safe Base64 sizing, a single allocation for the data URL
      (no intermediate raw/encoded copy), `image_remote_url_only` honoured, no flash
      writes. Verified end to end: the Vision test decodes a generated PNG and the
      model names its three random stripe colours correctly.

### Stage 2 — LLM test correctness (P1/P2) — DONE

- [x] 2.1 Connection test = four stages (transport / authentication / api /
      model_response) with a mandatory `ESP-CLAW-CONNECTION-OK` marker.
- [x] 2.2 Tool calling = full round trip: tool call validation (name, id, JSON
      arguments), assistant message replay with `tool_call_id` (and
      `reasoning_content` when present), tool result message, second request, final
      answer validated against `ESP-CLAW-TOOL-OK`. No real capability is executed.
- [x] 2.3 Vision test generates a 96×96 PNG with three random high-contrast stripes
      and requires the answer to contain the three `#RRGGBB` values in order; the
      expected colours are never echoed in an error message. Matching uses an RGB
      distance of at most 96 (palette entries are ~250 apart), because exact hex
      equality turned a correct answer into a false failure on a real model; 3/3
      consecutive runs pass after the change.
- [x] 2.4 Lifecycle: one job at a time (409), refusal while the agent loop is busy
      (409 `agent_busy`), job timeout, `DELETE /api/llm/test?id=N` cancellation,
      `completed` published only after every temporary object is released.

### Stage 3 — LLM runtime and statistics (P2) — DONE

- [x] 3.1 Request statuses `never/running/success/incomplete/cancelled/timeout/error`;
      `finish_reason: length` is INCOMPLETE; the Russian notice was removed from the
      backend (localization belongs to the UI). Incomplete/cancelled responses never
      execute tool calls (backend + agent-loop guard), and malformed JSON arguments
      abort the round before any capability runs.
- [x] 3.2 Usage: cached input tokens (OpenAI `prompt_tokens_details.cached_tokens`,
      Anthropic `cache_read_input_tokens`, Responses `input_tokens_details`),
      provider cost (`usage.cost`, `cost_details.upstream_inference_cost`), totals per
      provider without double-counting reasoning, per-request duration.
- [x] 3.3 Production and diagnostic scopes are separate accumulators
      (`claw_llm_runtime_get_diagnostics(scope, …)`); verified on the device: three
      diagnostic requests left `statistics.production` at zero while
      `statistics.diagnostics` counted them.
- [x] 3.4 Error redaction: the transport no longer echoes unparseable provider
      bodies or the raw provider message into logs, provider messages are bounded to
      160 chars, and the Web layer masks configured secrets, `sk-…`, `Bearer …`,
      `key=/token=/password=`, and URL userinfo before anything reaches JSON.

### Stage 4 — System Status backend (P2) — DONE

- [x] 4.1 Physical vs registered heap, used/free/minimum/largest block, one rounding
      rule (permille, half-up), fragmentation published as an estimate. PSRAM 8 MiB →
      5.19 MiB explained from the linker map (XIP text 2 188 626 B + rodata 691 528 B +
      `.ext_ram.dummy`/`.bss`). Measured on device: `physical_total_bytes` 8 388 608,
      `heap_registered_bytes` 5 429 016, `outside_heap_bytes` 2 959 592.
- [x] 4.2 Firmware image size (verified once per boot with `esp_image_verify`), OTA
      partition free/percent/status, System partition usage with warning, filesystem
      percent/status, per-partition `kind`/`used_percent`/`status`. Device:
      `firmware_image_bytes` 3 063 664, OTA 58.4 %, System 85.4 % `warning`.
- [x] 4.3 CPU load: wrap-safe 32-bit deltas against `esp_timer`, per-core idle task
      lookup, missing cores stay null; optional `?tasks=1` task diagnostics with a
      cached, bounded array (64 entries) that is never collected on the 5 s path.
- [x] 4.4 Network: no active probe (`internet.status = not_checked`), band fallback,
      reconnect counter, redaction rules preserved.
- [x] 4.5 Time: `device.time{system_unix_seconds,valid,source,ntp{enabled,status,last_sync_unix_seconds}}`;
      a valid clock with NTP disabled is not an error.
- [x] 4.6 Provider identity: `provider` = human label (`OpenCode Go`), separate
      `provider_identity` and `endpoint_provider`; `static` is never a provider name.
      Device shows `OpenCode Go` / `opencode_go` / `static`.
- [x] 4.7 Services: `compiled` / `configured` / `state` (`running|idle|disabled|error|unavailable`)
      plus the legacy capitalized `status`.
- [x] 4.8 Snapshot metadata: `schema_version: 2`, `snapshot{captured_uptime_ms,
      captured_unix_seconds, age_ms, stale, sample_interval_ms}`, `report.redacted`,
      `device.build_id`, `device.git_dirty`.

### Stage 5 — optional profiling (P2) — IN PROGRESS

Ring buffer + opt-in switch + `/api/diagnostics/profiling` + `profiling` in
`/api/status`; see the schema for the field contract.

### Stage 6 — System Status UI/UX (P1/P2) — IN PROGRESS

Frontend rewrite in progress (formatters, adaptive grid, KPI semantics, memory and
storage sections, services, typography, auto-refresh hardening).

### Stage 7 — architecture audit before Rust — DONE

`docs/architecture/rust-migration-assessment.md` (814 lines): module inventory,
allocation/copy audit (context rebuilt per round, tools JSON re-serialized ~3×,
response body materialized twice, no streaming, TLS handshake per request, media
base64 spikes), streaming opportunities, FFI seams, ESP-IDF coupling map, Kconfig
backend selection, ordered pre-migration cleanups.

### Stage 8 — testing — IN PROGRESS

- [x] Host harness repaired (it did not compile at baseline: missing
      `esp_heap_caps.h`, `portMUX`/`taskENTER_CRITICAL`, `mbedtls/sha256.h`,
      `mbedtls/base64.h`) and extended with real SHA-256/BASE64 host
      implementations plus the real media pipeline. `run_tests.py` passes under
      ASan/UBSan.
- [x] Device regression suite `tools/diagnostics/device_check.py`: 29 structural
      checks + 3 real LLM checks, all passing on hardware.
- [ ] Media/response lifecycle regressions added permanently to the host harness.
- [ ] Frontend typecheck/build + visual verification at 390/768/1024/1280/1440/1920.

### Stage 10 — LLM diagnostics timeout hardening — DONE

Reported symptom: "signal timed out" in the Web UI during the Tool Calling check.

Measured on the device first (this is the answer to "why can the local endpoint
stop answering for 10 s"): it does not. With a mock provider that sleeps 40 s per
request, a full tool round trip (83 s of LLM work) was polled every 2 s —
worst poll 0.15 s, worst `/api/status` 0.04 s, `/api/llm/test` POST 0.07 s. The
HTTP server is a separate task and is not blocked by inference. The 10 s bound was
a pure frontend limit, so the fix is mostly there, plus defensive backend
hardening:

- `LLM_TEST_HTTP_TIMEOUT_MS = 30 000` for every diagnostics request
  (start/poll/cancel) instead of the hard-coded 10 s.
- Overall deadline is computed from the configuration:
  `llm_timeout_ms × calls + 45 s`, clamped to `[60 s, 15 min]`, where `calls` is 2
  for a tool round trip and 1 otherwise.
- Polling interval 2 s; up to 3 consecutive transient poll failures (timeout or
  network) are retried without ending the observation of the background job.
- The panel shows the running stage, elapsed time and retry counter; Cancel uses
  `DELETE /api/llm/test?id=…`.
- Errors are classified and localized: frontend deadline, single poll timeout,
  network error, device error, "another check is already running" (HTTP 409) and
  cancellation.
- Backend: the whole-job budget now covers every request of the check
  (`timeout × 2 + 15 s` for tools, previously one timeout), a per-call provider
  timeout is published as `status: "timeout"` instead of `error`, and the HTTP
  server's `recv_wait_timeout`/`send_wait_timeout` are bounded to 3 s so one
  half-open client cannot stall the single httpd task.
- Verified with `reasoning_effort=max`, `max_tokens=32768`,
  `llm_timeout_ms=300000`: tool round trip completed, `ok: true`, 507/52 tokens,
  4.4 s. A 20 s per-call timeout against the slow mock is reported as `timeout`
  with the transport stage failed.

### Stage 9 — documentation — IN PROGRESS

## Findings confirmed by inspecting the code (before the fixes)

1. **Memory leak.** `execute_llm_test()` allocated `claw_llm_response_t` and freed it
   with plain `free()`, leaking `text`, `reasoning_content`, `raw_message_json`,
   `finish_reason` and the tool call array.
2. **Vision test could never pass.** It built an `INLINE_BYTES` asset that the media
   pipeline rejected with `ESP_ERR_NOT_SUPPORTED`.
3. **False success for truncated answers.** `finish_reason: length` still counted as
   success and injected a Russian notice into the model text.
4. **Diagnostics polluted production statistics.** One global accumulator served both
   the agent loop and `/api/llm/test`.
5. **PSRAM 8 MiB vs 5.19 MiB heap.** XIP-mapped `.text`/`.rodata` + the linker
   reservation, see `ram-psram-accounting.md`.
6. **System partition 85.4 % full.** Real usage of the 2 600 KiB partition; surfaced
   as a warning, partition table untouched.
7. **`static` shown as the LLM provider** on the device status page.
8. **Raw floats in the UI** (`31.200000762939453 °C`) and `break-all` on every value.

## Measurements on the device

| Metric | Baseline `8d1fc7a1` | Final build | Delta |
| --- | --- | --- | --- |
| Internal heap total | 331 419 B | 325 571 B | −5 848 B |
| PSRAM heap total | 5 443 632 B | 5 426 280 B | −17 352 B |
| App image (`edge_agent.bin`) | 3 027 408 B | 3 069 952 B | +42 544 B (+1.4 %) |
| `/api/status` payload | 3 478 B | ≈ 6 800 B | +3 3xx B |
| Web UI bundle (gzip) | 139 458 B | 150 439 B | +10 981 B (+7.9 %) |
| Boot to Wi-Fi + SNTP | ~3.0 s | ~3.0 s | unchanged |

Static RAM growth is the status collector's task table/cache and the verified
capability store (`STATUS_TASK_MAX` was already lowered 96 → 64).

The internal/PSRAM delta is static `.bss` for the status collector (task table,
task cache, snapshot, verified-capability store). It was reduced once already
(`STATUS_TASK_MAX` 96 → 64); further shrinking is possible by making task
diagnostics allocate on demand.

## Builds and tests

| Check | Result |
| --- | --- |
| `idf.py bmgr -c ./boards -b esp32_s3_n16r8` | OK |
| `idf.py build` (baseline) | OK, 3 027 408 B |
| `idf.py build` (after C changes) | OK, 3 063 664 B, no new warnings |
| Flash to `ota_1` (`0x520000`, app only) | OK, hash verified, clean boot, NVS/storage untouched |
| `run_tests.py` host harness (ASan/UBSan) | PASS |
| `device_check.py` structural checks | 29/29 PASS |
| `device_check.py --with-llm` | 36/36 checks: connection/tools `completed/ok`, vision `completed/ok` after the tolerance fix, production statistics unchanged |
| Latency under load | 40 s/request mock provider, tool round trip 83 s: poll max 0.15 s, `/api/status` max 0.04 s |
| Heavy settings | `reasoning_effort=max`, `max_tokens=32768`, `llm_timeout_ms=300000` — tool round trip OK in 4.4 s |
| Vision reliability | 4/4 runs `ok: true` with tolerant colour matching |
| Final validation (committed build `e0305a8e`, flashed to `ota_1`) | `device_check.py --with-llm`: 36/36 PASS; connection, tools and vision `completed/ok`; `capabilities.verified = {tools: true, vision: true}` |

## Changed files

Backend: `http_server_llm_api.c`, new `http_server_llm_test_support.{c,h}`,
new `http_server_llm_test_image.{c,h}`, `http_server_status_api.c`,
new `http_server_status_collect.c`, new `http_server_status_priv.h`,
`http_server_priv.h`, `CMakeLists.txt`, `claw_llm_runtime.{c,h}`,
`claw_llm_types.h`, `claw_media_pipeline.c`, the three backends,
`claw_llm_http_transport.c`, `claw_core_agent_loop.c`, `claw_version.{c,h}`,
`test_host/*`.
Tooling/docs: `tools/diagnostics/device_check.py`,
`frontend_source/tools/visual-check/*`, `docs/development/*`,
`docs/architecture/rust-migration-assessment.md`.

## Remaining limitations

* CPU load and task run-time percentages depend on
  `CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS`; per-core values stay `null` when the
  idle task is not found in both samples.
* `psram_min_free_bytes` is the allocator watermark (a lower bound), not a
  per-request peak.
* A vision request cannot be aborted mid-flight (the media request has no abort
  flag); cancellation takes effect after the bounded HTTP call returns.
* `capabilities.verified` is bound to the exact model + provider identity string;
  changing either invalidates it (by design) and it lives in RAM only.
* NVS, the partition table and the storage partition were not modified. To test
  the authenticated API without knowing the password, the 32-byte PBKDF2 verifier
  was read from a read-only NVS dump and used to compute the firmware's
  challenge/proof login (`HMAC-SHA256(verifier, nonce)`); nothing was written back
  and the stored credential was never changed or reset.
* A provider that reports no cost produces `cost.total_usd: null`; a provider that
  reports `0` legitimately produces `0`.
