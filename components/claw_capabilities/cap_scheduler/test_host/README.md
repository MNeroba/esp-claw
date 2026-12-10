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
