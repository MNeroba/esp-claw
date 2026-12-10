# Attachment pins host regression (STO-03 slice)

Focused native regression for the transient attachment-identity pins and the
file-mutation conflicts they enforce.

## Run

```bash
python3 tools/tests/attachment_pins/run_tests.py --sanitize
```

Requires a C compiler and an OpenSSL installation (auto-discovered via
Homebrew on macOS; override with `OPENSSL_PREFIX`). The bundled cJSON sources
under `application/edge_agent/managed_components/espressif__cjson` are used.

The vendored cJSON source is compiled as a separate object; on macOS only that
object gets `-Wno-deprecated-declarations` for the SDK's `sprintf` deprecation.
OpenSSL 3's deprecated one-shot SHA-256 API is localized to the test adapter in
`include/mbedtls/sha256.h` with compiler diagnostic pragmas, so test and
production sources keep the suite's warnings-as-errors policy.

The runner:

1. compiles the real `components/claw_modules/claw_utils/src/claw_utils_file_pin.c`
   with the production streaming SHA-256 calls adapted to OpenSSL;
2. extracts the real `cap_files` write/delete handlers and the real
   `claw_core_release_image_pins` helper verbatim from their production
   translation units;
3. runs the scenarios under ASan/UBSan;
4. runs `clang -fsyntax-only` over copies of the modified
   `http_server_files_api.c`, `http_server_webim_sessions.c`, `cap_files.c` and
   `claw_core_agent_loop.c` against a stub include tree. This is a
   header/field/API drift check, not an ESP-IDF build.

## Covered behavior

- pin acquisition for a new path, shared acquisition for identical bytes and
  reference-counted release;
- SHA-256 identity matches the FIPS 180-4 `"abc"` vector;
- a same-path replacement while pinned conflicts on acquire and verify and is
  never adopted;
- malformed release metadata retains the pin;
- the bounded registry rejects the 17th distinct path with `ESP_ERR_NO_MEM`;
- missing/relative/too-long paths and files above the 1 MiB pin cap are
  rejected;
- exact, descendant and prefix-boundary mutation decisions (`/a/b` does not
  match `/a/bc`);
- production `cap_files` delete/write handlers return a pinned conflict and
  leave the original bytes untouched, then succeed after release;
- the core release helper drops exactly the paths in the queued request
  description.

## Residual risks / boundaries

- The pin registry is in RAM and does not survive reboot; the in-RAM request
  queue is lost with it.
- Lua `storage` writes/deletes/renames and the Telegram attachment path are not
  guarded yet. See `docs/development/attachment-lifecycle.md`.
- Pin acquisition hashes the file once and consumption hashes the read buffer
  again; both are bounded by the 1 MiB cap and the 512 KiB Web Chat limit.
- The registry costs about 4.75 KiB of static RAM (16 x 304-byte entries).
- Mutation checks are best-effort against writers that do not cooperate with
  the registry; read-time verification converts such a race into an explicit
  conflict at consumption, not a silent substitution.
