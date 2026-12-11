# Long-term memory records / derived consistency

This document defines the long-term memory source-of-truth contract added on
top of the existing index/MEMORY.md paired publication. The host regression in
this directory (`test_compaction.c`, `run_tests.py`) verifies it.

## Source of truth and derived files

- `memory_records.jsonl` is the append log and the only source of truth for
  long-term memory items. A record is a single JSON object on one line. Repeated
  ids resolve last-wins; `deleted:true` tombstones remain in the log.
- `memory_index.json` is a derived summary/keyword catalog. Its root also stores
  `records_revision`.
- `MEMORY.md` is the derived human-readable rendering.
- The index and Markdown are replaced as one recoverable pair
  (`claw_utils_file_pair_publish` / `claw_memory_recover_pair_publication`).
- `memory_digest.log` is an auxiliary recall/compaction log, not item state.

Nothing in this contract rewrites or deletes raw records during reconciliation,
and no DATA/NVS migration is performed.

## `records_revision` schema

`memory_index.json` root:

```json
{
  "version": 3,
  "next_summary_id": 9,
  "last_compact_digest_size": 0,
  "summaries": [],
  "keyword_index": {},
  "records_revision": "fnv1a64:0123456789abcdef:1234"
}
```

- The value is `fnv1a64:<16 lowercase hex digits>:<decimal byte size>`.
- The hash is FNV-1a 64 over the exact append-log bytes. The byte size is part
  of both the hash input contract (encoded in the value) and the printed value,
  so a truncated/extended log cannot be accepted by matching a shared prefix.
- It is computed from the bytes that are actually retained:
  - store/forget: the append log is read back after the checked append;
  - reconciliation: the exact snapshot that was parsed and rebuilt;
  - compaction: the in-memory `records_text` handed to the atomic records
    rewrite (never a later re-serialization).
- An absent, empty or non-string `records_revision` is treated as stale and
  forces a rebuild. It is never treated as proof of agreement.
- The revision detects accidental divergence and torn/partial publication. It
  is not cryptographic and does not defend against a non-cooperating writer.

## Write ordering and failure states

### store / update / forget

1. The public write entry takes the existing recursive write lock and runs
   `claw_memory_ensure_records_consistent("write", false, NULL)`. This resolves
   any interrupted pair transaction and reconciles a stale derived pair before
   the mutation. If it fails, the write returns the error and nothing is
   appended.
2. A duplicate record (by normalized key or semantic match) early-returns only
   after step 1 proved the derived pair current. It cannot report success with
   stale index/MEMORY.md.
3. The new record is appended with a checked close.
4. The records file is re-read, the revision is computed, and the new index
   root receives it before the index/MEMORY.md pair is published.
5. `write_changes_since_compact`, the digest line and success are recorded only
   after the pair publication succeeded. If publication fails, the appended
   record stays (monotonic log), `claw_memory_get_health()` becomes DEGRADED,
   and the next write/boot reconciles before trusting the pair.
6. update is store-replacement followed by forget-tombstone; each publication
   carries the revision of the records retained at that point. Any failure
   returns an error and marks degraded when the records already advanced.

### compaction

1. Build every derived document first. The published index revision is computed
   from the exact compacted `records_text`.
2. Publish index/MEMORY.md, then atomically rewrite the records.
3. Verify the retained records size; clear `write_changes_since_compact` and
   append the digest only on the complete success path.
4. If the pair publication succeeded but the records rewrite failed, the index
   is newer than the retained (superset) records. The next boot/operation sees
   the revision mismatch and rebuilds the derived pair from those retained
   records. The next compaction can then converge normally.

### boot

After pair recovery, directory/file ensure and `initialized=1`:

1. Resolve any interrupted index/MEMORY.md transaction (ambiguous retained
   transactions still fail initialization closed, as before).
2. Read the records snapshot and compute its revision.
3. If the index revision differs (or is absent), rebuild index + MEMORY.md from
   the records. The rebuild:
   - preserves old summary labels, ids and `next_summary_id`;
   - preserves `last_compact_digest_size`, clamped to the current digest size;
   - recomputes `ref_count`/`keyword_index` from active records;
   - resolves labels through retained summary ids first, then record tags;
   - publishes the pair with the current revision;
   - never rewrites/deletes records.
4. A failed rebuild does not abort boot. The component stays initialized but
   `claw_memory_get_health()` reports DEGRADED with the retained error/detail,
   `claw_memory_is_ready()` returns false, and writes/reads fail explicitly.
   The next write or boot retries reconciliation and clears the state on
   success.

### Health API

