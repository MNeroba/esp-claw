# Telegram integration

Telegram is a first-class control surface for ESP-Claw: every supported action
is a deterministic command handled on the device, and the agent is only
invoked for free-text conversation or explicit skill-draft work.

This document describes the implemented architecture, the command registry, the
localization and menu-registration model, runtime behaviour, and validation.
The December 2026 reliability changes are host-validated; the historical
Telegram 2.0 hardware checks below do not validate this new firmware.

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
| `cap_im_tg_util.c` | Small formatting and parsing helpers |
| `cap_im_tg_history.c` | Bounded answer receipts, pinned Retry/Continue and saved-message redelivery |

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
| `/retry` | dialog | session, memory | Confirms and repeats the complete saved user text in the selected session |
| `/resend` | dialog | session, memory | Sends the last saved assistant message again, without invoking the LLM or tools |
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
  answer message on first use. Confirmation routing accepts the emitted
  `cfm:<token>` form as well as `cfm:<verb>:<token>`.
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
* Stages come from the existing diagnostics snapshot: preparing context,
  waiting for the model, running a tool, processing the result, finalizing.
  A different session's active run is not displayed as this request's progress.
* The message also shows the elapsed time, the active model, and the number of
  tool calls; the iteration number is not exposed by the core, so it is not
  fabricated.
* A **Stop** button cancels its exact run id. The callback must also match the
  currently tracked chat and progress message, so a stale button or an id reused
  after reboot cannot cancel a different request. Queued work and photo
  preprocessing do not offer a Stop button for an unrelated active run.
  The temporary message is deleted
  on every outcome (success, error, cancellation) and after ten minutes if no
  result arrives.
* Live progress can be disabled in `/settings`; when disabled no extra message
  is created.
* Asynchronous photo work keeps a progress generation. Its delayed labels,
  completion and HTTP results cannot overwrite a newer progress message,
  including another message in the same session.

## Conversation identity and recovery

* Text and queued attachments capture the internal and public Telegram session
  ids before publishing or downloading. The existing router carries that id
  into the agent only for trusted Telegram chat ingress, revalidating the
  public catalog entry against the same root agent and chat. Switching sessions
  while a file downloads does not move it
  to the newly selected session. Deleted or mismatched sessions fail closed;
  recreating the same alias does not accept a job with the old public id.
  Explicit custom router policies such as `global` keep their existing meaning.
* A text **Reply** includes one quoted text/caption and its Telegram message id.
  The quote is limited to 1,024 UTF-8 bytes; the new user text is retained in
  full at ingress and placed first. The unchanged 4,096-character stored-text
  limit therefore preserves a normal maximum-length Telegram user message;
  the trailing quote may be omitted at that limit. Replies use the session
  selected when the new message is received. Telegram message ids are not
  treated as a cross-session lookup.
  Replying to a photo retains the existing photo-reanalysis path.
* With quick actions enabled, a completed answer gets a bounded receipt only
  after its consumed user messages and final answer were successfully persisted
  and the saved tail matches. Eight receipts retain ids, ordinals and hashes,
  never prompt or answer bodies. Tokens expire after ten minutes and are
  single use. With quick actions disabled, this completion path performs no
  history reads.
* **Retry** is tied to the saved user record and original session. `/retry`
  selects the last saved user text in the currently selected session. Both
  show a session name, a bounded preview and a confirmation warning that tools
  may execute again. The confirmation pins the same record even if another
  session is selected while it is open. The complete stored text is repeated;
  the old 511-byte in-memory truncation is gone. Attachments are not
  automatically downloaded or reanalysed by Retry; replying to the original
  photo is the explicit way to request a fresh image analysis.
* **Continue** stays in the answer's original session and is rejected if the
  saved conversation has since advanced. An expired, deleted, modified or
  unavailable source never falls back to another request.
* `/resend` reads the last saved assistant message in the selected idle session
  and sends it through the existing formatter. It may be an answer or a saved
  failure note. No model or tool runs, and no new history record is created.
  The existing delivery state becomes `pending`, then `submitted` or `failed`.
  This is an explicit complete copy, not exactly-once continuation: after a
  timeout or partial delivery, previously received parts can appear again.
* Queue exhaustion, allocation failure, download/save failure and core
  submission rejection produce RU/EN notices when Telegram transport is
  available. Accepted updates are never automatically replayed into the agent.

## Formatting and long answers

* Agent answers are rendered from a Markdown subset to Telegram HTML
  (escaping, fenced/inline code, bold, links, headers, URL autolinking).
* The renderer is host-tested (`test_host/test_markdown.c`): stray `<`, `&`,
  unterminated constructs and unbalanced tags are covered.
* Long HTML answers are split into valid parts. A confirmed entity rejection
  retries only the rejected part as plain text; previously delivered parts
  are not repeated. Text is chunked on UTF-8 boundaries with fence-aware
  splitting, and generated reports are sent as
  `.json`/`.md`/`.txt` documents instead of dozens of messages.
* Command replies are plain text: no markup can mangle skill ids or paths.
* When quick actions are enabled and a completion receipt is available, a final
  answer carries **Retry**, **Continue** and **Save as skill** (which points at
  `/skill_save ID`). Other sends do not acquire actions for an unrelated run.
