# Automation definition/instruction pair publication

Host fault-injection regression for STO-01 automation persistence.

## Document and exact order

An automation definition and its instruction are one logical document:

| member | path |
| --- | --- |
| first target | `DATA/automations/defs/<id>.json` |
| second target | `DATA/automations/defs/<id>.txt` |
| transaction directory | `DATA/automations/defs/<id>.json.claw-pair` |

Both names are in the definition directory because the shared
`claw_utils_file_pair_*` helper requires one same-directory pair. Publication is
performed by `claw_utils_file_pair_publish()`:

1. a journal (magic/version/phase/flags, both basenames, old/new sizes, new
   CRCs) is created exclusively in `<id>.json.claw-pair`;
2. both new contents are written, synced and closed as `new.0` / `new.1`;
3. `PREPARED` is journaled, then the definition is renamed to `old.0` and
   `new.0` is renamed into place, followed by the instruction (`old.1` /
   `new.1`), with `FIRST_BACKED_UP`, `FIRST_PUBLISHED`, `SECOND_BACKED_UP` and
   `COMMITTED` journal updates between the destructive steps;
4. both published targets are size/CRC verified; backups and metadata are
   removed, otherwise retained for recovery.

The order is deliberate: the definition is the canonical member named by the
existing `txn/<id>.json` journal, and `load_def()` reads it first. A live reader
can still observe the two renames in sequence; the pair guarantee is recovery
after an interrupted publication, not a reader lock.

`claw_automation_store_save_def()` is the only write seam used by
`claw_automation_create()`, `claw_automation_update()`, enable/disable,
pause/resume, rollback and boot reconciliation, so all of them use the pair.
A `NULL` instruction means "leave it unchanged": the store reads the current
instruction (new location first, legacy second) and republishes it inside the
pair.

## Drafts

Draft upload/claim remains a single-file operation under
`DATA/automations/drafts/<id>.json` (atomic write plus legacy
`.new`/`.bak`/`.used` recovery); it is not a definition/instruction pair.
Draft confirmation calls `claw_automation_create()`, so the materialized
definition and instruction are published through the pair path. The existing
`txn/<id>.json` definition/instruction/scheduler journal is unchanged: it is
written before `save_def()` and removed after the scheduler is synchronized.

## Legacy layout and recovery

The pre-pair `DATA/automations/instructions/<id>.txt` file is still read when
the pair member is missing. After the next successful pair publication the
legacy file is removed on a best-effort basis; `delete_def()` removes both
locations. The old `.new`/`.bak` recovery walker still runs for every store
subdirectory (including `instructions/`) and explicitly skips
`*.claw-pair` directories, which are owned by the pair recovery code.

`claw_automation_store_init()` resolves every pair transaction directory in
`defs/` before the manager starts. A corrupt journal, foreign entry, wrong
pair name, size/CRC mismatch or a directory that cannot be proven to belong to
the derived `<id>.json` + `<id>.txt` pair makes initialization fail closed:
the old bytes are left in place and no listing, run or authorizer sees a
possibly mixed pair.

Both recovery walkers (`recover_pending_pairs()` and the legacy
`.new`/`.bak`/`.used` walker) distinguish a `readdir()` EOF from an
enumeration error. A failed `opendir()`, `readdir()` or `closedir()` is
returned as an error, so store initialization fails closed instead of
reporting an incomplete scan as a normal recovery. The store also serializes
pair publication with definition+instruction readers through a recursive
mutex: a live reader cannot observe the new definition with the previous
instruction between the two renames. Direct HTTP readers use the same store
API, and execution takes the manager mutation lock for its definition read.

## Tests

```bash
python3 tools/tests/automation_pair_publication/run_tests.py
python3 tools/tests/automation_pair_publication/run_tests.py --sanitize
```

The harness compiles the production pair helper, its recovery source and the
production `save_def`/`load_def`/recovery seams from
`components/claw_capabilities/cap_scheduler/src/claw_automation_store.c`.
Only libc `open`/`rename`/`unlink`/`fsync`/`fwrite`/`readdir` are redirected
for fault injection. The host mutex is a recursive pthread mutex with the same
serialization contract as the firmware. Covered cases:

- publication lifecycle, zero-length instruction, create-from-absent, legacy
  fallback and oversized-member rejection;
- every backup/publish rename, every journal update and every cleanup unlink,
  with old-pair restoration or verified-new retention;
- forked restart before and after every rename, followed by the production
  boot recovery;
- handcrafted `STAGING`/`PREPARED`/`FIRST_BACKED_UP`/`FIRST_PUBLISHED`/
  `SECOND_BACKED_UP`/`COMMITTED` journal states;
- corrupt/foreign/mismatched pair directories fail closed with old bytes
  untouched;
- `readdir()` error in pair recovery, the legacy walker and whole-store init
  reports failure and leaves the transaction unresolved;
- boot pair recovery alongside an AUTO-02 `txn/<id>.json` journal: the old or
  verified-new pair is consistent and the transaction is left for the manager;
- an interrupted `FIRST_PUBLISHED` state loads as the old definition with the
  old instruction (never new definition + old instruction), and a verified
  published pair loads as the new revision with the new instruction;
- the legacy `instructions/<id>.txt` path loads at boot and migrates into the
  pair on the next definition save;
- concurrent pair publication and execution-style reads are serialized and
  always return matching definition revision and instruction;
- legacy `.new`/`.bak`/`.used` recovery and pair-directory skipping;
- `save_def` success, `NULL` instruction preservation, rename fault
  propagation, retained committed metadata and recovery.

## Residuals

- FATFS itself does not provide host-grade power-loss atomicity; this is the
  journaled best effort used by the rest of STO-01.
- Cooperating readers are serialized with publication by the store mutex.
  Non-cooperating writers (Lua storage, another firmware version or direct
  filesystem access) can still change one member outside the contract; the
  next boot recovery is the boundary for those writers.
- If cleanup fails after a verified commit, the retained transaction makes the
  next `save_def()` return `ESP_ERR_INVALID_STATE` until boot recovery (or an
  explicit recovery call) resolves it. This mirrors the shared helper contract.
- No full `idf.py build` was run for this change; the store file was
  syntax-checked on the host and the focused host suites above were run.
