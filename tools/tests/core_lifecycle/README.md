# CORE-06 / CORE-07 claw_core lifecycle regression

Focused native regression for the `claw_core` stop/destroy ownership contract:
handle retention after a timed-out stop, no second worker for a stopped
handle, all-or-nothing teardown against active readers, and exactly-once
release of every request/response/pending/inbox allocation.

## Run

```bash
python3 tools/tests/core_lifecycle/run_tests.py --sanitize
CC=gcc python3 tools/tests/core_lifecycle/run_tests.py --sanitize
```

The runner:

1. extracts the production stop/destroy/create/ingress/response ownership
   functions from `claw_core.c`, `claw_core_messages.c`, `claw_core_control.c`
   and the two LLM-config ownership helpers in `claw_core_llm.c`;
2. compiles them against an exact copy of the production
   `claw_core_internal.h` state layout and the repository's bundled cJSON;
3. supplies only the FreeRTOS synchronization boundary (pthreads, deep-copying
   queues, monotonic millisecond ticks), the attachment pin release, the LLM
   runtime teardown and a contract-faithful worker mock;
4. remaps `malloc/calloc/realloc/strdup/free` inside the generated translation
   units to a tracked allocator: a scenario passes only when the live
   production-owned allocation count returns to zero, and a second free aborts
   with a precise message. The mock kernel objects (queue, semaphore, event
   group, task) are counted as well, so `host_sync_live_count() == 0` proves a
   confirmed destroy released every kernel object;
5. runs `clang -fsyntax-only` over copies of `claw_core.c`,
   `claw_core_messages.c` and `claw_core_control.c` and over the unchanged
   `claw_core_agent_loop.c` against the same stub trees. This is a
   header/field/API drift check, not an ESP-IDF build.

No ESP-IDF, board, LLM endpoint or network is required. No full `idf.py build`
is performed by this suite.

## Covered behavior

Production fixes exercised by the suite:

- **Start after stop is rejected.** A worker created after `stop_requested`
  would exit immediately; if it won the race against `start` publishing
  `started = true`, the handle would report started with no task and every
  later `stop`/`destroy` would time out, leaking it. `claw_core_start` now
  returns `ESP_ERR_INVALID_STATE` once a stop has been requested, so a stopped
  handle is terminal and `start` can never spawn a second worker.
- **Teardown sweeps residual pending-run nodes.** Queued requests own their
  pending node and unlink it in `claw_core_free_request_item`; after the request
  queue drain the list must be empty. `claw_core_free_runtime` now frees any
  residual node under `inflight_lock` so the list is released exactly once even
  after a partial or interrupted ingress.
- **Shutdown wake-up cannot be swallowed.** Teardown sets `stop_requested` and
  then signals the response-ready bit without holding `response_lock`. A
  receiver that cleared that bit after the signal used to block forever, keep
  `response_waiters` non-zero and make every subsequent destroy defer and time
  out. The receive loop now re-checks the stop state right after the clear.
- `started` is volatile (written by the worker, polled by `stop`/`start`).

Scenarios:

- create failure injected at every allocation position (including mock
  queue/semaphore/event-group/task creation): partial init dismantles itself
  with no tracked or kernel allocation left;
- an owned LLM runtime is deinitialized exactly once; context-provider names
  survive allocation failure and are freed by destroy;
- 40x repeated create/destroy and create/start/destroy cycles leak nothing;
  repeated stops are idempotent;
- a pending node whose owning request item was lost is still freed by the
  teardown sweep;
- mock stop timeout (worker gated before its loop): the handle, its queues and
  all owned allocations are retained, `start` does not spawn a replacement, and
  the retried destroy succeeds only after the worker confirms termination;
- mock destroy timeout with a worker owning a dequeued request: nothing is
  freed, the pending list still has both entries, image pins are still held,
  and after the worker leaves the retried destroy drains the queued image
  request (both pins released, exactly once) and the response mail box;
- a message appended to the running run inbox stays owned until the confirmed
  destroy frees it;
- a rejected enqueue into a full request queue (including a full queue that
  also rejects the stop wake item) releases the cloned strings and the pending
  node immediately, and the eventual destroy drains the queued image request;
- a reader blocked inside the receive path makes destroy fail all-or-nothing
  (handle and all owned state retained) and returns `ESP_ERR_INVALID_STATE`
  after quiescence instead of hanging; the retried destroy succeeds;
- a reader waiting indefinitely on its private mailbox notification bit is
  woken by teardown (`response_waiter_bits` is signalled as well as the shared
  teardown bit), so destroy completes immediately instead of deferring until
  the receive deadline;
- a second, independent handle can complete and be destroyed while another
  handle's stop is unconfirmed; no second worker is created for the wedged
  handle.

## Residual risks / boundaries

- **Worker body:** the agent loop itself is not executed here. The mock
  implements only the ownership contract `claw_core_stop`/`destroy` rely on
  (request item, pending node and pins owned until completion, then
  `started = false` + self-delete). `claw_core_agent_loop.c` is syntax-checked,
  and the full interrupt test app (`test_apps/core_interrupt_test`) still covers
  the real loop on target.
- **Manager policy:** "no replacement core until the old core is confirmed
  stopped" is enforced by `claw_agent_mgr` (`closing`/`stop_failed` gate), not
  by `claw_core_create`; independent handles remain independent by design.
  This suite verifies the core-level invariants only.
- **Reader registration race:** `claw_core_response_receive_for` increments
  `response_waiters` after an unlocked `started` check. Destroy assumes no new
  reader may enter concurrently (documented in `claw_core_destroy`). The suite
  covers a reader that is already inside the receive path, not this entry race.
- **Ingress during destroy:** new submissions while destroy runs are outside
  the contract; the suite quiesces ingress first.
- **Attachment pins:** the pin release helper is a recording double here; the
  real pin refcount/identity contract is covered by
  `tools/tests/attachment_pins`.
- **Platform coverage:** host pthread/ASan/UBSan only; no FreeRTOS scheduler,
  device watchdog, flash, PSRAM or real LLM timing was exercised and no board
  heap/task counters were measured.
