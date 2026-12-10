# Automation host tests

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
