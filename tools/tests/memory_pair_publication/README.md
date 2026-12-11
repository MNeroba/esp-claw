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
- Bounded resources: fixed v2 journal (578 bytes; v1 570-byte journals are
  still read), two stage files, two backups, no new task, no DATA migration and
  no directory or file enumeration outside the deterministic
  `<index>.claw-pair` directory. The prior CRC adds one streaming read of each
  existing target before `PREPARED`; the fixed 256-byte CRC buffer keeps the
  extra stack bounded.

## Journal format and compatibility

- v2 (current, 578 bytes): both prior sizes, both prior CRCs, both staged
  sizes and both staged CRCs. A prior backup is trusted only after its size
  **and** `old_crc` match. Same-size old/new target content is classified with
  `old_crc`/`new_crc`; "not the new bytes" is no longer accepted as prior.
- v1 (legacy, 570 bytes): decoded only at exactly 570 bytes. It has no prior
  CRC, so recovery never restores or deletes a v1 backup. It resolves only
  states that need no prior-content proof: `STAGING` without backups, a
  fully new pair with no backups (committed), and a proven-absent prior pair.
  Everything else returns `RETAINED` with all artifacts untouched. A padded,
  truncated or version/length-mismatched journal is corrupt and retained.
- A CRC/stat/open/read error is never treated as a content match or mismatch.
  It is an error: the transaction is retained.

## Transaction order

1. `claw_utils_file_pair_txn_begin()` creates `<first>.claw-pair`
   exclusively and writes `journal` (phase `STAGING`). Existing directories are
   never adopted; `begin` fails with `ESP_ERR_INVALID_STATE`.
2. Both replacements are written to `new.0`/`new.1`; live targets are untouched.
3. Commit flushes, fsyncs and closes both stages, stats both targets, hashes
   each existing prior file (size + CRC), records prior sizes/existence/CRCs
   and the CRC of each staged replacement, then writes phase `PREPARED`.
   Publication is forbidden before this record; an unreadable prior file fails
   the commit before any rename.
4. First member: `target0 -> old.0` (backup size+prior CRC verified), phase
   `FIRST_BACKED_UP`, `new.0 -> target0` (size+CRC verified), phase
   `FIRST_PUBLISHED`.
5. Second member: `target1 -> old.1` (backup size+prior CRC verified), phase
   `SECOND_BACKED_UP`, `new.1 -> target1` (size+CRC verified), phase
   `COMMITTED`.
6. Backups and metadata are removed only while each backup still proves its
   recorded prior size+CRC. A cleanup failure (or an unverifiable leftover
   backup) is logged and retained; it is not reported as a failed write.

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
   backed up with matching size+prior CRC (or the journal is `COMMITTED` with
   absent-or-verified backups): keep the verified new pair, remove metadata
   (`CLEANED_COMMITTED`).
3. Both targets prove the prior pair (v2 size+`old_crc`; absent when the prior
   member did not exist): remove unpublished stages/metadata
   (`CLEANED_ABORTED`).
4. Otherwise restore the prior pair deterministically. A live target is
   removed only when its content matches the staged CRC and the prior backup
   proves the recorded size+`old_crc` (re-verified immediately before it
   becomes the only live copy); a target that did not exist before is removed
   only when its stage was consumed. Then `target -> prior` for each member
   (`RESTORED`).
5. Empty `.claw-pair` directory after cleanup removed the journal last:
   remove the empty directory without touching targets (`CLEANED_STALE`).
6. Corrupt/torn/wrong-length journal, foreign entries, missing required
   backup, size or CRC mismatch, read error, symlink/non-regular artifact, or
   any unprovable state: return `ESP_ERR_INVALID_STATE`/`RETAINED` and leave
   every file in place. A v1 transaction that needs prior bytes is always in
   this class. `claw_memory_init()` then fails instead of exposing a possibly
   mixed pair.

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
- equal-size old/new content distinguished by `old_crc`/`new_crc`;
- same-size corrupt/stale backup retained untouched (restore and committed
  cleanup paths), and a same-size third target state retained;
- corrupt, truncated, padded, version/length-mismatched and unreadable
  journals retained;
- legacy v1 journals: staging/prepared retained, v1 backup never restored or
  deleted, committed-new/no-backup cleaned, both-prior leftover retained;
- unreadable prior file during commit, unreadable backup and unreadable target
  during recovery (non-root);
- interrupted-cleanup leftovers resolved and the same pair names immediately
  reusable; a corrupt leftover keeps the names blocked;
- wire/struct size pinning and a v1/v2 decode round trip (`test_footprint`);
- corrupt journal, wrong partner name, foreign entry, non-regular target,
  missing journal and mismatched backup retention;
- the production `claw_memory_publish_index_markdown()` and
  `claw_memory_recover_pair_publication()` seams, including fail-closed
  initialization on an ambiguous transaction;
- source-order regression that all three writers use the pair helper and that
  compaction rewrites `memory_records.jsonl` only after the pair is durable.

## Residuals

- Host tests do not prove FATFS power-loss semantics. Recovery assumes writers
  are quiesced (boot/startup). A live reader can still observe the two renames
  in sequence and must not infer pair coherence from one member; only
  restart/recovery is guaranteed to present a coherent pair.
- Prior CRC is not cryptographic and does not protect against a
  non-cooperating writer racing the same names. Such a race is detected only
  as a verification failure and then retained; the memory write lock and the
  exclusive transaction directory are the cooperation boundary.
- Every publication now reads each existing target once to compute `old_crc`
  (and again right after the backup rename). This is bounded RAM/stack but
  doubles the prior-file read cost at commit time; the measurement is the
  fixed 256-byte buffer, not a heap allocation.
- A v1 transaction that needs prior bytes cannot be resolved automatically and
  keeps `claw_memory_init()` failing closed until an operator removes it or
  restores the pair. This is deliberate: v1 has no prior CRC, so size alone is
  not accepted.
- `memory_records.jsonl` is not part of the pair. The append log is the source
  of truth; the index root now carries a `records_revision`
  (`fnv1a64:<hex>:<size>`) and boot/next-write reconciliation detects and
  repairs divergence. A crash after a successful pair publication but before
  the compaction log rewrite leaves the prior superset log and an index that is
  newer than records; the next boot/operation rebuilds the derived pair from
  those retained records. Store/forget append the record before the pair; a
  failed pair leaves one extra (monotonic) log record, reports failure, marks
  health DEGRADED, and reconciles on the next write/boot. The full contract is
  documented in `tools/tests/memory_compaction/README.md`.
- An ambiguous retained transaction makes `claw_memory_init()` fail closed
  until an operator resolves or removes it; there is deliberately no automatic
  guess or DATA migration.
- Creation of a missing default index or `MEMORY.md` at first boot (or after
  one was manually deleted) still uses the existing independent
  `ensure_file_with_default()` calls. That is seed/repair creation, not
  replacement of an existing pair; if only one file was deleted the other is
  preserved as before.
- No ESP-IDF build, FATFS target test, power interruption or on-device
  resource measurement was performed in this slice.