```c
typedef enum {
    CLAW_MEMORY_HEALTH_OK = 0,
    CLAW_MEMORY_HEALTH_DEGRADED,
} claw_memory_health_state_t;

typedef struct {
    claw_memory_health_state_t state;
    esp_err_t last_error;
    uint32_t failure_count;
    char detail[CLAW_MEMORY_HEALTH_DETAIL_MAX];
} claw_memory_health_t;

esp_err_t claw_memory_get_health(claw_memory_health_t *out);
```

The API is an in-memory snapshot (no allocation, no I/O). DEGRADED means the
derived pair is not proven current with the append log; callers should surface
`last_error`/`detail` instead of assuming memory writes succeeded.

## Files changed by the contract

- `components/claw_modules/claw_memory/src/claw_memory_storage.c`: revision,
  snapshot/parser, reconciliation/rebuild, compaction revision and failure
  ordering.
- `components/claw_modules/claw_memory/src/claw_memory.c`: boot reconcile,
  write-entry consistency, revision publication, health API, degraded read
  gates.
- `components/claw_modules/claw_memory/src/claw_memory_internal.h`: schema and
  internal contracts.
- `components/claw_modules/claw_memory/include/claw_memory.h`: health API.
- `components/claw_modules/claw_memory/src/claw_memory_utils.c`: checked append
  close and full short-read detection.
- `components/claw_modules/claw_memory/src/claw_memory_lightweight.c` and
  `claw_memory_session.c`: degraded/readiness gates.
- This directory: host regression harness.

## Host tests

```bash
python3 tools/tests/memory_compaction/run_tests.py --sanitize
python3 tools/tests/memory_pair_publication/run_tests.py --sanitize
```

`run_tests.py` compiles the complete production
`claw_memory.c`/`claw_memory_storage.c`/`claw_memory_text_buffer.c`/
`claw_memory_utils.c`, the real cJSON, and the real single/pair file helpers.
Allocation and libc I/O entry points are redirected only as fault seams; the
FreeRTOS recursive mutex is replaced by a real pthread recursive mutex pool so
the concurrency case exercises the production write lock.

Covered boundaries:

- legacy/missing revision => boot rebuild from records;
- summary label/id/`next_summary_id` preservation while ref counts are
  recomputed; raw records byte-identical; a second boot does not rewrite;
- store append succeeds then pair publication fails => explicit error,
  degraded health, revision mismatch; duplicate store reconciles first and
  reports `changed=false`, no second record; reboot path likewise;
- forget tombstone append then pair failure is an explicit error and the next
  boot reconciles the tombstone; update's second (tombstone) pair failure after
  the replacement was published also reboots to the replacement state;
- repeated store/update/equivalent-update/forget/duplicate-forget; revision
  matches after every success and after explicit not-found;
- append is size-verified against the serialized line, so a partial append
  cannot be paired with a derived document that claims a complete record;
- compaction publishes the pair then records rewrite fails => index newer than
  records; boot reconciles from the retained old records; next compaction
  succeeds and clears counters;
- corrupt/partial append log => boot stays up but health DEGRADED, writes and
  list/recall fail, records untouched; repairing records lets the next write
  reconcile and recover;
- concurrent store, recall and compaction threads on the same memory root:
  all operations serialize on the recursive write lock, no errors, final
  revision matches records and all items survive;
- every successful compaction now also asserts the published revision equals
  the records revision, across the existing OOM and I/O fault sweeps;
- the existing pair-publication harness still covers stage/rename/journal
  failures and fail-closed recovery.

## Residuals

- Host tests do not prove FATFS power-loss or rename-durability semantics; they
  inject faults into the same publication/recovery code but run on a POSIX
  filesystem.
- No full `idf.py build`, on-device run, power interruption or resource
  measurement was performed for this change.
- The records revision is FNV-1a 64 + size, not a cryptographic integrity
  proof. A non-cooperating writer racing the same files is outside the
  cooperation boundary (write lock + deterministic transaction names).
- Reconciliation deliberately does not rewrite raw records or compact them. A
  repaired derived pair reflects the retained append-log duplicates/tombstones
  until the next successful compaction; repeated repair is idempotent for the
  same records bytes.
- If compaction had already published a new digest watermark before its records
  rewrite failed, reconciliation from the old records keeps the watermark but
  cannot replay recall deltas that were only in the failed compaction's
  in-memory state. Access counts remain those stored in the retained records.
- Summary labels/ids are preserved only when the old index is readable and the
  summary entries have a positive id and non-empty label. A lost/corrupt index
  falls back to tag-derived labels, so ids are newly assigned; this is a repair
  of derived data, not a records rewrite.
- A missing `MEMORY.md` with an otherwise matching index revision is recreated
  by the existing `ensure_file_with_default()` seed path rather than by a
  records-driven rebuild. The revision contract detects records-vs-derived
  divergence, not independently deleted derived files.
- An ambiguous retained pair transaction still fails initialization closed
  until an operator resolves it; the new boot reconciliation runs only after
  that recovery step.
