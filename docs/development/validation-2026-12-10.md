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

## Host-harness follow-up — 2026-12-11

The baseline harness gaps above were addressed in test runners and stubs only;
no firmware code was changed.

- `llm_memory_lifetime`: added the missing `freertos/event_groups.h` type stub
  and linked the production `claw_utils_file_pin.c` now referenced by media
  preparation. cJSON is compiled as a separate object. Sanitized run **PASS**.
- `automation_drafts`: the upload extraction now includes
  `files_mutation_conflicts` and `files_send_pinned_conflict` (with host stubs
  for the pin check and response status). The four draft tests **PASS**; the
  upload subtest compile-checks the extracted handler and reports **SKIP** on
  macOS because Apple ld does not implement GNU `--wrap`. It remains Linux-only
  for runtime fault injection.
- `cap_im_context_memory`: fixed the adjacent-string-literal warning with a
  named fixture constant and scoped cJSON deprecation suppression to the cJSON
  object; **PASS**.
- Telegram `history`, `http_transport`, `ingress` and `progress_session`
  runners compile cJSON separately; all **PASS**.
- `attachment_pins`, `physical_estimate` and `mcp_policy` use the same
  cJSON-object scoping (OpenSSL's deprecated SHA-256 surface is localized to the
  attachment-pins test adapter); all **PASS**. The attachment-pins syntax check
  also resolves the HTTP server's new internal attachment header directory.
- `automation_update_lifetime` already used separate cJSON compilation and
  remains **PASS**.

The GNU `--wrap`/`-no-pie`/`--gc-sections` suites listed under "Not executable
on this host" were not changed and remain documented as Linux/GNU-only.

## Lua storage path resolution follow-up — 2026-12-11

`python3 tools/tests/attachment_mutation_fence/run_tests.py --sanitize` now
compiles the repository's vendored Lua 5.4 sources and executes the real
`lua_module_storage.c` through a `lua_State`, in addition to the existing
Files/cap_files fence binary and Lua syntax check. It covers relative and
absolute DATA paths, `.`/`..`/repeated-separator normalization, traversal and
prefix-boundary rejection, the DATA root self-path, NUL/backslash/overlong
failure, manifest self-protection while the store is open and closed, tracked
and pinned relative paths, and exact byte preservation. The sanitized run
**PASS**. The Linux-only `storage_stream_writes` extraction was updated to carry
the resolver helpers and was syntax-checked on this host; it was not executed
because it requires a Linux Lua 5.4 shared library and GNU linker wrapping. No
ESP-IDF build, device run or FATFS power-loss test was performed.
