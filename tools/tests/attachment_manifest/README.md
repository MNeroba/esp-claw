# Durable attachment manifest host regression (STO-03 follow-up)

Focused native regression for the bounded, versioned durable attachment
identity/ownership manifest and its temporary-only cleanup.

## Run

```bash
python3 tools/tests/attachment_manifest/run_tests.py --sanitize
```

Requires a C compiler and an OpenSSL installation (auto-discovered via
Homebrew on macOS; override with `OPENSSL_PREFIX`).

The runner compiles the real
`components/claw_modules/claw_utils/src/claw_utils_attachment_manifest.c` and
the real `claw_utils_file.c` staged publication helper. Only ESP-IDF error/log
shims and the mbedtls SHA-256 surface are host adapters; SHA-256 itself is
OpenSSL's implementation.

## Covered behavior

- atomic save/load through the shared transaction helper, generation header and
  no leftover `.claw-txn` directory;
- a stale unresolved transaction blocks replacement while the previous manifest
  remains readable;
- corrupt and partial manifests are quarantined (`.corrupt`, `.corrupt.N`) and
  never partially adopted;
- restart reconciliation reports available/missing/changed/unknown-owner and
  retains every record without writing or deleting;
- same-path replacement is detected at read time and never adopted;
- unknown owners are retained and are never cleanup candidates;
- TTL cleanup deletes only positively owned, temporary, unreferenced, old,
  identity-matching files and retains referenced, permanent, changed, missing
  and unknown-owner records;
- dry-run preview and bounded deletion limits;
- the 48-record capacity budget: host-measured record/table size (424 B per
  row, 20,352 B for the table), explicit refusal to evict unknown owners, and
  the `ESP_ERR_NO_MEM` fail-closed result for a full unknown-owner table or a
  table containing only ineligible temporaries;
- eviction order: oldest unreferenced temporary WebIM metadata first, then the
  oldest accepted known-owner record, while older unknown-owner, referenced
  temporary and non-WebIM temporary rows are retained; every eviction keeps
  the file and a save/reload preserves the post-eviction window and reconcile
  counts;
- manifest file-size bound: 48 maximum-length records serialize to 28,235 B,
  below the 28,876 B derived bound and the unchanged 32 KiB load cap, and the
  worst-case manifest loads back with every field intact;
- positive-owner conflicts fail explicitly.

## Residual risks / boundaries

- The manifest is a bounded recent window (48 records); metadata for older
  accepted records may be evicted while the file and raw history remain. Once
  evicted, the path is `NOT_TRACKED`: read-time verification, mutation fencing
  and cleanup no longer see it, and a later add can only measure the
  then-current bytes, so a replacement made while the record was absent cannot
  be detected. Unknown owners are never evicted; a full table of them fails
  closed instead. Evicting an unreferenced temporary also removes its only
  cleanup candidate, so the file can remain as an untracked orphan; metadata
  eviction is not cleanup.
- The capacity/RAM numbers are host measurements of the real header type. The
  production source independently asserts a 448 B per-row and 21 KiB loaded
  structure ceiling, but no ESP-IDF/board heap measurement was run.
- Read-time verification is wired to the Files download endpoint and to core
  media preparation/history reads through
  `tools/tests/attachment_consumers/run_tests.py`. Mutation fencing is a
  separate cooperating slice; non-cooperating writers are not covered.
- Telegram photos/documents register bounded records; voice and objects above
  the manifest object cap remain untracked.
- Cleanup runs only at HTTP startup, at most two deletions per boot, and is not
  a FATFS power-loss or concurrent-writer proof.
- The test does not run ESP-IDF, a board, NVS, or real DATA.
