# Hardware validation — 2026-12-11

Board: ESP32-S3 N16R8, `/dev/cu.usbmodem5D010888401`, WiFi `192.168.8.207`.
Firmware: final `v0.1.0-453-gae1c663b`, clean git commit, IDF 5.5.3, app
2,621,504 B, SHA-256 `c9390efde45b9bb402d07df7e685ab664a1243f35670cb2083f6a0c22803bf0a`
(earlier clean `v0.1.0-425-g398d3625` used for the first smoke).
Both `ota_0` and `ota_1` were written with this image; otadata reports the active
entry valid.

## Verified

- Power-on boot and two authenticated software restarts; each returned a new
  `boot_id`, `Software restart`, same clean git version, no unexpected reset.
- UI served from the device is byte-identical to the tracked gzip:
  232,071 B, SHA-256 `1bb6387ad76570d3ccb9cab0d2008b922f8ca2f210c39233acad5405010b4d0e`,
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
