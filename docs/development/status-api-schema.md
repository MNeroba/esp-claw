# Status API schema (v2)

This document is the implementation contract for the System Status API and for the
Web UI that consumes it. It describes the JSON returned by `GET /api/status` and the
LLM diagnostic endpoints.

* `schema_version` is bumped when a field changes meaning. Additive fields do not
  require a bump, but the version must stay in sync with
  `STATUS_SCHEMA_VERSION` in `http_server_status_api.c`.
* Legacy v1 fields are kept unless explicitly marked as deprecated. The UI must
  tolerate missing fields (older firmware) and `null` (unknown value).
* `null` means *unknown / not measured*. It never means `0` and never means
  "unsupported". Booleans are only used for values that really are boolean.
* Percent values are numbers with one decimal place, computed with the same rule
  everywhere: `round(used / total * 1000) / 10`, clamped to `[0, 100]`. `total == 0`
  yields `null`, not `0`.
* Sizes are bytes (integers). The UI formats them as KiB/MiB/GiB (binary units).
* Durations in the status payload are milliseconds.

## Root

```jsonc
{
  "schema_version": 2,
  "boot_id": "8f3c…",                 // random per boot, used for snapshot consistency
  "snapshot": {
    "captured_uptime_ms": 1234567,    // uptime at sample time
    "captured_unix_seconds": 1765000000, // null when the system clock is not valid
    "age_ms": 1200,                   // age of the sample when served
    "stale": false,                   // true when age_ms > 3 * sample_interval_ms
    "sample_interval_ms": 5000
  },
  "report": { "redacted": false },    // true only for redacted exports

  // --- legacy v1 root fields (unchanged) ---
  "wifi_connected": true,
  "ip": "192.168.1.50",
  "ap_active": false,
  "ap_ssid": null,
  "ap_ip": null,
  "wifi_mode": "STA",
  "storage_base_path": "/fatfs",
  "updated_uptime_ms": 1234567,
  "updated_unix_seconds": 1765000000,

  "device": { … },
  "memory": { … },
  "processor": { … },
  "storage": { … },
  "network": { … },
  "llm": { … },
  "agent": { … },
  "services": [ … ],
  "profiling": null
}
```

## device

```jsonc
{
  "board": "esp32_s3_n16r8",
  "soc": "ESP32-S3",
  "chip_revision": 2,
  "cores": 2,
  "cpu_frequency_mhz": 240,
  "firmware_version": "esp-claw",
  "git_version": "v0.1.0-12-g8d1fc7a",
  "git_commit": "8d1fc7a1",
  "git_dirty": true,                  // NEW: build was from a dirty tree
  "build_id": "v0.1.0-12-g8d1fc7a-dirty", // NEW: stable identifier for comparisons
  "build_date": "Dec  7 2026 23:08:24",
  "idf_version": "v5.5.3",
  "uptime_seconds": 12345,
  "reset_reason": "Power on",
  "system_time_unix": 1765000000,     // legacy, same as time.system_unix_seconds
  "ntp_status": "synced",             // legacy: synced|waiting|disabled|unavailable
  "time": {                           // NEW
    "system_unix_seconds": 1765000000,
    "valid": true,
    "source": "sntp",                 // sntp | rtc | invalid
    "ntp": {
      "enabled": true,
      "status": "synced",             // synced | waiting | disabled | unavailable
      "last_sync_unix_seconds": 1764999000  // null when the SDK cannot report it
    }
  }
}
```

A valid system time with `ntp.status = "disabled"` is **not** an error.

## memory

