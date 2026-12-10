# Durable attachment mutation fencing host regression (STO-03 follow-up)

Focused native regression for mutation conflicts against the durable attachment
manifest: the pure predicate, the process-wide store predicate, manifest
self-protection, and byte preservation in the Files API, `cap_files` and
absolute Lua storage writers.

## Run

```bash
python3 tools/tests/attachment_mutation_fence/run_tests.py --sanitize
```

Requires a C compiler and an OpenSSL installation (auto-discovered via
Homebrew on macOS; override with `OPENSSL_PREFIX`). The runner compiles the real
`claw_utils_attachment_fence.c`, `claw_utils_attachment_store.c`,
`claw_utils_attachment_manifest.c`, `claw_utils_file.c`,
`claw_utils_file_pin.c`, the repository's cJSON, and the real Files API
upload/delete/mkdir handlers plus the real `cap_files`
write/delete/copy/move handlers (the latter two extracted verbatim from their
production translation units). Only ESP-IDF error/log shims, FreeRTOS recursive
mutexes and the mbedtls SHA-256 surface are host adapters; SHA-256 itself is
OpenSSL's implementation. A `-fsyntax-only` pass also checks the edited Lua
storage module against the vendored Lua headers and minimal cap_lua/NVS stubs.

## Covered behavior

- pure predicate: exact path, descendant directory, component-boundary
  (`/inbox/webim` does not match `/inbox/webim2`), ASCII case-insensitive and
  lexically normalized matches;
- manifest self-paths: `attachment_manifest.txt`, `.corrupt`,
  `.corrupt.N`, `.claw-txn` and its children are always reserved; a name that
  only shares the prefix (`attachment_manifest.txtx`) is not;
- untracked paths are allowed; paths that are too long or relative are
  unverifiable and fail closed;
- missing manifest: self-paths are fenced while ordinary writes stay allowed
  (the device is not bricked);
- store predicate: exact/descendant conflicts, forgotten records release the
  path, and a closed store reports allowed;
- Files API: upload (including a case-only variant) returns 409 before staging
  and again before publication, delete/recursive delete conflict 409, mkdir on
  the manifest path conflicts 409; all tracked/manifest bytes are preserved
  and untracked upload/delete/mkdir still succeed;
- `cap_files`: `write_file`, `delete_file`, `copy_file` destination and
  `move_file` source+destination conflict and leave bytes untouched; copying
  from a tracked source (read-only) still succeeds;
- corrupt manifest: quarantined and preserved, store opens degraded with zero
  records, quarantine copy is reserved, no global `/inbox/webim/` lockout, and
  cleanup deletes nothing.

## Residual risks / boundaries

- The fence is a predicate consulted before publication, not a global writer
  lock. A writer that starts before the check, a non-cooperating VFS writer, an
  evicted record, or an 8.3/non-ASCII alias outside ASCII folding can still
  change bytes; read-time verification then reports the explicit
  unavailable/changed state.
- Relative Lua paths are not resolved and stay outside the guard (documented in
  `docs/development/attachment-lifecycle.md`).
- After a corrupt manifest is quarantined, previously tracked paths cannot be
  enumerated; a user write can replace them. Manifest cleanup has no records
  and deletes no file.
- The test does not run ESP-IDF, a board, NVS, FATFS, or a real power-loss
  scenario.
