# Hardware validation — 2026-12-11

Board: ESP32-S3 N16R8, `/dev/cu.usbmodem5D010888401`, WiFi `192.168.8.207`.
Firmware: final `v0.1.0-439-gf1b27039`, clean git commit, IDF 5.5.3, app
2,615,120 B, SHA-256 `08d0137a28033117c1a9645ddb15434cd96f1b4d037803d20cb3d03a78ea35a4`
(earlier clean `v0.1.0-425-g398d3625` used for the first smoke).
Both `ota_0` and `ota_1` were written with this image; otadata reports the active
entry valid.

## Verified

- Power-on boot and two authenticated software restarts; each returned a new
  `boot_id`, `Software restart`, same clean git version, no unexpected reset.
- UI served from the device is byte-identical to the tracked gzip:
  230,701 B, SHA-256 `e896f6d5d3ecf2e296131ac1596072c39bcaac32dca17d32b581e701011027c4`,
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
- `hash=1` listing returns SHA-256 per regular file; `/memory/identity.md` matched the downloaded digest exactly (7e1cf620…f990).
- Manifest self-protection: uploading `/attachment_manifest.txt` returns
  HTTP 409 `attachment_manifest_conflict` and creates no file.
- Internal heap ≈184.6 KiB free, PSRAM ≈5.39 MiB free after boot.

## Not yet verified on hardware

GPIO38/RMT visual behavior and recovery, BLE presence/Wi-Fi reconnect stress,
OTA slot switching/rollback, Telegram live send/retry, attachment manifest
power-loss/reboot with real tracked files, FATFS fault injection, full RU/EN
browser matrix and LLM requests. These remain HW/VAL gates.
