# LLM buffer and JSON ownership regressions

Run from the repository root with a host C compiler and cJSON sources:

```bash
python3 tools/tests/llm_memory_lifetime/run_tests.py \
  --cjson-dir application/edge_agent/managed_components/espressif__cjson/cJSON --sanitize
```

The runner preserves normal sanitizer defaults. If the executor cannot run
LeakSanitizer under ptrace, explicitly set `ASAN_OPTIONS=detect_leaks=0` for that
command; AddressSanitizer and UndefinedBehaviorSanitizer remain enabled.

The transport test includes the real production C file and extends the existing
endpoint harness. It checks successful and failed shrinking, the 4 KiB savings
threshold, preservation of explicit PSRAM capabilities, exact response limits,
payload bytes and handoff through the actual HTTP transport. The existing
endpoint/backends checks also run: credential refresh, redirects, cancellation,
deadlines, media serialization and response cleanup. A 300 KiB response shrinks
from 524,288 to 307,201 requested bytes before parsing, saving 217,087 bytes in
that phase; a failed shrink keeps the original response.

The JSON test compiles the exact current production definitions of the context
array helpers and capability tool builder. The registry/authorization/lock
boundary is mocked; real cJSON allocations are tracked and fault-injected.
It checks order and field equivalence, unchanged source JSON, the authorization
gate, balanced ownership/locks and all allocation positions of its raw/wrapped
tool fixtures. Context array assembly allocates only its parsed tree; wrapping
does not allocate another copy of a schema's large string. The existing fallback
for a malformed descriptor schema is retained.

These are native allocation/behavior checks, not FreeRTOS contention, firmware
timing or actual ESP heap measurements. Test sources stay outside device-facing
Lua module resource directories and are not bundled into SYSTEM.
