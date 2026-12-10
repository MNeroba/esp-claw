# Onboard RGB status indicator

This optional N16R8 feature uses the existing WS2812 on GPIO38. It requires the
existing LED Strip module/driver, not a new peripheral or dependency.

Open Settings → System → Status indicator (Настройки → Система →
Светодиодный индикатор). The control is displayed only when the device reports
support. Settings are saved through the existing partial config API and
applied by the next existing status sample, normally within five seconds.
No restart is required for indicator-only changes.

| Mode | Behaviour |
| --- | --- |
| Off (default) | Do not reserve the LED or allocate its driver. Switching from an owned LED clears it and releases the GPIO to Lua. The indicator does not control a LED already released to another owner. |
| Automatic | Use the configured colour for the sampled state. |
| Manual | Keep the configured RGB colour at the selected brightness. Zero brightness/black keeps ownership while displaying no light. |

The default brightness is 10%. Each colour can be changed independently.

| State | Default colour |
| --- | --- |
| Boot | White |
| Wi-Fi station disconnected | Red |
| Agent idle | Green |
| Preparing / processing | Light blue |
| Waiting for LLM | Blue |
| Executing a tool | Purple |
| Last agent run failed | Amber |

Boot feedback starts after board/registry initialization. In automatic mode
a known disconnected Wi-Fi station takes precedence once the agent is
available; during an active run its sampled phase selects the colour.
An idle agent with a queued request shows preparation. The last-run failure
colour remains until the agent starts another run or its diagnostics change.
The five-second sampler can miss short phases. There is no animation, new
task, timer, request polling or LLM call.

## Ownership and persistence

Automatic and manual system indication share a single native driver handle.
They claim GPIO38 using the same canonical resource registry key as the
existing Lua LED Strip module. While the indicator owns it, Lua receives its
normal resource-conflict error. Disable the indicator before using the
existing light_switch skill. If Lua already owns it, the indicator reports
a conflict and retries at a bounded interval; it does not take over a live
driver. Driver initialization, refresh, shutdown and lease errors are
reported without resetting the device. Only successfully changed RGB
values trigger writes. OFF clears an owned LED before deleting the driver
and releasing the lease; failures retain ownership until a later retry.

After three consecutive `set_pixel`/`refresh` failures the controller stops
writing to the suspect driver and makes a bounded attempt to delete it. A
successful deletion clears the handle but keeps the lease. On a later sample
the controller recreates the driver and only acknowledges OFF after a
successful black refresh followed by deletion and release. A deleted driver
with unproven output is reported as `pending`, never as `off`. Delete and
recreate attempts are bounded; a failed (or repeatedly failing) deletion
reports `error`, stops touching the uncertain handle and retains the
driver/lease rather than releasing a live driver. Lua cleanup failures use
the same conservative rule: the LED module retains an unreleased handle/lease
for bounded retry at the next `led_strip.new` or script exit and reports the
conflict until cleanup succeeds.

The single additive NVS key led_indicator has the versioned format
1,mode,brightness,manual,boot,offline,idle,context,llm,tool,error
where colours are six hexadecimal digits, and brightness is 0–100.
The app config schema version is unchanged; existing installations default
to Off. Settings and firmware are not written during ordinary status samples.

The key is optional. A missing key, invalid text, wrong NVS type, oversized
value or read error never blocks boot: the loader keeps the Off default in
RAM and leaves the stored value untouched, so a later successful read can
apply it again. Invalid text is passed to the same parser, which falls back
to Off and reports config_error. If the key cannot be read, the status
collector passes no snapshot to the controller, which retains a known live
driver instead of falsely releasing it. A full configuration save still
commits the validated snapshot; loading alone never repairs or erases NVS.

The existing /api/status device.status_indicator object, when supported,
reports owned, phase, result and rgb. rgb is the last successfully written
brightness-scaled integer (0xRRGGBB), or null when the indicator cannot know
the LED state. It is not a physical readback. The UI displays the last
device sample, not a claim that a just-saved draft has already been applied.

## Validation

From the repository root:

    python3 tools/tests/status_indicator/run_tests.py
    python3 tools/tests/indicator_config/run_tests.py

From application/edge_agent/components/http_server/frontend_source:

    pnpm install --frozen-lockfile
    node tools/visual-check/indicator-contract.mjs
    pnpm typecheck
    pnpm build

The local host regression compiled the actual C parser and controller with
-Werror, ASan and UBSan against SDK/registry fakes. It covered invalid and
truncated settings, colour scaling, lease conflict, retry delay, unchanged
sample suppression, manual/off transitions, driver create/refresh/delete
errors, release failure, missing config, and a module-disabled profile.
Additional RGB-01 recovery scenarios cover persistent set_pixel and refresh
failures, bounded deletion, OFF pending until black is proven, OFF/recreate
with lease release, transient set_pixel failure, the delete-retry bound and
the delete/recreate-cycle bound. The Lua LED lifecycle regression
(`tools/tests/led_strip_lifecycle/`) covers explicit close, finalizer and
script-exit retention and recovery.
A second host regression compiled the production config loader and parser
against a fake settings store; it covered a missing key, empty value,
invalid text, wrong NVS type, oversized value and read error, verified that
loading does not write the optional key, that unrelated settings survive,
that a valid Off applies after recovery, and that a failed batch save still
restores the previous snapshot.
The production TypeScript codec passed strict compilation and the contract
test (including 15 mode/brightness round trips). No full ESP-IDF or SolidJS
build, browser run or physical LED test was performed in this environment.
The tracked gzip was later regenerated from current frontend sources after the
indicator and mutation-readback changes. If you change frontend sources, rebuild
it normally before compiling/flashing the firmware; do not patch it by hand.

On the board verify persistence across restart, boot/idle/disconnection,
a long request, manual colours, black/zero brightness, OFF releasing Lua,
an existing Lua ownership conflict, recovery after conflict, and unchanged
heap/task count except for the optional driver. Do not reset NVS or overwrite
DATA. Keep all existing user skills and sessions intact.
