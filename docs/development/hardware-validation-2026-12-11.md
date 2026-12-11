# Hardware validation — 2026-12-11

Board: ESP32-S3 N16R8, `/dev/cu.usbmodem5D010888401`, WiFi `192.168.8.207`.
Firmware: final `v0.1.0-460-g94334000`, clean git commit, IDF 5.5.3, app
2,632,112 B, SHA-256 `7fd296f3f158439328bec6176cd26ca342be63ffdf3ea2816a5939e1f7c2004f`
(earlier clean `v0.1.0-425-g398d3625` used for the first smoke).
Both `ota_0` and `ota_1` were written with this image; otadata reports the active
entry valid.

## Verified

- Power-on boot and two authenticated software restarts; each returned a new
  `boot_id`, `Software restart`, same clean git version, no unexpected reset.
- UI served from the device is byte-identical to the tracked gzip:
  232,647 B, SHA-256 `d2395b6464bf689b8820698b6b3206017e03e6cf81e6e1eac3373173888e5ee9`,
  `Content-Encoding: gzip`, one `Cache-Control: no-store, max-age=0`.
- DATA memory files unchanged before/after flash and restarts:
  `identity.md 7e1cf620…f990`, `soul.md ff897c18…3fdf`,
  `user.md 43518ec4…2ccd`, `memory_records.jsonl 466a8cf6…0c51`,
  `memory_index.json be5d3f18…a06a`.
- Device UI route smoke: authenticated headless Edge loaded 13 routes (status, basic, llm, im, memory, skills, webim, automations, files, webreq, system, capabilities, skillcatalog) in both EN and RU with the app shell and correct hash; no route fell back to login.
- Responsive device matrix: 13 routes × EN/RU × 320/390/768/1280/1920 = **130 PASS** with no document horizontal overflow; the RU/320 capabilities overflow found by this matrix was fixed with `table-fixed` and re-verified.
- Config preserved after both OTA boots (`led_indicator=1,off…`, `memory_mode=smart`,
  `auto_compaction=true`, `context_target_tokens=16384`, `recent_messages=12`).
- GPIO38/RMT indicator: setting `1,manual,10,ff0000,…` made status `supported=true, owned=true, result=ok, rgb=0x1A0000` (10% brightness), proving the driver acquired GPIO38 and refreshed; restoring `1,off,…` returned `owned=false, result=off` and released the driver.
- OTA switching: booted `ota_1` (`v0.1.0-425-g398d3625`) after switching otadata, then switched back to `ota_0`; both boots reported clean same version and DATA hashes stayed unchanged.
- Authenticated routes `/api/status`, `/api/config`, `/api/automations`,
  `/api/webim/sessions`, `/api/files`, `/api/skills`, `/api/lua-modules`,
  `/api/capabilities` return 200.
- `hash=1` listing returns SHA-256 per regular file and `hash_complete=true`; `/memory/identity.md` matched the downloaded digest exactly (7e1cf620…f990).
- Restart overlay (UI-02): clicking Restart showed the waiting overlay; after reboot the old RAM session expired and the app moved to administrator sign-in rather than claiming success. Re-login reported a new boot_id and the same clean firmware.
- Restart auto-resume: clicking Restart, rebooting into sign-in, then setting a fresh admin session returned the page to Status without a second restart request; the pending intent resumed and the overlay closed.
- JSON root type: POST `/api/config` with `[]` returns 400 and changes nothing.
- LLM registry validation: POST with `llm_backend_type=bogus` returns 400 `unknown LLM backend type` and does not save.
- Config validation: a valid partial `led_indicator` save returns 200; an unknown field returns 400 without changing status/config.
- Duplicate-key rejection: POST /api/config with a duplicated `led_indicator` returned HTTP 400 `Invalid JSON body`; status still reported `owned=false, result=off`, proving no mutation.
- Manifest self-protection: uploading `/attachment_manifest.txt` returns
  HTTP 409 `attachment_manifest_conflict` and creates no file.
- Internal heap ≈184.6 KiB free, PSRAM ≈5.39 MiB free after boot.

## Not yet verified on hardware

GPIO38/RMT visual behavior and recovery, BLE presence/Wi-Fi reconnect stress,
OTA slot switching/rollback, Telegram live send/retry, attachment manifest
power-loss/reboot with real tracked files, FATFS fault injection, full RU/EN
browser matrix and LLM requests. These remain HW/VAL gates.