```jsonc
{
  "internal_ram": {
    "heap_registered_bytes": 323272,  // NEW: total size of registered heap
    "total_bytes": 323272,            // legacy alias of heap_registered_bytes
    "used_bytes": 137520,
    "free_bytes": 185752,
    "minimum_free_bytes": 90240,
    "largest_free_block_bytes": 110592,
    "used_percent": 42.5,
    "fragmentation_percent": 40.5,    // HEURISTIC: 100 - largest/free, estimate only
    "fragmentation_estimate": true,   // NEW: marks the value as heuristic
    "fragmentation_warning": false,
    "outside_heap_bytes": null        // internal RAM outside the heap is not reported
  },
  "psram": {
    "available": true,
    "physical_total_bytes": 8388608,  // NEW: chip capacity (8 MiB on N16R8)
    "heap_registered_bytes": 5446864, // NEW: what ESP-IDF registered as heap
    "total_bytes": 5446864,           // legacy alias of heap_registered_bytes
    "used_bytes": 1234,
    "free_bytes": 5445630,
    "minimum_free_bytes": 5400000,
    "largest_free_block_bytes": 5300000,
    "used_percent": 0.0,
    "outside_heap_bytes": 2941744,    // NEW: physical - registered (explain, do not guess)
    "fragmentation_percent": 2.6,
    "fragmentation_estimate": true,
    "fragmentation_warning": false
  }
}
```

`outside_heap_bytes` is a *difference*, not a measurement. The reason for the
difference must be documented (see `docs/development/ram-psram-accounting.md`).

## processor

```jsonc
{
  "frequency_mhz": 240,
  "task_count": 29,
  "temperature_celsius": 31.1875,     // raw value; the UI rounds to 1 decimal
  "core_load_percent": [4.2, 9.8],
  "load_percent": 7.0,                // legacy, average over cores
  "load": {                           // NEW
    "available": true,
    "source": "freertos_runtime_stats", // or "unavailable"
    "average_percent": 7.0,
    "cores": [4.2, 9.8]
  },
  "tasks": null                        // NEW: null unless detailed diagnostics requested
}
```

`tasks` (only with `GET /api/status?tasks=1`):

```jsonc
[
  { "name": "main", "priority": 1, "affinity": "CPU0", "stack_high_water_mark_bytes": 2048,
    "run_time_percent": 1.2 }
]
```

`affinity` is `"CPU0"`, `"CPU1"`, `"both"` or `null`. `run_time_percent` is `null`
when runtime statistics are unavailable. Detailed task collection is rate limited
and must not run on every sample.

## device.status_indicator (optional)

N16R8 builds with the existing LED driver expose supported, owned, phase,
result and rgb in the device object. phase is a sampled state (boot, offline,
idle, context, llm, tool, error); result is off, ok, conflict, error,
config_error or pending. rgb is the last successfully written, brightness-scaled
0xRRGGBB integer, or null when the state is unknown or ownership was released.
It is not a physical readback. See [status indicator](status-indicator.md).

## storage

