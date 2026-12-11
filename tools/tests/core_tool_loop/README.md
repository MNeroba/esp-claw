# CORE-01 / CORE-02 claw_core tool-loop cancellation and outcome regression

Focused native regression for the cancellation gate, truthful outcome
accounting and replay-denying retry eligibility of the `claw_core` tool-call
loop.

## Run

```bash
python3 tools/tests/core_tool_loop/run_tests.py --sanitize
CC=gcc python3 tools/tests/core_tool_loop/run_tests.py --sanitize
```

The runner:

1. extracts the production tool-round orchestration, cancellation message,
   outcome publication, tool-result builder, persistence callbacks, cancellation
   gate and bounded mailbox functions from `claw_core_agent_loop.c`,
   `claw_core_context.c`, `claw_core_context_persist.c`, `claw_core_utils.c`,
   `claw_core_control.c` and `claw_core_messages.c` (including the run-inbox
   queue helper);
2. compiles them against an exact copy of the production
   `claw_core_internal.h` state layout, the repository's bundled cJSON and the
   production `claw_automation_retry.c` predicate;
3. supplies only the capability, context-persistence and log/LLM boundaries,
   plus a pthread-backed subset of the FreeRTOS semaphore/event-group API with a
   real monotonic millisecond tick;
4. remaps `malloc/calloc/realloc/free` inside the generated translation units to
   a tracked allocator, so a scenario passes only when the live
   production-owned allocation count returns to zero;
5. runs `clang -fsyntax-only` over `claw_core_agent_loop.c` and
   `claw_core_control.c` against the same stub tree. This is a header/field/API
   drift check, not an ESP-IDF build.

No ESP-IDF, board, LLM endpoint or network is required. No full `idf.py build`
is performed by this suite.

## Contracts covered

- **Cancellation gates every dispatch.** Cancellation is checked before each
  capability call in a round, including after the LLM response and between
  tools. A cancel armed before tool 1 dispatches nothing; a cancel that arrives
  while tool 1 runs prevents tool 2 from starting. A message appended to the
  run inbox is a separate signal: queued while a tool runs it does not set the
  cancel flag or gate the round, and the LLM-phase inbox abort is consumed as a
  run-inbox abort rather than a cancellation.
- **A dispatched effect is never reported as "nothing ran".** A failed round
  rolls its assistant/tool messages back, but the response keeps
  `tool_calls_dispatched > 0`; if any dispatched call lacks a complete persisted
  result, `tool_effects_uncertain` is set. A cancelled run's error text names the
  dispatched count and says whether the effects are uncertain or the results
  were recorded.
- **Evidence survives the failure path.** The tool summary and the promoted
  cancellation message are what the loop writes into the failure trace, so the
  persisted session note retains the dispatched tool names and count.
- **Retry is fail-closed after a dispatch.** The response is adapted into the
  production `claw_automation_retry_decide`; any dispatched call or uncertain
  effect is denied. A proven pre-dispatch failure remains retryable (and is
  still denied when the run was cancelled).
- **Persistence failures lower the outcome.** A failed tool-round persistence
  callback sets `rounds_persisted = false` and `tool_effects_uncertain = true`,
  so `context_persisted` is never true for an incomplete history.
- **The gate is re-evaluated across rounds.** After one persisted round, a
  cancellation arriving before the next round starts stops that round with zero
  additional dispatch while retaining the earlier two dispatches and their
  truthful `effects_uncertain = false` outcome.
- **Completion and bounded delivery.** A run with several successful tool
  rounds finishes with `status=OK`, the accumulated dispatch count and
  `context_persisted=true`; a cancel armed afterwards does not rewrite the
  completed answer. The completed response is then stored in and received from
  the real bounded mailbox by request id, while an absent id returns
  `ESP_ERR_TIMEOUT` inside the requested deadline.

## Scenarios

- cancel between the LLM response and tool 1: 0 capabilities dispatched, no
  uncertainty, assistant tool call rolled back, bounded pre-dispatch retry still
  allowed;
- cancel while tool 1 runs in a two-tool round: only `alpha` runs, `beta` never
  runs, `tool_calls_dispatched == 1`, `tool_effects_uncertain == true`, response
  status is `ERROR` with no text, and retry is denied both for cancellation and
  for the dispatch;
- capability succeeds but its output is lost: one dispatch, two-tool round
  stops after the first call, outcome is uncertain and the retry predicate
  denies the replay; a caller that honours the predicate performs no second
  dispatch;
- tool-round persistence failure after a successful effect: dispatch stays
  visible, `rounds_persisted` is false, `context_persisted` is false and the
  attempt cannot be a clean success;
- two-tool round completes and persists, then cancellation arrives between
  rounds: the second round dispatches nothing, the earlier two dispatches stay
  recorded (`effects_uncertain == false`) and the error text says their results
  were recorded;
- multi-round run completes with a final plain-text answer after three
  dispatched capabilities; the completed response survives a later cancel and
  is delivered through the real mailbox within the bounded deadline;
- a run-inbox message appended during tool processing is queued without gating
  the two tool dispatches, and an inbox abort during the LLM phase is consumed
  separately from a cancellation;
- invalid arguments are rejected by the tool-round helper before any dispatch.

## Residual risks / boundaries

- **Blocked capability:** a synchronous capability cannot be interrupted. The
  gate is checked before the next dispatch, so cancellation while tool 1 runs is
  observed only when tool 1 returns. The host mock arms the real gate from
  inside the first capability to model that deterministically.
- **Loop wiring:** the test drives the extracted `claw_core_tool_round_run`,
  `set_cancel_outcome_message` and `apply_tool_round_outcome` helpers, not the
  full `claw_core_agent_loop_task`. The loop itself is syntax-checked and
  `test_apps/core_interrupt_test` still covers the real task on target. The
  one-line call sites are reviewed but not executed here.
- **LLM cancellation:** the real LLM transport observes the same
  `inflight_abort` flag before sending and during I/O; that path is covered by
  the endpoint host suites and the on-target interrupt test, not by this
  fixture.
- **Deadline scope:** the bounded deadline exercised here is the response
  mailbox deadline for a completed multi-round run. The per-LLM-call timeout,
  capability duration and `max_tool_iterations` bound remain target/automation
  concerns and were not measured on device.
- **Persistence storage:** the callback is a recording double. The real
  session-memory record-by-record persistence and a possible dangling
  assistant-tool record are CORE-03/storage concerns.
- **Platform coverage:** host pthread/ASan/UBSan only; no FreeRTOS scheduler,
  device watchdog, flash, PSRAM or real LLM timing was exercised.
