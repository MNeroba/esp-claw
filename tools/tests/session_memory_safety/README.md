# Session history allocation and error regressions

Run from the repository root with the cJSON version used by the firmware:

```bash
python3 tools/tests/session_memory_safety/run_tests.py \
  --cjson-dir application/edge_agent/managed_components/espressif__cjson/cJSON \
  --sanitize
```

The runner needs a native C11 compiler and Python 3. It extracts 39 named
production functions from `claw_memory_session.c` and `claw_memory_utils.c`,
includes the production `claw_memory_history_window.h` selector directly,
and uses the actual record declarations and constants. It compiles them
with the supplied real cJSON implementation. It does not duplicate the storage
or JSON algorithms. Only FreeRTOS locking, compaction metadata retrieval,
parent-directory setup and size-warning delivery are host boundaries.

All fixtures live in a new temporary directory. No real session, device,
DATA/NVS partition or persistent project resource is accessed. These host-only
files are outside component device-facing test/resource directories.

Coverage includes:

- Every allocation failure in full history loading, append opening, normalized
  append, physical compaction and context-notice assembly. Returned errors must
  retain byte-identical `.log`/`.idx` files and release tracked allocations.
- `stat`, `fstat`, open, read, seek and close failures before persistent mutation,
  invalid headers, partial/overlapping/reordered indices, missing file pairs
  and malformed JSON. Overlap/order fixtures still point to valid JSON records.
- New-pair exclusive creation, partial-creation rollback and an index appearing
  between the absence checks and `O_EXCL` creation. Existing files are preserved.
- Normal compaction keeps the same user/final records and latest completed
  tool turn. Its scratch allocation is bounded by the largest moved record,
  with no allocation inside the write loop.
- Compacted/omitted context notices preserve ordering, complete messages and
  Unicode. Prepending notices retains the original parsed message objects.
- Context selection uses the post-summary range, keeps complete tool turns and
  consecutive user messages together, rejects invalid legacy summary coverage,
  and enforces the final 48 KiB JSON ceiling, including exact-boundary cases.

The current native run covers 117 allocation-failure positions and 400
byte-identity assertions. ASan/UBSan are optional through `--sanitize`; the
runner retains their normal defaults. Hosts whose ptrace restrictions prevent
LeakSanitizer from starting may explicitly set `ASAN_OPTIONS=detect_leaks=0`.
Tracked allocation balance is still asserted in every case.

## Scope of the guarantee

The regression suite verifies that allocation, parse, validation and tested
pre-write I/O failures do not trigger destructive history reinitialization.
Physical compaction still rewrites files in place. Its moved records are read
once before mutation, then read again while being moved, so later disk errors
or power loss are **not** atomic or rollback-safe. Neither the tests nor this
change claim protection against those existing mid-write failures. The extra
preflight reads happen only during physical compaction; device latency and
filesystem behavior still require hardware validation.
