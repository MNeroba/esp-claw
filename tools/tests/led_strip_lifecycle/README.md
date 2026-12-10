# LED Strip Lua lifecycle host tests (RGB-02)

Run from the repository root:

    python3 tools/tests/led_strip_lifecycle/run_tests.py

The test compiles the real managed Lua VM, the production
`lua_module_led_strip` bindings and the real `claw_hw_registry`. The LED SDK
and the thin `cap_lua_hw` lease wrapper are faked so delete/release failures
can be injected; no ESP-IDF build, board or hardware is used. ASan and UBSan
are enabled and leak detection is left at the platform default.

## Covered paths

- explicit `strip:close()` transient delete and release failures (the handle
  and remaining ownership stay in the userdata and `close` can be retried);
- explicit close success and idempotent repeated close;
- `__gc` delete failure, lease-only `__gc` release failure, and recovery on
  the next `led_strip.new`;
- script exit in runtime order (exit cleanup before `lua_close`), including a
  finalizer failure and recovery by the next Lua state;
- exit-cleanup retry of an orphan created earlier;
- driver-creation rollback with a failed lease release;
- ordinary script/GC completion;
- persistent delete and persistent release failures: the module reaches a
  stable state after the bounded retry count, keeps the driver/lease, and
  refuses same-GPIO reacquisition through the normal registry conflict.

## Module lifecycle

A failed finalizer transfers the remaining `led_strip_handle_t` and
`cap_lua_hw_lease_t` into a fixed module-owned orphan table. The record has at
most `LUA_MODULE_LED_STRIP_MAX_RECOVERY_ATTEMPTS` cleanup attempts. Attempts
are made only at existing lifecycle points: the next `led_strip.new`, or Lua
script exit. No task, timer or heap allocation is added. An orphan whose
delete/release keeps failing is retained and logged; the claim also blocks a
second owner of the same GPIO. Explicit `close` never moves resources to the
orphan table, so its error can be retried by the owning script.

## Residuals

- `led_strip_rmt_del` deletes its RMT channel before its encoder. A failure in
  that second step can leave a partially deleted handle, so retries are
  bounded instead of unbounded; after the limit ownership is retained and the
  failure is reported. Real SDK failure ordering and reachability are not
  verified on hardware here.
- The orphan table is fixed at four entries (the runtime's concurrent Lua job
  count). A fifth simultaneous finalizer failure cannot be retained and is
  logged as unrecoverable.
- Recovery is event-driven. If no later Lua script or `led_strip.new` runs, a
  retained orphan keeps its claim until such an event or reboot.
- No full ESP-IDF build, target run or physical GPIO38 test was performed.