```jsonc
{
  "flash_total_bytes": 16777216,
  "app_partition_bytes": 5242880,      // legacy: size of the running app partition
  "app_partition_label": "ota_0",
  "firmware_image_bytes": 1720528,     // NEW: actual size of the running image
  "ota": {                             // NEW
    "label": "ota_0",
    "size_bytes": 5242880,
    "free_bytes": 3522352,
    "used_percent": 32.8,
    "status": "ok"                     // ok | warning | critical
  },
  "system_partition": {                // NEW
    "label": "system",
    "size_bytes": 2662400,
    "used_bytes": 2273485,
    "free_bytes": 388915,
    "used_percent": 85.4,
    "status": null,                    // fixed read-only SYSTEM is not a runtime fill warning
    "read_only": true,
    "volume_total_bytes": 2600000,      // usable FATFS volume, not partition capacity
    "volume_free_bytes": 326515
  },
  "filesystem": {
    "type": "FATFS",
    "path": "/fatfs",
    "mounted": true,
    "total_bytes": 3080192,
    "used_bytes": 300000,
    "free_bytes": 2780192,
    "used_percent": 9.7,               // NEW
    "status": "ok",                    // NEW
    "agent_memory_files_bytes": 12000,
    "conversation_history_bytes": 84000
  },
  "partitions": [
    { "label": "nvs", "type": 1, "subtype": 2, "size_bytes": 24576,
      "used_bytes": null, "free_bytes": null, "used_percent": null, "status": null,
      "kind": "data",
      "nvs": { "used_entries": 400, "available_entries": 100,
               "total_entries": 630, "used_percent": 63.5 } },
    { "label": "otadata", "type": 1, "subtype": 0, "size_bytes": 8192,
      "used_bytes": null, "free_bytes": null, "used_percent": null,
      "status": null, "kind": "data", "reserved": true },
    { "label": "ota_0", "type": 0, "subtype": 16, "kind": "app",
      "size_bytes": 5242880, "used_bytes": 1720528, "free_bytes": 3522352,
      "used_percent": 32.8, "status": "ok",
      "active": true, "image_verified": true, "image_version": "v0.1.0-current" },
    { "label": "ota_1", "type": 0, "subtype": 17, "kind": "app",
      "size_bytes": 5242880, "used_bytes": 2741088, "free_bytes": 2501792,
      "used_percent": 52.3, "status": "ok",
      "active": false, "image_verified": true, "image_version": "v0.1.0-previous" },
    { "label": "system", "kind": "filesystem", "size_bytes": 2662400,
      "used_bytes": 2273485, "free_bytes": 388915, "used_percent": 85.4,
      "status": null, "read_only": true,
      "volume_total_bytes": 2600000, "volume_free_bytes": 326515 },
    { "label": "storage", "kind": "filesystem", "size_bytes": 3145728,
      "used_bytes": 300000, "free_bytes": 2845728, "used_percent": 9.5,
      "status": "ok", "volume_total_bytes": 3080192, "volume_free_bytes": 2780192 }
  ]
}
```

The figures above are illustrative. Existing byte fields remain compatible:
`size_bytes` is physical partition size, `free_bytes = size_bytes - used_bytes`,
and `used_percent` is based on the physical partition. For an app, free space is
image headroom, not the number of erased bytes. For a FATFS row with
`volume_total_bytes` and `volume_free_bytes`, use those fields for usable
filesystem capacity and free space (the UI computes volume occupancy from
them). These fields are reported only for measured volumes; the physical
remainder must not be interpreted as writable filesystem space.

`status` is `null` when the used size is unknown or the filesystem is fixed
read-only SYSTEM. For other byte usage, warning/critical thresholds remain
`>= 80 %` / `>= 92 %`. The UI uses a neutral read-only or reserved role instead
of a capacity warning for SYSTEM, OTA metadata and PHY initialization data.

Optional `nvs` on the default NVS partition reports SDK entry counts. Its
percentage is used entries divided by total entries; available entries exclude
the SDK's reserved space. Entries are not bytes or unique keys. All counts and
the percentage are null if statistics are unavailable. The existing collector
refreshes this cached observation at most once per 60 seconds.

For app rows, `active` identifies the running partition (null if unknown).
`image_verified` is true on a successful image-size verification, false on a
failed attempt, and null before verification or for an unprobed slot.
`image_version` is the bounded application descriptor version, or null if
unavailable. The running image is probed once per boot as before. On the
dual-slot board the next OTA partition is probed once, no earlier than 10 seconds
after boot and when the sampled agent and LLM states are idle. A failed
verification does not establish that the slot is erased, and a successful
verification does not establish rollback eligibility. Results are cached until
reboot; there is no repeated Flash image scan on status requests.

## network

```jsonc
{
  "wifi_connected": true,
  "ssid": "Home",
  "ip": "192.168.1.50",
  "mac": "aa:bb:cc:dd:ee:ff",
  "gateway": "192.168.1.1",
  "dns": "192.168.1.1",
  "netmask": "255.255.255.0",
  "rssi_dbm": -58,
  "signal_quality_percent": 84,
  "channel": 6,
  "band": "2.4 GHz",
  "standard": "802.11n",
  "reconnect_count": 0,
  "internet_connected": null,          // legacy: null = not checked
  "internet": {                        // NEW
    "status": "not_checked",           // not_checked | connected | disconnected
    "checked_unix_seconds": null
  },
  "ap_active": false
}
```

