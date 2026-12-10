# Capability policy host tests

```bash
python3 run_cap_policy_tests.py
```

The runner compiles the production pure-policy unit
`src/claw_cap_policy.c` with the table-driven host test; no ESP-IDF, FreeRTOS,
cJSON or capability-registry headers are required. AddressSanitizer,
UndefinedBehaviorSanitizer and warnings-as-errors are enabled.

Covered policy:

- the immutable table classifies every registered capability ID exactly once
  and never falls back to prefix matching;
- autonomous runs allow only the default read-only set or exact entries from a
  fully validated exclusive `tools` list;
- file mutation, scheduler administration, memory mutation, automation
  creation/confirmation/control and other effects are denied, including when an
  explicit tool list names them;
- unknown IDs, empty list entries, a wrong/NULL registry group, an unknown
  automation identity and a missing/malformed definition fail closed instead of
  falling back to the default allowlist;
- non-autonomous (owner/admin/Web/console/event-router/legacy) callers retain
  the existing trusted behavior;
- the Lua capability bridge denies automation-control, file-mutation and
  unknown IDs while keeping the bundled trusted scheduler/message paths
  available.

The definition load/parse mapping from `claw_automation_store_load_def_checked`
to `claw_cap_definition_state_t` lives in the ESP-IDF adapter
(`claw_automation.c`) and is exercised on device, not by this host runner.
