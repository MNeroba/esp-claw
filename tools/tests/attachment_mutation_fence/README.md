# Durable attachment mutation fencing host regression (STO-03 follow-up)

Focused native regression for mutation conflicts against the durable attachment
manifest: the pure predicate, the process-wide store predicate, manifest
self-protection, and byte preservation in the Files API, `cap_files` and Lua
storage. The Lua test resolves relative paths against DATA and executes the real
module through the repository's vendored Lua 5.4 sources.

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
production translation units). It also compiles the vendored Lua 5.4 sources
(excluding the standalone interpreter/compiler), the real
`lua_module_storage.c` and a `lua_State` fixture. Only ESP-IDF error/log shims,
FreeRTOS recursive mutexes, NVS/cap_lua stubs and the mbedtls SHA-256 surface are
host adapters; SHA-256 itself is OpenSSL's implementation. A `-fsyntax-only`
pass also checks the edited Lua storage module against the vendored Lua headers
and minimal cap_lua/NVS stubs.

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
- Lua storage, executed through the real vendored interpreter:
  - relative paths are anchored at DATA and absolute paths must resolve below
    DATA; `.`/`..`, repeated and trailing separators are normalized;
  - traversal outside DATA, a sibling sharing the root prefix, and the DATA root
    itself are refused; backslashes, embedded NULs and overlong paths fail
    closed;
  - manifest self-paths are refused while the store is open and while it is
    closed; a prefix-sharing ordinary name remains writable;
  - tracked and pinned files are refused through relative and absolute
    spellings with exact original bytes preserved; an untracked sibling remains
    writable (no global lockout);
  - binary bytes survive allowed relative write/rename paths and no transaction
    directory is left after success.

## Residual risks / boundaries

- The fence is a predicate consulted before publication, not a global writer
  lock. A writer that starts before the check, a non-cooperating VFS writer, an
  evicted record, or an 8.3/non-ASCII alias outside ASCII folding can still
  change bytes; read-time verification then reports the explicit
  unavailable/changed state.
- Lua path resolution is lexical and does not follow symlinks. The device DATA
  filesystems expose none; the host recursive-delete check rejects symlinked
  ancestors. Read-only Lua storage functions keep the previous process-CWD
  behavior for relative paths. The durable manifest fence folds ASCII case, but
  transient pins match the resolved path exactly, so a FATFS case-only alias is
  not proven for a pin outside the manifest records.
- After a corrupt manifest is quarantined, previously tracked paths cannot be
  enumerated; a user write can replace them. Manifest cleanup has no records
  and deletes no file.
- The test does not run ESP-IDF, a board, NVS, FATFS, or a real power-loss
  scenario.
