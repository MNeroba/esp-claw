# Validation snapshot — 2026-12-10

Baseline: `dfc4c875` (host matrix), later code slices noted in CHANGELOG.
Environment: ESP-IDF 5.5.3, xtensa-esp-elf-gcc 14.2.0, Apple clang 21, Node 24.11,
pnpm 11.5, macOS arm64.

## Passed

- Host suites: attachment_pins, automation drafts (4/5, upload skipped), automation
  update lifetime, core response dispatch, history checkpoint, HTTP config secrets,
  HTTP WebSocket leases, indicator config, LED lifecycle, MCP policy, memory context
  merge, partition defaults, physical estimate, session memory safety (96 functions,
  717 assertions; no UBSan reports after the packed-index fix), status indicator,
  txn journal, and the Python unittest discovery (41 tests).
- Component suites: cap_im callback/i18n, scheduler delivery/retry/state, claw_cap
  policy/provenance, claw endpoint, event router, memory history window.
- Frontend: typecheck, production build, 80 Node tests; embedded gzip matches the
  generated artifact.
- Docs: doc-line check, Astro check, build (45 pages), EN-only routes and local links.
- ESP-IDF clean build from `git archive HEAD`: PASS, app image 2,590,064 B; app
  partition 5 MiB with 51% free.

## Not executable on this host

GNU-only `--wrap`/`-no-pie`/`--gc-sections` suites: attachment_writes,
boot_seed_recovery, file_capability_writes, storage_stream_writes (also needs Linux
Lua 5.4), headless_display. cJSON deprecation under `-Werror` blocks some IM/context
suites unless warnings are suppressed; diagnostic runs pass. These are toolchain
limitations, not product passes.

## Baseline harness issues

`llm_memory_lifetime` lacks a `freertos/event_groups.h` stub; automation draft upload
extraction omits newly added static helpers; `cap_im_context_memory` has a test-source
string-concatenation warning. The packed-index misaligned-store UB found here was
fixed in `276bf550`.

## Still required

Physical board boot/flash/OTA/NVS/GPIO38/BLE/Wi-Fi, Telegram live transport, FATFS
power-loss injection, and the full RU/EN browser matrix remain hardware/blocked
gates. This snapshot is host/build evidence only.
