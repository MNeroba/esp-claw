# Memory index / MEMORY.md paired publication

STO-01 slice: the long-term memory derived index (`memory_index.json`) and its
human-readable rendering (`MEMORY.md`) were previously replaced by two
independent single-file writes. A fault after the first write left a mixed
pair. This harness covers the bounded pair transaction that replaces both.

## Scope and exact pair

- Pair: `<memory_root>/memory_index.json` (first) and
  `<memory_root>/MEMORY.md` (second).
- Protected paths: store, update-after-store, forget and compaction all publish
  through `claw_memory_publish_index_markdown()`.
- Raw records (`memory_records.jsonl`) are not part of the pair. Store/forget
  append to the log, which is monotonic. Compaction now rewrites the log only
  after the derived pair is durable, so a failed pair publication never
  replaces raw records; a failed log rewrite leaves the prior (superset) log.
- Bounded resources: fixed 570-byte journal, two stage files, two backups, no
  new task, no DATA migration and no directory or file enumeration outside the
  deterministic `<index>.claw-pair` directory.

## Transaction order

1. `claw_utils_file_pair_txn_begin()` creates `<first>.claw-pair`
   exclusively and writes `journal` (phase `STAGING`). Existing directories are
   never adopted; `begin` fails with `ESP_ERR_INVALID_STATE`.
2. Both replacements are written to `new.0`/`new.1`; live targets are untouched.
3. Commit flushes, fsyncs and closes both stages, stats both targets, records
   prior sizes/existence and the CRC of each staged replacement, then writes
   phase `PREPARED`. Publication is forbidden before this record.
4. First member: `target0 -> old.0`, phase `FIRST_BACKED_UP`,
   `new.0 -> target0` (size+CRC verified), phase `FIRST_PUBLISHED`.
5. Second member: `target1 -> old.1`, phase `SECOND_BACKED_UP`,
   `new.1 -> target1` (size+CRC verified), phase `COMMITTED`.
6. Backups and metadata are removed. A cleanup failure is logged and retained;
   it is not reported as a failed write.

The journal is advanced *after* each destructive rename. Recovery therefore
also accepts the previous phase when the on-disk artifacts prove the rename
happened: it never relies on phase alone to decide that a target was untouched.

## Recovery order

`claw_utils_file_pair_txn_recover(first, second, &action)` is called from
`claw_memory_init()` before either file is read or defaulted.

1. `STAGING`: no rename can have happened (PREPARED precedes all renames).
   Discard stages/journal; leave targets untouched. Any backup present is
   ambiguous and retained.
2. Both targets match the staged size+CRC and the prior pair is still fully
   backed up (or the journal is `COMMITTED` with absent-or-valid backups):
   keep the verified new pair, remove metadata (`CLEANED_COMMITTED`).
3. Both targets already match the prior pair: remove unpublished
   stages/metadata (`CLEANED_ABORTED`).
4. Otherwise restore the prior pair deterministically. A live target is
   removed only when its content matches the journal CRC and the prior backup
   is proven present (or the target did not exist before and its stage was
   consumed). Then `target -> prior` for each member
   (`RESTORED`).
5. Empty `.claw-pair` directory after cleanup removed the journal last:
   remove the empty directory without touching targets (`CLEANED_STALE`).
6. Corrupt/torn journal, foreign entries, missing required backup, size or CRC
   mismatch, symlink/non-regular artifact, or any unprovable state: return
   `ESP_ERR_INVALID_STATE`/`RETAINED` and leave every file in place.
   `claw_memory_init()` then fails instead of exposing a possibly mixed pair.

## Host tests

```bash
python3 tools/tests/memory_pair_publication/run_tests.py --sanitize
```

The runner compiles the complete production pair publication and recovery
sources. Only libc `open`, `rename`, `unlink`, `fsync` and `fwrite` are
redirected, so fault injection does not replace helper logic.

Covered boundaries:

- stage `fwrite`, stage `fsync`, journal create and stage-file open failures;
- exclusion when a transaction directory already exists;
- each publish/restore rename (prior move, stage publish, rollback);
- each journal update (`PREPARED`, `FIRST_BACKED_UP`, `FIRST_PUBLISHED`,
  `SECOND_BACKED_UP`, `COMMITTED`);
- cleanup `unlink` failures after a verified publication;
- a double fault that leaves rollback unresolved, then recovery restores the
  prior pair;
- forked `_exit()` restart immediately before/after each rename, with recovery
  in the parent;
- hand-built recovery states (prepared, backed-up, first/second published,
  committed, interrupted cleanup, journal-only, empty leftover);
- equal-size old/new content distinguished by the staged CRC;
- corrupt journal, wrong partner name, foreign entry, non-regular target,
  missing journal and mismatched backup retention;
- the production `claw_memory_publish_index_markdown()` and
  `claw_memory_recover_pair_publication()` seams, including fail-closed
  initialization on an ambiguous transaction;
- source-order regression that all three writers use the pair helper and that
  compaction rewrites `memory_records.jsonl` only after the pair is durable.

## Residuals

- Host tests do not prove FATFS power-loss semantics. A live reader can still
  observe the two renames in sequence; only restart/recovery is guaranteed to
  present a coherent pair.
- Size+CRC checks are not cryptographic and do not protect against a
  non-cooperating writer racing the same names. The memory write lock and the
  exclusive transaction directory are the cooperation boundary.
- `memory_records.jsonl` is not in the pair. A crash after a successful pair
  publication but before the compaction log rewrite leaves the prior superset
  log; the next compaction converges. Store/forget append the record before
  the pair; a failed pair leaves one extra log record, which is monotonic and
  converges on the next successful publication.
- An ambiguous retained transaction makes `claw_memory_init()` fail closed
  until an operator resolves or removes it; there is deliberately no automatic
  guess or DATA migration.
- Creation of a missing default index or `MEMORY.md` at first boot (or after
  one was manually deleted) still uses the existing independent
  `ensure_file_with_default()` calls. That is seed/repair creation, not
  replacement of an existing pair; if only one file was deleted the other is
  preserved as before.
- No ESP-IDF build, FATFS target test, power interruption or resource
  measurement was performed in this slice.
