# Telegram integration 2.0

Telegram is a first-class control surface for ESP-Claw: every supported action
is a deterministic command handled on the device, and the agent is only
invoked for free-text conversation or explicit skill-draft work.

This document describes the implemented architecture, the command registry, the
localization and menu-registration model, runtime behaviour, and the checks
that were performed on hardware.

## Architecture

```
getUpdates (long poll, existing tg_poll task)
        │
        ├── callback_query ──► registry callback dispatch ──► module callbacks
        │                                                  (sessions, LLM, tasks,
        │                                                   files, skills, settings)
        ├── message.text ────► pending dialog? ──► command kernel ──► registry
        │                                                 │
        │                                                 └── handler module
        │                                                       │
        │                                                       └── existing API
        │                                                           (session mgr,
        │                                                            memory, skill mgr,
        │                                                            scheduler caps,
        │                                                            llm_config cap,
        │                                                            get_system_info,
        │                                                            claw_core, files)
        ├── message.photo/document ──► existing attachment pipeline
        │                              └── photo + vision model ──► inspect_image
        │                              └── document ──► agent context note
        └── message.voice ──────────► STT provider (none configured → localized notice)
```

Module layout (`components/claw_capabilities/cap_im_platform/src/`):

| File | Responsibility |
| --- | --- |
| `cap_im_tg.c` | Gateway state, polling, authorization, attachment queue, capability registration |
| `cap_im_tg_commands.c` | Tokenizes `/command@bot args`, rejects foreign bots, bridges to the registry |
| `cap_im_tg_registry.c` | Declarative command table, availability probes, pending dialogs, callback routing |
| `cap_im_tg_i18n.c` + `cap_im_tg_i18n_strings.inc` | Read-only RU/EN string table |
| `cap_im_tg_settings.c` | Runtime UI settings, language resolution, persist hook, STT seam |
| `cap_im_tg_http.c` | Bot API transport, chunking, HTML replies, edits, generated-file upload |
| `cap_im_tg_markdown.c` | Markdown → Telegram HTML (host-tested) |
| `cap_im_tg_kb.c` | Inline keyboards, compact callback store with TTL, confirmation tokens |
| `cap_im_tg_menu.c` | `setMyCommands` worker, retries, registration snapshot, registry JSON |
| `cap_im_tg_progress.c` | Single editable progress message driven by Agent Loop phases |
| `cap_im_tg_cmd_*.c` | Command handlers grouped by domain |
| `cap_im_tg_util.c` | Formatting helpers and the last-request memory used by `/retry` |

A single command table drives dispatch, `/help`, and `setMyCommands`; there is no
second list to keep in sync.

## Command registry

Each entry declares its id, RU/EN description, argument hint, category, handler,
runtime requirements, whether it appears in the native menu, and whether the
operation needs an explicit confirmation.

