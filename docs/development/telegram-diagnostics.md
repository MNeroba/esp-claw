# Telegram `/diagnostics` presentation

`/diagnostics` is now a presentation-only view of the existing diagnostics
snapshot. Runtime collection, the JSON API schema, Agent Core and Memory Engine
are unchanged.

## Modes

| Command | Output |
| --- | --- |
| `/diagnostics` | Compact localized HTML report |
| `/diagnostics full` | Extended HTML report |
| `/diagnostics json` | Raw machine-readable JSON, same schema as before |

The compact report is the default. It uses Telegram `parse_mode=HTML` through
the existing HTML sender and includes:

- uptime in days, hours, minutes and seconds;
- model and Vision availability;
- Internal RAM and PSRAM free/total in KiB or MiB, free percentage and a
  10-cell text usage bar;
- agent phase, queue depth, runs and tool calls;
- LLM success/failure/timeout counts and input/output tokens.

`full` additionally shows minimum heap, largest free block, allocation
failures, active sessions/messages, current tool, last run result, LLM average
and last duration, last LLM status and PSRAM before/after.

All labels, phase names, status names and memory units are localized RU/EN.
Diagnostics messages never receive Quick Action buttons. JSON reports keep the
existing document fallback when larger than one Telegram text message.

## Implementation

- `cap_im_tg_send_html()` in `cap_im_tg_http.c` sends pre-rendered HTML through
  the existing `cap_im_tg_send_html_part()` and falls back per part to plain
  visible text on a Telegram HTML parse error.
- `cap_im_tg_build_diag_html()` in `cap_im_tg_cmd_system.c` renders the report.
- Allocation failures are read through a read-only accessor for the existing
  RTC diagnostics counter; no new diagnostic collection or JSON field was added.
- `cap_im_tg_cmd_diagnostics()` builds the JSON exactly once and selects the
  `json`, `full` or compact presentation.

## Build

Firmware: **3 327 584 B**. Application partition only.

## Verification

- ESP-IDF build passes.
- `/diagnostics json` branch retains the previous JSON serialization and
  document fallback paths.
- No live Telegram command was sent: the bot token is masked in the device API
  and no disposable Telegram chat/token is available. The HTML layout and
  renderer path are therefore compile-verified, not visually confirmed in the
  admin chat.
- No user data, Scheduler entries, model settings or JSON API fields changed.
