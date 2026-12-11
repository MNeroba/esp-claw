# CORE-04 response dispatch host regression

Focused native regression for the bounded response mail box in
`claw_core_response_push` / `claw_core_response_receive_for`.

## Run

```bash
python3 tools/tests/core_response_dispatch/run_tests.py --sanitize
```

The runner:

1. extracts the production function bodies from
   `components/claw_modules/claw_core/src/claw_core_messages.c`;
2. compiles them against an exact copy of the production
   `claw_core_internal.h` state layout;
3. supplies only the FreeRTOS synchronization boundary, implemented with
   pthreads and a monotonic millisecond tick;
4. runs the scenarios below under ASan/UBSan (LeakSanitizer is also requested
   on hosts that support it);
5. runs `clang -fsyntax-only` over copies of `claw_core_messages.c` and
   `claw_core.c` with the same stubs. This is a header/field/API drift check,
   not an ESP-IDF build.

## Covered behavior

- zero-time poll returns an already-stored response and does not consume an
  unrelated one;
- a finite-timeout receiver completes while another receiver waits
  indefinitely, with the remaining deadline covering lock acquisition;
- an indefinite receiver does not hold `response_lock` while blocked;
- concurrent receivers receive their own request ids when responses arrive in
  reverse order; each receiver owns a private event-group notification bit, so
  clearing a wake-up cannot consume another receiver's notification (the single
  shared bit used to lose wake-ups: a receiver that scanned an unrelated entry
  cleared the bit and a second receiver re-blocked until its deadline);
- the reverse-order burst is repeated so the multi-waiter race is exercised on
  every run, not only when the scheduler interleaves it;
- a receiver that cannot reserve a private bit because the mail-box lock is
  busy falls back to the shared bit and still receives its response within the
  caller's deadline (bounded re-scan interval);
- an absent id times out without disturbing routed responses;
- pending-list allocation failure is eliminated: unrelated responses remain in
  the bounded store;
- a saturated store makes push fail explicitly within a bounded wait, keeps
  existing entries intact, and leaves ownership with the caller;
- FIFO order is preserved across request-id and match-any removal, including
  removal from the middle;
- timeout does not consume unrelated entries.

## Residual risks / boundaries

- **Reader lifetime:** `claw_core_destroy` assumes no new reader enters while
  it runs; it signals every registered waiter bit and waits for the registered
  readers to leave before deleting the event group. A reader that starts
  concurrently with destroy is outside the documented lifecycle contract
  (CORE-06/CORE-07 own the coordinated teardown contract). The store itself is
  fully freed without a teardown allocation.
- **Waiter slots:** 23 private notification bits are available (event groups
  expose 24 usable bits and bit 0 is the shared/teardown signal). A 24th
  concurrent receiver falls back to the shared bit with the bounded poll; the
  deadline and delivery contract are unchanged.
- **Saturation:** with bounded memory, a full store and no consumer cannot
  retain another response. Push returns `ESP_ERR_TIMEOUT` after
  `CLAW_CORE_RESPONSE_PUSH_TIMEOUT_MS`; the worker logs and frees its item.
  This is explicit, not silent, but the response is not delivered.
- **No dispatcher:** wake-ups are broadcast on one event-group bit and every
  receiver re-scans by request id. Concurrent receiver count is expected to be
  small (scheduler automation and CLI in production), so this bounded scan is
  preferred over a new permanent dispatcher task or per-request task
  notifications that could conflict with other notification users.
- `response_queue_len` now bounds the mail box rather than a FreeRTOS queue;
  the public configuration field and response ownership are unchanged.