| Command | Category | Requirements | Notes |
| --- | --- | --- | --- |
| `/start` | core | – | Device snapshot, session, model, capabilities |
| `/help [category]` | core | – | Generated from the registry, marks unavailable entries |
| `/status` | core | – | Agent phase, session, model, RAM/PSRAM, uptime |
| `/language [auto\|ru\|en]` | core | – | Inline keyboard, stored in application config |
| `/settings` | core | – | Toggles, menu status, refresh button |
| `/new [name]` | dialog | session | Creates a session, never deletes others |
| `/stop` | dialog | session | Cancels the run of the current session |
| `/retry` | dialog | session | Confirms first when the previous run used tools |
| `/sessions` | dialog | session | Paginated inline keyboard |
| `/switch [id]` | dialog | session | Alias switching through the session manager |
| `/rename [name]` | dialog | session | Display title sidecar; the session id is unchanged |
| `/history [count]` | dialog | session, memory | Last user/assistant messages |
| `/model [id]` | llm | llm config | Current model, preset suggestion when known |
| `/reasoning [level]` | llm | llm config | Levels filtered per backend family |
| `/tokens [n]` | llm | llm config | 8192/16384/32768 buttons plus manual input |
| `/usage` | llm | – | Production scope counters, diagnostics counted separately |
| `/memory` | memory | memory | First entries of long-term memory |
| `/remember [text]` | memory | memory | Prompts for text when omitted |
| `/forget [text]` | memory | memory | Search, then expiring confirmation |
| `/skills` | skills | skills | Catalog from the skill registry |
| `/skill` | skills | skills | Backward-compatible `save\|list\|show\|approve\|discard` |
| `/skill_save [id]` | skills | skills | Draft creation through `skill_creator` |
| `/skill_list` | skills | skills | Drafts directory |
| `/skill_show [id]` | skills | skills | Document for large drafts |
| `/skill_approve [id]` | skills | skills | Confirmation, then admin-approved publication |
| `/skill_discard [id]` | skills | skills | Confirmation, then removal |
| `/tasks` | scheduler | automation | Automation definitions; legacy Scheduler entries remain in the Web UI |
| `/remind [delay] text` | scheduler | scheduler caps | 30s/10m/2h/1d; works before clock sync |
| `/schedule [kind] details` | scheduler | automation | Creates an agent-task automation via the Automation Manager |
| `/task_run [id]` | scheduler | automation | Immediate run through the Automation Manager |
| `/task_edit ID [text\|schedule …]` | scheduler | automation | Edits the automation instruction or schedule in place |
| `/notifications` | scheduler | scheduler caps | Notification gate, reminder/task counters, toggles |
| `/search query` | system | `web_search` | Configured search provider, no model round trip |
| `/recall text` | memory | memory | Case-insensitive search over stored memory items |
| `/summarize` | dialog | session | Asks the agent for a compact summary |
| `/export [md\|json]` | dialog | session, memory | Sends the current session as a document |
| `/pin [text\|last]` | memory | memory | Pinned items are injected into every request context |
| `/compact [count\|clear]` | dialog | memory | Summary marker; the stored history is never rewritten |
| `/health` | system | – | Uptime, RAM/PSRAM, Wi-Fi, agent phase, LLM, scheduler, skills, menu |
| `/files [path]` | files | data root | Allowlisted DATA tree, paginated |
| `/download [path]` | files | data root | Sends a file through the existing uploader |
| `/tools` | system | capability list | Capabilities registered in this build |
| `/system` | system | `get_system_info` | CPU, RAM, PSRAM, storage, Wi-Fi, uptime |
| `/diagnostics` | system | `get_system_info` | Anonymous JSON, sent as a file when long |
| `/version` | system | `get_system_info` | Firmware, git commit, ESP-IDF |
| `/reboot` | system | `restart_device` | Explicit confirmation |

Unavailable commands are hidden from `setMyCommands` and answered with a
localized notice if invoked directly.

## Localization

* Every user-visible string comes from `cap_im_tg_i18n_strings.inc`
  (`ru` and `en`, identical placeholders). Command descriptions live in the
  registry because `setMyCommands` needs them per language.
* The reply language is the saved preference (`auto`/`ru`/`en`); `auto` follows
  `Update.message.from.language_code` (or the last seen client locale).
* The native Telegram menu language is chosen by the client locale; the device
  registers `ru`, `en`, and a default scope so both behaviours are covered.
* Settings changed from Telegram are persisted through a hook into the
  application config; no flash write happens per message.
* Under **Settings → Telegram → Notifications**, **Allow reminders** controls
  whether the administrator may create a reminder with `/remind`. **Interface**
  contains the language, intermediate agent messages, live progress and quick
  actions. **Command Menu** contains registration settings and its current status.
* **Agent → Memory → Session Management** sets the age for deleting idle
  Telegram, Web Chat and local sessions. The Telegram gateway checks once per
  day when the device clock is valid. It uses the last message timestamp and
  skips pinned sessions, the current Telegram session and automation sessions.
  The original `im.session_retention_days` setting accepts 0 (off), 7, 14,
  30 or 90 days. Settings saved from either web page take effect after restart.

