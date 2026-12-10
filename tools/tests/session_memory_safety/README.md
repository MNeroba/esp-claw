# Session history allocation and error regressions

Run from the repository root with the cJSON version used by the firmware:

```bash
python3 tools/tests/session_memory_safety/run_tests.py \
  --cjson-dir application/edge_agent/managed_components/espressif__cjson/cJSON \
  --sanitize
```

The runner needs a native C11 compiler and Python 3. It extracts 61 named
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

- Every allocation failure in full history loading, append opening, normalized
  append, generation staging and context-notice assembly. Returned errors must
  retain the active pair byte-identically and release tracked allocations.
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

The current native run covers 145 allocation-failure positions and 460
byte-identity assertions. ASan/UBSan are optional through `--sanitize`; the
runner retains their normal defaults. Hosts whose ptrace restrictions prevent
LeakSanitizer from starting may explicitly set `ASAN_OPTIONS=detect_leaks=0`.
Tracked allocation balance is still asserted in every case.

## Scope of the guarantee

The regression suite verifies that compaction publishes a coherent marked
generation under the tested host failure windows and that allocation, parse,
validation and pre-publication I/O failures do not destroy the active pair.
The remaining limits are explicit:

- Host `rename`/`fsync` semantics are not a FATFS power-loss proof. A real
  power cut can still lose the newly published marker while the previous
  generation files were already removed; readers then fail closed with the
  surviving artifacts rather than rebuilding empty history.
- The append path still writes data and then the index entry. A partial append
  can leave unindexed tail bytes (preserved by compaction) or a partial index
  entry, which the existing validator fails closed. Append itself is not
  transactional.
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