## Remaining gates (owner/environment)

- BLE presence needs a test peripheral and a runtime/CLI trigger; the UART console is not exposed over the connected USB port.
- Wi-Fi reconnect stress needs an AP/router disruption or temporary credentials with serial recovery.
- Telegram live send/retry needs explicit authorization to message the configured admin.
- FATFS power-loss needs a physical power cut during a disposable write.
- MCP-04 needs the resolved SDK/target; RESTORE/MIG need live DATA and explicit owner approval.

## Stabilization build — second pass (2026-12-11 evening)

Flashed both OTA slots with the stabilization firmware built from `92b22f06`:

- `edge_agent.bin`: 2,640,160 B, SHA-256
  `caa042839213db2b4f580027a847c14c912fdd96a02c550c9655e38661f4c7ad`.
- Embedded UI gzip: 232,903 B, SHA-256
  `f6d7b0d771c53c0df2e318991ccbcb19e9184ee41583be7eabc6ca2d2063efce`.
- Boot version reported by the serial console:
  `v0.1.0-484-g92b22f06`, ESP-IDF `v5.5.3`.
- HTTP console answered `200`; auth remains enabled.

### Serial-console evidence (no HTTP credentials used)

`cap call get_system_info {"sections":["version","memory"]}`:

```json
{"version":{"esp_claw":"0.1.0","esp_claw_git":"v0.1.0-484-g92b22f06"},
 "memory":{"internal_free":184463,"internal_total":326723,
           "internal_min_free":174567,"internal_largest_free_block":102400,
           "psram_free":5364044,"psram_total":5836980,
           "psram_largest_free_block":5242880}}
```

`cap call memory_list {}` returned the existing BLE identity item. Reading
`/fatfs/memory/memory_index.json` and `memory_records.jsonl` after reboot:

- records size **485 B**;
- index `records_revision = fnv1a64:d64f7be7a9aa1e81:485`;
- an independent FNV-1a 64 calculation over the exact 485-byte records file
  produced the same value, proving the derived index is current after reboot.

`cap call automation_list {}` and `automation_history {}` returned `[]` without
failing store initialization. The unreadable `/automations/state/?` entry still
exists and still makes recursive `ls`/file listing fail; recovery now skips it
and the automation manager starts. Removing that orphan entry requires a
DATA-side operation and was left to the owner.

### Still open

Visual RGB (manual white 100%, 1/10% scaling), real 128/256/512 image
heap/PSRAM deltas during an LLM request, FATFS power-loss, BLE/Wi-Fi stress and
Telegram live send/retry still need the interactive hardware pass. The numbers
above are idle-after-boot measurements, not request peaks.

### Additional serial-console evidence

`cap call get_system_info {"sections":["cpu","uptime","storage","ip"]}`:

```json
{"uptime_ms":128100,
 "cpu":{"usage_percent":0,"task_count":22,"core_count":2},
 "storage":{"app_partition":"ota_0","storage_total":3076096,
            "storage_free":2265088},
 "ip":{"connected":true,"ip":"192.168.8.207"}}
```

`hwmap query gpio:38` reported `EXCLUSIVE, USE_COUNT 0, (free)`, consistent
with the indicator being Off in the current configuration. GPIO38 is therefore
available for the manual/auto indicator or Lua `led_strip` test; a claim will
appear in `hwmap` after the mode is changed and the next status sample runs.

`hwmap` also showed every other GPIO/SPI/I2C/UART/I2S/ADC/LEDC resource free;
no leaked hardware lease was observed at idle.

### Scheduler UTF-8 finding and re-check

Before the fix, `cap call scheduler_list {}` returned long Russian schedule
text ending in `Ф�`; the fixed 256-byte field had been cut byte-wise. After
`d932a41a` (UTF-8-bounded scheduler text copier), the same serial query returned
6 entries with **no U+FFFD / replacement character**; long text now ends on a
complete Cyrillic glyph. Firmware built from `d932a41a`: 2,640,288 B,
SHA-256 `2e7714b2b39f9f1902ced19bc921175db9126d21eec4973461f8a6c7d166a0a8`.
After the payload-bound change, firmware 2,640,400 B / SHA-256
`7124c668639c13ddbc2ffc620da87a3d1d040ecd31f3bec2f55d57ad37120f98` returned
6 scheduler entries with valid JSON payloads and no replacement characters.