No active internet probe may run while serving `/api/status`.

## llm

```jsonc
{
  "provider": "OpenCode Go",           // legacy key, now the provider identity label
  "provider_identity": "opencode_go",  // NEW: opencode_go | openrouter | openai | custom | unknown
  "endpoint_provider": "static",       // NEW: transport/endpoint mechanism, NOT a provider name
  "model": "deepseek-v4.1-flash",
  "backend_type": "openai_compatible",
  "supports_tools": true,              // configured
  "supports_vision": false,            // configured
  "capabilities": {                    // NEW
    "configured": { "tools": true, "vision": false },
    "verified": { "tools": null, "vision": null }, // null = never verified
    "verified_at_unix_seconds": null,
    "verified_model": null,
    "verified_provider_identity": null
  },
  "last_request_status": "success",    // success|incomplete|cancelled|timeout|error|never|running|unavailable
  "last_request": {                    // NEW
    "status": "success",
    "finish_reason": "stop",
    "incomplete": false,
    "duration_ms": 1450,
    "psram_free_before_bytes": 5400000,
    "psram_free_after_bytes": 5390000,
    "psram_largest_free_block_bytes": 5300000
  },
  "last_success_unix_seconds": 1765000000,
  "last_duration_ms": 1450,
  "average_duration_ms": 1380,
  "success_count": 12,
  "failure_count": 1,
  "incomplete_count": 1,               // NEW
  "cancelled_count": 0,                // NEW
  "timeout_count": 0,                  // NEW
  "last_error": null,
  "tokens": {
    "input_total": 12345,
    "output_total": 678,
    "reasoning_total": 120,
    "cached_input_total": null,        // NEW: null when the provider does not report it
    "total": 13023,
    "last_input": 1200,
    "last_output": 80,
    "last_reasoning": 12,
    "last_cached_input": null          // NEW
  },
  "cost": {                            // NEW
    "available": true,
    "last_usd": 0.0042,
    "total_usd": 0.0512
  },
  "statistics": {                      // NEW: production and diagnostics are separate
    "production": { "success_count": 12, "failure_count": 1, "input_tokens_total": 12345,
                    "output_tokens_total": 678, "reasoning_tokens_total": 120,
                    "cached_input_tokens_total": null, "all_tokens_total": 13023,
                    "average_duration_ms": 1380, "total_cost_usd": 0.0512 },
    "diagnostics": { "success_count": 3, "failure_count": 0, "…": "same shape" }
  }
}
```

Rules:

* A response with `finish_reason: "length"` is **incomplete**, never `success`.
* Diagnostic requests (LLM test panel) never touch `statistics.production`.
* `verified.*` is only set by a successful diagnostic test performed against the
  *same* model and provider identity; changing model/provider clears it. The store
  is RAM-only (`http_server_llm_verified_note/get`) and a mismatch publishes
  `null`, never a stale "verified".
* The top-level LLM counters and `tokens` describe **production** requests.
  Diagnostic (test-panel) requests only appear under `statistics.diagnostics`.

## agent

Unchanged, plus:

```jsonc
{ "state": "Idle", "…": "…", "memory_status": "Idle",
  "memory_health": {
    "state": "ok",              // ok | degraded | unknown
    "last_error": "ESP_OK",
    "failure_count": 0,
    "detail": null              // bounded human-readable detail when degraded
  } }
```

`memory_health` is the source-of-truth consistency state of
`memory_records.jsonl` versus the derived `memory_index.json`/`MEMORY.md` pair.
`degraded` means writes/reads fail explicitly until reconciliation succeeds; it
does not mean the Memory capability is disabled (`memory_status` covers that).

## services

```jsonc
[
  { "name": "Web Server", "id": "web_server",
    "compiled": true,       // present in this firmware
    "configured": true,     // enabled in configuration
    "state": "running",     // running | idle | disabled | error | unavailable
    "status": "Running" }   // legacy, same value capitalized
]
```

