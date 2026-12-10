# Automation host tests

## AUTO-01/AUTO-02 acceptance, linkage and mutation policy

```bash
python3 run_automation_state_tests.py
```

The runner compiles the production pure-policy units
`src/claw_automation_acceptance.c` and `src/claw_automation_link.c` as-is.
Only the public definition type needs stubs for cJSON, FreeRTOS and esp_err;
no ESP-IDF, board or DATA directory is required. AddressSanitizer,
UndefinedBehaviorSanitizer and warnings-as-errors are enabled.

AUTO-01 acceptance contract exercised:

- a failed acceptance-record write produces `none`: the occurrence is not
  published and the run counter is not advanced;
- an owned occurrence becomes `published` only on a successful router
  handoff; explicit rejection/timeout is terminal `rejected`; an ambiguous
  attempt is `uncertain`;
- manager dispatch success means `dispatched` (durable queued execution), not
  executed/delivered; a failed manager queue is `rejected`;
- boot reconciliation rewrites owned/published occurrences to `uncertain` and
  never replays them; a one-shot is not reported `completed` in that state;
- the same schedule id + planned occurrence time is deduplicated while owned,
  published, dispatched or uncertain;
- occurrence event ids are deterministic per schedule+time and collision-free
  across schedules in the same tick.

AUTO-02 linkage and mutation contract exercised:

- classification distinguishes ok, missing, orphan, schedule mismatch,
  revision mismatch, paused runtime mismatch, legacy/unproven and unreadable;
- dispatch fails closed for every mismatch/orphan/unreadable state, keeps
  legacy-unproven automations working until the startup scan links them, and
  rejects a duplicate automation;
- create/update/enable/disable/pause/resume use journal -> definition ->
  scheduler sync/verify -> commit, and restore the previous definition and
  instruction when the scheduler rejects or times out;
- a rollback failure retains the journal and reports it (never silently
  guessed); a commit failure after a verified sync is an explicit recoverable
  pending transaction;
- delete removes the scheduler entry first, keeps the definition when that
  removal fails, and never reports success for a partial delete.

## CORE-02 retry and outcome policy

```bash
python3 run_automation_retry_tests.py
```

The runner compiles the production pure-policy unit
`src/claw_automation_retry.c` with the table-driven host test; no ESP-IDF,
FreeRTOS or Agent Core headers are required. AddressSanitizer,
UndefinedBehaviorSanitizer and warnings-as-errors are enabled.

The mock core response carries only `tool_calls_dispatched`,
`tool_effects_uncertain` and `context_persisted`, plus a
`response_received` flag. Production fills those facts verbatim from
`claw_core_response_t` in `claw_automation.c`; an attempt without a confirmed
response is unknown and fails closed.

Covered policy:

- automatic retry is allowed only for an Agent task with a confirmed response,
  zero capability dispatch attempts, no uncertain effects, remaining retry
  count, a transient classification and no cancellation;
- any dispatch, any uncertainty or no confirmed response denies retry;
- retry count and cancellation precedence are deterministic and tested;
- outcome classification distinguishes unknown, pre-dispatch, confirmed
  effects, unsaved effects and uncertain effects;
- only pre-dispatch and confirmed-effects outcomes may be stored/delivered as a
  clean success; unsaved dispatched effects are downgraded explicitly.

## AUTO-05 delivery journal policy

```bash
python3 run_automation_delivery_tests.py
```

The runner compiles the production pure-policy unit
`src/claw_automation_delivery.c` with the table-driven host test; no ESP-IDF,
FreeRTOS, cJSON or transport headers are required. AddressSanitizer,
UndefinedBehaviorSanitizer and warnings-as-errors are enabled.

Covered policy:

- explicit rejection settles as terminal `failed`, ambiguity settles as
  `unknown`, and a skipped/unavailable transport settles as `skipped` or
  `not_sent`;
- a send is allowed only when the delivery plan is `SEND` and the `sending`
  provenance marker was persisted first; otherwise the transport is not called;
- a successful send followed by a failed terminal journal write leaves
  `sending` on disk, which boot reconciliation rewrites to `unknown` and never
  resends;
- boot reconciliation rewrites `pending` to `not_sent` only when provenance
  explicitly proves that no send started; legacy `pending` and all `sending`
  records become `unknown`;
- the comparison baseline advances only for confirmed (`delivered`/`stored`) or
  intentionally skipped notifications; rejected, unknown and not-sent
  notifications keep the previous baseline;
- persisted state names round-trip, and legacy `unavailable` parses as
  `not_sent`.

## AUTO-05 explicit user delivery retry

```bash
python3 run_automation_delivery_retry_tests.py
```

The runner compiles the production pure units
`src/claw_automation_delivery_retry.c` and `src/claw_automation_delivery.c`
with the table-driven host test; storage and transport are scripted adapters.
No ESP-IDF, FreeRTOS, cJSON, Agent Core or real DATA directory is required.
AddressSanitizer, UndefinedBehaviorSanitizer and warnings-as-errors are enabled.

Covered contract:

- only an authenticated admin/owner request with explicit confirmation can
  start a retry;
- only a terminal execution with delivery `not_sent` plus explicit pre-send
  provenance or `failed` plus explicit attempted provenance is eligible;
  `unknown`, `sending`, `delivered`, `stored`, `skipped`, `pending` and legacy
  records without an explicit provenance field are refused;
- the new `sending` provenance is written before the transport call; a failed
  provenance write never calls the transport;
- one confirmed retry per terminal execution; a duplicate request is `expired`
  as `attempt_limit`, and a newer terminal execution is `expired` as
  `superseded`;
- missing execution, missing stored text/channel/destination, unavailable
  transport and an inconsistent `notified` marker are refused before send;
- accepted/rejected/ambiguous/unattempted transport outcomes settle as
  `delivered`/`failed`/`unknown`/`not_sent` and are reported as
  accepted/refused/unknown (expired is only for no-send denials);
- the retry reuses the loaded stored record; no Agent/execution callback exists
  in the adapter surface and the execution state/result is not advanced.