## Command menu registration

* One worker task owns every `setMyCommands` call; polling is never blocked.
* Four scopes are published: default, `ru`, `en`, and `BotCommandScopeChat` for
  the configured administrator id.
* Registration runs after start, after a token/administrator change, when the
  visible command set changes (signature check, at most once per minute), and on
  demand from `/settings` or the Web UI.
* Failures retry up to three times with linear backoff (3 s/6 s/9 s), are
  recorded in the status snapshot (`state`, `attempts`, scopes, last error) and
  never disable the gateway.
* Registration order follows the registry, keeping related commands together.

## Callbacks, keyboards and confirmations

* `callback_data` stays under 64 bytes: `<namespace>:<verb>[:<token>]`.
  Namespaces: `dlg`, `llm`, `skl`, `sch`, `fil`, `sys`, `mem`, `cfg`, `cfm`,
  `prg`, `ntf`, `pin`, `exp`.
* Values that do not fit (paths, long model ids, task ids) go into a bounded
  store (16 slots) referenced by a random 8-hex token with a 10-minute TTL.
* Confirmation tokens are separate (8 slots, 5 minutes, single use) and carry
  the command plus its arguments; the handler re-runs with `confirmed = true`.
* Every message and callback is authorized against the configured administrator
  and a private chat before any work happens. `BotCommandScopeChat` is not used
  as an authorization mechanism.

## Interactive Message Manager

All keyboards go through one small manager (`cap_im_tg_ui.c`):

* **One interactive process — one message.** Menus and confirmations are
  edited in place with `editMessageText`/`editMessageReplyMarkup`. Opening a
  new menu replaces the tracked message instead of posting another one, and a
  button clicked on an older menu deletes that stale message and updates the
  current one.
* **Finish cleanly.** A confirmation is replaced by its final status
  (`editMessageText` without a keyboard) or deleted when it carries no useful
  history. Export and file menus are deleted after the document is sent.
  Content answers, documents and task results are never deleted.
* **No extra messages for simple acknowledgements.** Callbacks are answered
  with `answerCallbackQuery`; state changes re-render the existing menu
  (session, model, reasoning, token limit, language, scheduler state, skill
  status, directory listing).
* **Single-use callbacks.** Confirmation tokens are consumed once, and
  quick-action keyboards (Retry/Continue/Save as skill) are stripped from the
  answer message on first use.
* **Expiry without a new task.** The manager keeps the chat/message id and an
  open timestamp. The existing menu worker calls `cap_im_tg_ui_expire()` on
  its normal tick, so an expired menu loses its buttons; callbacks that still
  arrive are answered and the message is closed.
* **Navigation.** Menus expose only the applicable localized buttons:
  Back, Close, Cancel, Confirm, Refresh, Previous, Next.

## Live progress

* One message per run, created after ~0.9 s and edited in place at most every
  2.5 s; unchanged text is skipped, and the message is deleted when the final
  answer is delivered.
* Stages come from `claw_core_get_agent_loop_phase()`: preparing context,
  waiting for the model, running a tool (name from the new
  `claw_core_diagnostics_t.current_tool`), processing the result, finalizing.
* The message also shows the elapsed time, the active model, and the number of
  tool calls; the iteration number is not exposed by the core, so it is not
  fabricated.
* A **Stop** button cancels the session run. The temporary message is deleted
  on every outcome (success, error, cancellation) and after ten minutes if no
  result arrives.
* Live progress can be disabled in `/settings`; when disabled no extra message
  is created.

## Formatting and long answers

* Agent answers are rendered from a Markdown subset to Telegram HTML
  (escaping, fenced/inline code, bold, links, headers, URL autolinking).
* The renderer is host-tested (`test_host/test_markdown.c`): stray `<`, `&`,
  unterminated constructs and unbalanced tags are covered.