* JSON Bot API calls require a valid `ok: true` response. Only an explicit HTTP
  429 rejection with `error_code: 429` and integer `retry_after` of one or two
  seconds permits one automatic retry of that API call. HTTP resources are
  released before the bounded wait. Longer rate limits, timeouts, transport
  errors, 5xx and malformed replies fail without automatic replay. Multipart
  uploads keep their existing behaviour. See Telegram's
  [ResponseParameters](https://core.telegram.org/bots/api#responseparameters).

## Media and voice

* Photos use the existing attachment pipeline, then `inspect_image` when the
  active model reports vision support; otherwise the user gets a localized
  notice. No synthetic vision path exists for text-only models.
* Documents are stored in the DATA inbox and their path is added to the agent
  context.
* In STO-01.4, the shared attachment downloader stages data before publishing a
  new final name, refuses existing files, and requires a complete nonempty HTTP
  200. Only a known size-limit overflow permits the existing bounded smaller
  PhotoSize fallback. Filesystem/transport failures do not publish an incomplete
  attachment; an uncertain publication can leave recovery material and must not
  be replayed blindly. The host checks do not certify physical FATFS power-loss
  recovery. See [attachment lifecycle](attachment-lifecycle.md).
* Voice messages require an STT backend. `cap_im_tg_set_stt_provider()` is the
  seam; with no provider installed the bot answers that recognition is not
  configured. There is no TTS component in this release.
* On 9 December 2026, the public
  [OpenCode Go model catalog](https://opencode.ai/inference/go/v1/models)
  advertises text and JPEG/PNG/GIF/WebP inputs for `deepseek-v4.1-flash`, with
  no audio input. Sending a voice file through that same chat route is not
  implemented or presented as supported. No separate transcription provider,
  paid audio probe or audio-processing UI was added.

## Security

* Only the configured administrator id in a private chat is served.
* Commands addressed to other bots (`/cmd@other_bot`) are ignored, including
  when `getMe` has not answered yet.
* Destructive actions require a single-use, expiring confirmation: reboot,
  memory deletion, task deletion, skill publication and discard, and Retry.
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

## Reliability validation on 9 December 2026

Baseline: `d307ae13caa1030418a7597099ebfa38c16a76ca`. ESP-IDF 5.5.3,
`esp32_s3_n16r8`, the existing XIP configuration and compiler options.

* The four documented [Telegram host suites](../../components/claw_capabilities/cap_im_platform/test_host/README.md)
  pass with ASan, UBSan and compiler warnings as errors. They exercise actual
  production functions with mocked platform boundaries, including allocation
  failures, session deletion/recreation, real confirmation dispatch, stale Stop,
  asynchronous progress races, response validation and failed-chunk handling.
* The actual history normalizer preserves 4,096 user characters in ASCII,
  Cyrillic, CJK and emoji Reply tests; the existing limit is unchanged.
* The Markdown renderer suite, RU/EN placeholder checks, `pnpm typecheck`,
  `pnpm build`, documentation alignment and documentation build pass.
* Firmware build and app partition-size validation pass. Only pre-existing
  unused-symbol and duplicate/unknown Kconfig warnings remain.
* LeakSanitizer cannot operate under the executor's ptrace restrictions and
  was disabled for these runs; ASan/UBSan ran, and ingress allocation ledgers
  separately check ownership and cleanup.

| Build measurement | Baseline | Updated | Change |
| --- | ---: | ---: | ---: |
| Application binary | 3,350,512 B | 3,364,144 B | +13,632 B (0.41%) |
| Embedded frontend gzip | 217,270 B | 217,270 B | Unchanged, byte-for-byte |
| Internal `.dram0.data` | 27,580 B | 27,580 B | Unchanged |
| Internal `.dram0.bss` | 46,496 B | 46,568 B | +72 B |
| External `.ext_ram.bss` | 25,544 B | 25,544 B | Unchanged |
| XIP-aligned `.ext_ram.dummy` | 3,211,232 B | 3,342,304 B | +131,072 B |

The BSS figure alone does not describe the PSRAM cost. With instructions and
rodata copied to PSRAM, the extra code/data crosses two 64 KiB MMU boundaries.
XIP reservation grows by 128 KiB. ESP-IDF returns the rodata alignment gap as
a separate heap pool: its size grows from 2,664 to 63,672 bytes. The calculated
change in total PSRAM heap budget is therefore `-131072 + 61008 = -70064 B`
(about 68.42 KiB less). The main continuous region is 128 KiB smaller; the
post-boot largest free block also depends on subsequent allocations. This
follows the ELF layout and ESP-IDF 5.5.3's
[PSRAM heap setup](https://github.com/espressif/esp-idf/blob/v5.5.3/components/esp_psram/system_layer/esp_psram.c)
and [ESP32-S3 linker layout](https://github.com/espressif/esp-idf/blob/v5.5.3/components/esp_system/ld/esp32s3/sections.ld.in).
It is a build-time estimate, not a hardware heap measurement.

No additional task, periodic poll, model request, NVS schema or storage format
is introduced. Quick actions off means no completion-history read. Enabling
them adds a bounded tail lookup that reads the existing 10-byte-per-record
history index; its cost is linear in session length and is not zero. Retry and
Resend transfer the selected text buffer instead of retaining a second copy.

The board was unavailable. Real Telegram delivery, Wi-Fi failure/recovery,
FreeRTOS timing, stack watermarks, minimum heap and largest free block remain
unverified. No device was flashed, and no paid LLM or Telegram API call was
used for these tests.

## Historical Telegram 2.0 verification

These are earlier device results. The board was unavailable for the December
2026 reliability changes; none of the following device checks was repeated.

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
