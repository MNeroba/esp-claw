# Session history allocation and error regressions

Run from the repository root with the cJSON version used by the firmware:

```bash
python3 tools/tests/session_memory_safety/run_tests.py \
  --cjson-dir application/edge_agent/managed_components/espressif__cjson/cJSON \
  --sanitize
```

The runner needs a native C11 compiler and Python 3. It extracts 96 named
production functions from `claw_memory_session.c`, `claw_memory_session_gen.c`
and `claw_memory_utils.c`, includes the production `claw_memory_history_window.h`
and `claw_memory_session_gen.h` declarations directly, and uses the actual
record declarations and constants. It compiles them with the supplied real cJSON
implementation. It does not duplicate the storage or JSON algorithms. Only
FreeRTOS locking, compaction metadata retrieval, parent-directory setup,
commit-marker ordering and size-warning delivery are host boundaries. The
runner writes a host `esp_err.h` shim matching the firmware error codes.

All fixtures live in a new temporary directory. No real session, device,
DATA/NVS partition or persistent project resource is accessed. These host-only
files are outside component device-facing test/resource directories.

Coverage includes:

- Every allocation failure in full history loading, append opening, batch
  preparation, normalized append, generation staging and context-notice
  assembly. Returned errors must retain the active pair byte-identically and
  release tracked allocations.
- Every append with two or more records is one journaled transaction under
  `history_lock`, whatever its record types: all data records are
  flushed/synced before one index-entry write, the journal is removed only
  after both sides commit, and a failed append truncates both files back to the
  captured committed sizes. The suite injects failure at every
  `stat`/`fstat`/open/read/seek/tell/write/putc/flush/sync/truncate/rename/
  unlink/close position of a complete two-record tool round and of a text-only
  user+final batch. It asserts that a failure never exposes a partial batch,
  that a rollback leaves the pair byte-identical, and that the next writer
  reconciles any surviving journal and commits the batch once. It also drives
  the real `persist_context_unlocked` callback over the same windows for both
  batch shapes.
- Single-record appends keep the journal-free fast path; the suite asserts that
  one record (user or assistant final) never publishes a journal marker even
  when the caller supplies the journal path.
- The durable marker carries a batch kind: a canonical assistant-tool/result
  alternation must keep its strict shape after a crash, while any other batch
  is adopted only when its whole pending tail is present and re-validates. A
  version 1 marker (which predates the kind field and always described a tool
  round) is still read, adopted and rolled back correctly.
- Interrupted-append recovery: a partial append is rolled back from the
  journal, a fully durable append whose marker removal was interrupted is
  adopted, a rollback truncation failure fails closed with the journal
  retained, and an unreadable or mismatched journal blocks appends without
  hiding prior history.
- Crash-window visibility: constructed states at every boundary (journal only,
  journal plus data, journal plus data plus a partial index tail, journal plus
  the complete pending tail) are loaded through both public readers. A reader
  never exposes a partially appended batch: it exposes the committed prefix
  until the whole pending tail is provably durable, exactly as the next writer
  would adopt it. A retained journal is adopted without duplicating its
  records.
- Load-time quarantine for legacy record-by-record histories: a dangling
  assistant tool call, a partially answered multi-call round and an orphan tool
  result are never exposed to context providers or history export. Quarantine is
  read-only and preserves all other records' order and raw bytes; compaction
  still carries the raw records forward and the same filter applies on load.
- A torn trailing index entry stays readable (complete entries are exposed) and
  is truncated before the next append writes on an entry boundary.
- Round journals are removed with their legacy pair or `.gN` generation and
  count as unmarked artifacts, so a journal without its pair cannot cause an
  empty session to be recreated.
- `stat`, `fstat`, open, read, seek and close failures before staging mutation,
  invalid headers, partial/overlapping/reordered indices, missing file pairs
  and malformed JSON. Overlap/order fixtures still point to valid JSON records.
- New-pair exclusive creation, partial-creation rollback and an index appearing
  between the absence checks and `O_EXCL` creation. Existing files are preserved.
- Normal compaction keeps the same user/final records and latest completed
  tool turn. Its scratch allocation is bounded by the largest kept record and
  the unindexed-tail copy chunk, with no allocation inside the write loop.
