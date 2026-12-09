# Session management UX and retention

Baseline: `fc525c74`. Scope is the existing Session Catalog / Session Manager.

## Catalog fields and title unification

`catalog.json` sessions now also carry:

- `last_message_at` — Unix milliseconds, updated only by
  `claw_session_mgr_catalog_touch()` when a persisted user/assistant message is
  written;
- `pinned` — protected from automatic retention;
- `title_manual` — a manual `/rename` or Web UI rename owns the title;
- `title_generated` — the one-shot automatic title attempt already happened.

`updated_at` remains for compatibility and is written from the same message
timestamp, not from catalogue views or renames.

The Session Catalog is the shared title source. Telegram's historical
`.titles.json` sidecar is still read and is backfilled into the catalog, but
catalog titles are also visible when no sidecar exists. `/rename` and Web UI
rename write the catalog; Telegram rename also writes the sidecar for backward
compatibility. Session IDs and aliases are never changed by renaming.

## Automatic title

On the first persisted user message, `catalog_touch()` records a short fallback
title (first 47 bytes, UTF-8 boundary, trimmed). `app_claw` then claims a
one-shot title generation and calls `claw_core_generate_session_title()`, which
uses the existing production OpenCode Go runtime through
`claw_core_llm_chat_messages()` with a 32-token title prompt. If the request
fails or is unavailable, the fallback title remains. Manual titles are never
overwritten and `title_generated` prevents repeated calls.

## Telegram sessions

`/sessions` lists catalog entries sorted by catalog activity:

- display title only, no alias or internal ID;
- `◆` current session;
- localized timestamp from `last_message_at` using the device timezone;
- `📌` pinned marker.

Buttons: Pin current, Unpin current, Delete current, Cleanup old sessions,
Close, and page navigation. Delete and cleanup require a confirmation token.
Cleanup shows a preview of candidates first.

`/rename` accepts UTF-8 text (Russian/Latvian), up to 96 bytes; only display
titles change.

## Retention

`session_retention_days`: 0 (default, never), 7, 14, 30, 90. It is persisted in
NVS and exposed under Agent → Memory → Session Management in the Web UI.

Retention candidates come from `claw_session_mgr_catalog_list_retention()` and
must have a valid `last_message_at` older than the cutoff. Before deletion the
Telegram path rechecks:

- not current;
- not pinned;
- idle (not running/queued);
- not an `auto_`/automation or non-chat source;
- catalog session still exists.

Deletion goes through `claw_agent_mgr_delete_session()` / Session Manager,
which uses the registered safe history-delete handler. No history file is
removed directly.

The daily check is called from the existing Telegram polling task, at most once
per 24 hours, and only when the system clock is valid. No new permanent FreeRTOS
task was added. Automatic cleanup is therefore active when the Telegram gateway
is running; manual cleanup remains available from `/sessions`.

## Verification

- ESP-IDF build passes; application partition flashed.
- Web UI typecheck and production build pass.
- Catalog API verified: `last_message_at`, `pinned`, `title_manual`,
  `title_generated`.
- UTF-8 rename and Pin/Unpin verified through the Web API; session public ID did
  not change.
- Automatic title claim verified; in the test environment the title LLM call
  returned an error, so the shortened first-message fallback remained. The
  fallback path is the intended error behavior.
- No existing user sessions were deleted by migration; retention default is 0.
- Live Telegram `/sessions` rendering was not executed because the bot token is
  masked and no disposable Telegram admin chat/token is available.

## Known limitations

- Web UI exposes pin/unpin and delete; cleanup preview/confirmation is currently
  in Telegram `/sessions`, not a separate Web cleanup button.
- Automatic retention is driven by the Telegram poll task; if Telegram is
  disabled, the user must run cleanup manually.
- Old catalog entries created before this change have `last_message_at=0` and
  are deliberately excluded from automatic cleanup.