`idle` is a normal state. `unavailable` means the component is not compiled in.

## profiling

`null` unless profiling is enabled. Routes (all require administrator auth):

| Route | Body | Response |
| --- | --- | --- |
| `GET /api/diagnostics/profiling` | — | the profiling object, or `null` while disabled |
| `POST /api/diagnostics/profiling` | `{"enabled": true\|false}` | `{"enabled": bool}` |
| `DELETE /api/diagnostics/profiling` | — | `{"ok": true}` (clears the samples, keeps the mode) |

The mode is off by default, persists until reboot and never writes to flash/NVS.
A sample is recorded per LLM HTTP request (a three-round tool loop records three
samples). Every numeric field whose measurement is unavailable is `null`, never
`0`. `sizes.history_json_bytes` and `timings_ms.serialize_json`/`json_parse` are
currently not measured and always `null` (rendering the message tree in the
sampling path would itself allocate).

```jsonc
{
  "enabled": true,
  "method": "heap_caps_sample",  // granularity/limitations are documented
  "samples": [
    {
      "seq": 1,
      "started_unix_seconds": 1765000000,
      "duration_ms": 1620,
      "scope": "production",          // production | diagnostic
      "memory": {
        "internal_free_before_bytes": 180000,
        "internal_free_after_bytes": 120000,
        "psram_free_before_bytes": 5400000,
        "psram_free_after_bytes": 5300000,
        "psram_min_free_during_bytes": 5280000,
        "psram_largest_free_block_bytes": 5200000
      },
      "sizes": {
        "request_json_bytes": 3100,
        "response_json_bytes": 900,
        "system_prompt_bytes": 820,
        "history_json_bytes": 1400
      },
      "timings_ms": {
        "serialize_json": 4,
        "http_total": 1500,
        "time_to_first_byte": 420,
        "json_parse": 6,
        "tool_execution": 0,
        "total": 1620
      },
      "agent_loop_iterations": 1
    }
  ]
}
```

The numbers are *samples*, not peak measurements: heap sampling granularity is
limited to the ESP-IDF allocator, and `*_min_free_during_bytes` is the
`heap_caps_get_minimum_free_size()` watermark, which is a real low-water mark but
only since boot (the UI must not present before/after deltas as peak usage).
`memory.psram_min_free_during_bytes` can therefore be lower than any per-request
value: it is a lower bound observed by the allocator, not the request's peak.

## Diagnostic LLM test endpoints

`POST /api/llm/test` (body: `{ "check": "connection"|"tools"|"vision", "config": { … } }`)
returns `{ "job_id": 12 }`. `DELETE /api/llm/test?id=12` sets the abort flag of a
running job and answers `{ "job_id": 12, "cancelled": true }` (`false` when the
job already finished, `404` for an unknown id). `GET /api/llm/test?id=12` returns:

```jsonc
{
  "job_id": 12,
  "status": "completed",   // queued | running | completed | cancelled | timeout | error
  "done": true,
  "ok": true,
  "check": "tools",
  "message": "Tool round trip succeeded.",
  "stages": [                 // NEW: per-stage result of the check
    { "id": "transport", "status": "passed" },
    { "id": "authentication", "status": "passed" },
    { "id": "api", "status": "passed" },
    { "id": "model_response", "status": "passed" }
  ],
  "duration_ms": 1800,
  "provider_identity": "openai",
  "model": "gpt-5.4",
  "psram_free_before_bytes": 5400000,
  "psram_free_after_bytes": 5395000,
  "psram_largest_free_block_bytes": 5300000,
  "prompt_tokens": 120,
  "completion_tokens": 30,
  "reasoning_tokens": 0,
  "total_tokens": 150,
  "cost_usd": 0.0001
}
```

`status` becomes `completed` only after every temporary allocation of the job has
been released. Only one diagnostic job may run at a time; a second request returns
`409 Conflict`. Error messages are structured and redacted: they never contain API
keys, bearer tokens, URLs with credentials or provider payload fragments.