- Compaction stages the complete generation under unpublished `.gN` names,
  flushes/syncs/closes it, re-reads and checksums the data bytes, re-parses the
  index, and only then publishes and re-verifies a commit marker in the slot
  that does not hold the active marker. The legacy or previous generation is
  deleted only after that verification. The active pair is never written in
  place.
- Appends after compaction resolve and write the marked generation. A second
  compaction increments the generation and removes the superseded one.
- Unindexed tail bytes are copied verbatim and never given fabricated index
  entries. A generation whose data/idx is missing, truncated below the committed
  marker size, or carries an unreadable marker fails closed instead of falling
  back to legacy or recreating empty history.
- I/O interruption is injected at every call made by a successful compaction;
  after each injection the selected pair must still resolve and parse. This is
  a host failure-window test, not a power-loss or FATFS durability proof.
- Compacted/omitted context notices preserve ordering, complete messages and
  Unicode. Prepending notices retains the original parsed message objects.
- Context selection uses the post-summary range, keeps complete tool turns and
  consecutive user messages together, rejects invalid legacy summary coverage,
  and enforces the final 48 KiB JSON ceiling, including exact-boundary cases.

The current native run covers the historical allocation/I/O windows plus 41
tool-round and 41 text-batch transaction windows, 62 tool-round and 42
text-batch real-persist-callback windows, and 717 byte-identity assertions.
ASan/UBSan are optional through `--sanitize`; the runner retains their normal
defaults. Hosts whose ptrace restrictions prevent LeakSanitizer from starting
may explicitly set `ASAN_OPTIONS=detect_leaks=0`. Tracked allocation balance is
still asserted in every case.

## Scope of the guarantee

The regression suite verifies that compaction publishes a coherent marked
generation under the tested host failure windows and that allocation, parse,
validation and pre-publication I/O failures do not destroy the active pair.
The remaining limits are explicit:

- Host `rename`/`fsync` semantics are not a FATFS power-loss proof. A real
  power cut can still lose the newly published marker while the previous
  generation files were already removed; readers then fail closed with the
  surviving artifacts rather than rebuilding empty history.
- Every append with two or more records is journaled, so a partly written user,
  final or tool batch is never visible: readers expose only the committed
  prefix until the complete pending tail is durable. A single-record append is
  still unjournaled by design; a crash can only leave unindexed tail bytes
  (preserved by compaction) or a torn final index entry (ignored by readers and
  repaired by the next append), never a partial record that a reader exposes.
- A journal whose content is invalid or incomplete (for example a zero-length
  marker) is not authoritative: readers keep exposing all complete index
  entries, so a corrupt marker does not hide prior history, while appends fail
  closed until recovery or deletion. A journal that cannot be read at all due
  to an I/O or allocation failure fails the read closed rather than guessing
  the visible prefix.
- The journal is published with a staged file plus rename. Host `rename`/`fsync`
  success is not a FATFS power-loss proof: a real power cut between the data
  sync and the index sync can still leave a torn index tail, which is exactly
  the recoverable case the journal visibility rule and the append repair path
  cover. If a storage backend loses the journal marker while keeping part of a
  later index write, readers cannot distinguish that state from committed
  history; FATFS power-loss behavior is not proven by these host tests.
- The journal layout is versioned: version 2 adds the batch kind, and version 1
  markers are still read as tool rounds. Firmware that only understands version
  1 treats a version 2 marker as invalid, fails appends closed and keeps
  readers on the complete index entries; it does not expose a partial batch,
  but the session needs the newer firmware or deletion to append again.
- The single-record `session_history_append_indexed_record` helper used by test
  fixtures is not journaled; its callers write one record, which is the
  intentional fast path.
- Generation artifacts are enumerated only from the two marker slots and the
  next generation number. Corrupt markers are not used to select files, and
  session deletion cannot enumerate arbitrary orphaned generation numbers.
- Downgrading to firmware without generation support does not read `.gN` files;
  the data remains on disk but is not visible to the older reader.
- Summary checkpoints remain keyed to the logical path and their record hash
  becomes stale after records move, so a summary is not reused after
  compaction. This is unchanged from the previous in-place behavior.
- Device latency, flash wear/space amplification and actual FATFS failure and
  power-loss behavior still require target validation.
