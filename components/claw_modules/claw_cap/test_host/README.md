# Capability policy host tests

```bash
python3 run_cap_policy_tests.py
python3 run_cap_provenance_tests.py
```

`run_cap_policy_tests.py` compiles the production pure-policy unit
`src/claw_cap_policy.c` with its table-driven host test; no ESP-IDF, FreeRTOS,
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
  the existing trusted behavior.

`run_cap_provenance_tests.py` compiles `src/claw_cap_provenance.c` together with
the same policy table and covers the AUTO-03 delegated-Lua provenance model:

- caller capture maps SYSTEM (outside the autonomous channel), console, Agent,
  sub-agent, event-router dispatch and external MCP launches to distinct
  origins; a SYSTEM caller on the `automation` channel is downgraded to an Agent
  caller, and `claw_event_router` dispatches are always degraded to delegated
  router authority because rule authorship is not tracked;
- Agent/sub-agent/external provenance allows only read-only IDs and denies
  direct automation confirmation/creation, file mutation, scheduler admin,
  memory mutation, messaging/HTTP and nested Lua execution;
- trusted system/console provenance preserves those effectful calls explicitly;
- only an Agent/sub-agent launch may be upgraded by an explicit firmware-owned
  trusted-script marker; router, autonomous and external launches never
  upgrade, and an already-trusted or missing provenance is not an upgrade path;
- missing, zeroed, corrupted, truncated or internally inconsistent provenance
  (including a trusted token that claims the autonomous channel) denies every
  call;
- the asynchronous job handoff copies the bounded token, fails closed when the
  copy source is missing, and preserves trusted async launches;
- script-supplied `chat_id`/`source_cap` are accepted only as routing or
  attribution fallbacks; `channel`/`session_id` always come from the captured
  provenance, and over-long values are truncated to the bounded record.

The definition load/parse mapping from `claw_automation_store_load_def_checked`
to `claw_cap_definition_state_t` lives in the ESP-IDF adapter
(`claw_automation.c`) and is exercised on device, not by this host runner. The
Lua job lifecycle and Lua-module bridge are syntax-checked against the
ESP-IDF toolchain; they require a device or the ESP-IDF build for end-to-end
execution.