* If the rendered HTML exceeds one message or Telegram rejects the entities, the
  answer is resent as plain text once; long answers are chunked on UTF-8
  boundaries with fence-aware splitting, and generated reports are sent as
  `.json`/`.md`/`.txt` documents instead of dozens of messages.
* Command replies are plain text: no markup can mangle skill ids or paths.
* Every final agent answer carries a compact quick-action row: **Retry**
  (confirmed again when the previous run used tools), **Continue** (a normal
  follow-up turn) and **Save as skill** (points at `/skill_save ID`).

## Media and voice

* Photos use the existing attachment pipeline, then `inspect_image` when the
  active model reports vision support; otherwise the user gets a localized
  notice. No synthetic vision path exists for text-only models.
* Documents are stored in the DATA inbox and their path is added to the agent
  context.
* Voice messages require an STT backend. `cap_im_tg_set_stt_provider()` is the
  seam; with no provider installed the bot answers that recognition is not
  configured. There is no TTS component in this release.

## Security

* Only the configured administrator id in a private chat is served.
* Commands addressed to other bots (`/cmd@other_bot`) are ignored, including
  when `getMe` has not answered yet.
* Destructive actions require a single-use, expiring confirmation: reboot,
  memory deletion, task deletion, skill publication and discard, retrying a run
  that used tools.
* `/files` and `/download` are confined to the DATA root; `router_rules`,
  `scheduler`, `.recovery`, NVS-like names and any `..` segment are denied.
* Tokens are never rendered: `/llm status` masking is reused, diagnostics keep
  only provider-neutral counters, and network identity (SSID/BSSID/IP) is not
  displayed.

## Embedded constraints

* Registry and localization tables are `const` (flash, not RAM).
* No task per command: one menu worker and one progress worker are created at
  start, in addition to the existing poll/attachment/typing tasks.
* Buffers are bounded; large outputs allocate on the heap and are freed after
  sending.
* Callback state is a fixed 16-slot table, not one object per button; the
  Interactive Message Manager keeps one chat/message pair and a timestamp.
* `/compact` stores a small sidecar marker next to the session; the original
  history file is never rewritten, and `/compact clear` restores full context.
* Pinned context is cached and rebuilt only when stored items change, so a
  request without pins performs no extra allocation.
* The progress message is rate limited well below Telegram's edit limits.

## Verification performed

Device (ESP32-S3 N16R8, firmware in `ota_1`):

* Boot reaches Telegram start, `getMe` resolves `@mneroba_esp32_bot`.
* `setMyCommands` succeeds: 46 commands, scopes default/ru/en/chat, one attempt.
* `GET /api/im/telegram` returns the registry with `registration.state = ok`,
  `last_success_ms`, all scopes true, and 46 available commands (all 11 new
  commands report `available = true`).
* The scheduler holds 9 router rules: the 7 defaults plus
  `telegram_reminder_delivery` and `telegram_scheduled_task`.
* `GET /api/config?group=im` exposes `tg_language`, `tg_live_progress`,
  `tg_notifications`, `tg_auto_register` with defaults `auto/true/true/true`.
* Existing settings survived: bot token, administrator id, LLM key/model/
  reasoning, sessions, memory and NVS were untouched (app flashed to `0x520000`
  only; no `erase_flash`).

Host:

* Markdown renderer tests pass (escaping, fences, links, balance, unterminated
  constructs).

Interactive checks are still pending because only the administrator can
originate a Telegram message: `/start`, `/help`, `/status`, `/sessions`,
`/tasks`, `/schedule`, `/files`, a photo, and a plain agent request with the
progress message and quick actions. The device-side prerequisites for all of
them (gateway, authorization, registry availability, menu scopes, router
rules) are verified.

## Known limitations

* Model and reasoning catalogs are client-side in the Web UI; the device offers
  the configured model and preset-supported effort levels only.
* Live progress reflects Agent Loop phases, not token streaming: the LLM
  transport returns complete responses, so no progressive text is fabricated.
* Voice input needs an STT provider; none is bundled.
* `/rename` changes the display title only; session ids (and history) stay
  stable by design.
