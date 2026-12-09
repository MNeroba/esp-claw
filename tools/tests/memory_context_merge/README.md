# Context persistence and memory transaction regressions

These native tests compile 16 current production functions without changing
their bodies. The context test compiles six: the core batch,
user, tool and final persistence helpers, their availability check, and the
memory persistence callback. Public request/record/batch types also come from
the production header. Locks, disk persistence and background extraction are
instrumented boundaries; there are no provider calls or device writes.
The transaction test compiles ten: the revision/guard helpers and the six
public store, update, forget, recall and list wrappers. Underlying storage
operations are instrumented; a native POSIX recursive mutex adapts the FreeRTOS
locking boundary. No record format or storage algorithm is duplicated.

The runner needs Python 3 and a native C11 compiler with POSIX threads. All
generated source fragments and executables live in a temporary directory.

```bash
python3 tools/tests/memory_context_merge/run_tests.py --sanitize
```

The 17 context scenarios cover completed versus successful turns, partial/failure
traces, manual memory writes, failed persistence, extraction allocation failure,
invalid input and missing locks/session configuration. Assertions verify that
the history lock is released before taking the memory write guard, extraction
starts only after successful final persistence, and manual-write state is
consumed even when a completed turn fails.

The 20 transaction scenarios cover all six wrappers before initialization and
with successful/failed storage operations, recursive update-to-forget locking,
and reader/writer exclusion with two native threads. They verify balanced lock
ownership, revision changes after simulated partial-write errors, unchanged
revision for reads, and that a waiting reader observes the completed writer's
revision. The runner caps each executable at 30 seconds so a locking regression
cannot hang the suite indefinitely.

This does not simulate FreeRTOS scheduling, HTTP cancellation timing or flash
failures, and it does not claim that every internal memory provider read uses
these wrappers. The agent loop's provider cancellation/incomplete paths and resumed
run-inbox flow require source review and device integration testing. On hosts
that prohibit LeakSanitizer under ptrace, use `ASAN_OPTIONS=detect_leaks=0`;
AddressSanitizer and UndefinedBehaviorSanitizer remain enabled.
