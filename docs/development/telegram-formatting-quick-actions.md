# Telegram formatted delivery and quick actions

## Formatted delivery

`cap_im_tg_send_answer()`, `cap_im_tg_send_formatted()` and
`cap_im_tg_send_text()` now share `cap_im_tg_send_markdown_common()`:

1. Markdown is rendered once with the existing
   `cap_im_tg_markdown_to_html()`.
2. `cap_im_tg_html_stream_t` splits the rendered HTML by **visible UTF-16
   units**, not HTML bytes, with a 4000-unit margin below Telegram's 4096.
3. At each boundary the stream closes all open tags, then reopens them at the
   start of the next chunk. This applies to bold, italic, code/pre, links and
   nested combinations.
4. Splits prefer paragraph boundaries, then newlines, then spaces, then a
   UTF-8-safe hard boundary.
5. Quick-action markup is attached only to the final chunk, and only when the
   setting is enabled.
6. If Telegram returns an HTML parse error for one chunk, only that chunk is
   retried as plain visible text (tags stripped, common entities decoded).
   The raw Markdown is never sent, and a timeout or network error does not
   resend already delivered chunks.

The renderer now also covers italic `*text*`, bullet lists (`-`, `+`, `*`),
headings, fenced/inline code, links with escaped attributes, and Cyrillic,
Latvian and non-BMP emoji safely. It remains a small Markdown subset; nested
bold/italic combinations are not recursively rendered.

### Quick actions configuration

Persistent field:

```text
tg_quick_actions=false
```

It defaults to false for new and existing configurations. Field plumbing:

- `app_config_t` / `app_claw_config_t` and NVS defaults;
- config API group `im`;
- Web UI: Settings → Telegram → Interface: RU «Быстрые действия под ответами»,
  EN “Quick actions below replies”;
- Telegram `/settings` text line and toggle (`cfg:qa:0/1`).

When disabled, `cap_im_tg_answer_markup()` is not called and no keyboard JSON is
allocated. Only the final interactive agent answer gets the Retry/Continue/Save
as skill buttons; autonomous notifications, scheduler/news output and event
router messages use `send_formatted(..., with_actions=false)` and never get
them. Commands, menus, Stop, confirmations, drafts and settings are unchanged.

The last successfully delivered quick-action message id is remembered. A new
interactive final answer clears the previous keyboard first, and disabling the
setting from Telegram clears it through `editMessageReplyMarkup`; messages
themselves are never deleted. The id is not available after a reboot or when the
setting was changed only from Web UI while no Telegram runtime id exists.

## Verification

Host renderer/splitter tests:

```bash
cd components/claw_capabilities/cap_im_platform/test_host
cc -std=c11 -Wall -Wextra -Werror test_markdown.c ../src/cap_im_tg_markdown.c -o /tmp/test_markdown
/tmp/test_markdown
```

Covered: short Russian text, bold/italic, links with quotes and ampersands,
inline/fenced code, long Russian/Latvian/emoji digest >4096 visible units,
paragraph/newline splitting, tag balance per chunk, code-block reopening,
UTF-16 emoji width, escaping and unterminated constructs. Result: PASS.

Device checks:

- new field absent → `tg_quick_actions=false`;
- POST `true` → GET true;
- restart → still true;
- POST `false` and restart → false.

Not executed:

- end-to-end Telegram Bot API delivery from this device: no safe disposable
  Telegram chat/token was available and sending to the administrator would be a
  visible side effect;
- actual Telegram rejection of a deliberately malformed chunk (the host tests
  exercise tag balance instead);
- `/settings` tap-through from a Telegram client (the callback path is wired but
  not exercised live).

## Data safety

No Scheduler, Agent Core, Memory Engine, news task or schedule was modified by
this change. During the observation window the device received live Telegram
activity, so the DATA manifest changed in router rules, schedules, session logs
and session catalog. Those changes came from the running system/user activity,
not from this implementation; no user files were overwritten or removed by the
work. The quick-action test changed only the `tg_quick_actions` config value and
restored it to `false`.

Final firmware in this step: **3 310 096 B**; frontend gzip **211 792 B**. See CHANGELOG for the exact build.

## Live progress visual polish

`cap_im_tg_progress.c` keeps the existing single-message edit loop, timing and
Stop/finish behavior. Only the rendered text changed:

- `⏳` title;
- phase icon from the real `claw_core_get_agent_loop_phase()` value:
  `🧩` context, `🤖` LLM, `⚙️` result, `✍️` finalizing;
- tool-specific icon while a tool is running: `🔎` search, `📁` files,
  `🖼` images, `📅` scheduler/automation, `🧠` memory, `🔧` generic;
- `⏱️` elapsed time with localized units (`17 сек.`, `1 мин. 24 сек.` in RU;
  `17 sec`, `1 min 24 sec` in EN);
- `🤖` model and `🛠️` tool-call count (including 0).

No new timer, message, network request, fake percentage or Agent Core change was
added. The existing 2.5 s edit rate limit and message deletion on Stop/finish
remain unchanged.
