# Checkpoint window and summary coverage regressions

These native tests compile the current `claw_history_checkpoint.c` against a
test-only OpenSSL SHA-256 adapter and a `fread` probe. They exercise real
temporary files, the real index-entry layout and the production plan API; no
device or DATA partition is touched.

```bash
python3 tools/tests/history_checkpoint/run_tests.py
```

The runner needs Python 3, a native compiler and OpenSSL development headers.
On macOS, Homebrew's `openssl@3` is discovered with `brew --prefix`; set
`OPENSSL_PREFIX` to override discovery. AddressSanitizer and
UndefinedBehaviorSanitizer are always enabled. Set `ASAN_OPTIONS=detect_leaks=0`
on hosts without LeakSanitizer (the runner does this on macOS).

## MEM-01 coverage

The checkpoint now has a bounded verified window `[base, covered)`:

- `covered` is a complete-turn boundary and the cumulative summary still
  covers every record before it.
- `base` is normally 0, so the whole summarized prefix is verified exactly as
  before. When the window plus the next complete turn would exceed 512 KiB
  (`CLAW_CHECKPOINT_MAX_WINDOW_BYTES`), the plan rebases `base` forward at a
  complete-turn boundary, keeping at most half the ceiling verified, and the
  same request advances `covered`. Raw history and the cumulative summary are
  untouched.
- If a complete turn cannot fit one 24 KiB request (for example one oversized
  record), the plan returns `CLAW_CHECKPOINT_PLAN_BOUNDED`; the session call
  site logs an explicit bounded status and returns `ESP_ERR_INVALID_SIZE`
  without writing anything.
- CSM2 slots from earlier firmware are still readable (`base=0`). New writes
  use CSM3.
- `load` still verifies both alternating slots so a shared raw-history read
  failure stays fail-closed; the suite therefore measures two bounded windows
  per load.

Fixtures cover 122 turns below the ceiling, exactly 128 turns (512 KiB) at the
ceiling, 200 turns (1.56x the ceiling) with repeated advancement and rebasing,
an oversized turn with the explicit bounded outcome, a legacy CSM2 slot, a
CSM2 window above the ceiling (stale, not unreadable), a generation-style
data path (`<base>.g1`) with checkpoint slots still beside the stable base
name, and a simulated physical compaction that drops a leading turn and shifts
window offsets (the rebased checkpoint must be rejected, not applied to
changed history). The `fread` probe measures the actual bytes read, and the test prints
the ceiling/rebase read numbers. The earlier fault-injection coverage
(slot-local read/open errors, both slot orders, shared-history truncation,
torn/corrupt slots, changed history/index, clear) is retained.

These tests do not emulate FATFS, flash latency, FreeRTOS scheduling or the
LLM worker. Device timing and full firmware integration remain unverified.
