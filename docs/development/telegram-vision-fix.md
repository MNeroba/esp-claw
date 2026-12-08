# Telegram photo → inspect_image fix

## Root cause

`cap_im_tg_call_cap()` built a `claw_cap_call_context_t` with only
`caller/channel/chat_id`. It left `core` and `session_id` null.
`cap_llm_inspect_execute()` requires `ctx->core`, so every Telegram photo
analysis ended at `ESP_ERR_INVALID_STATE` after the file had already been
saved.

## Changes

- `cap_im_tg_call_cap()` now supplies:
  - `claw_agent_mgr_get_root_core()` as `core`;
  - the current Telegram chat session resolved through
    `cap_im_tg_current_session()` / `claw_session_mgr_resolve_chat_session_id()`
    as `session_id`.
  This also gives other Telegram capability calls the correct core/session
  context.
- `cap_llm_inspect_execute()` now rejects a missing session explicitly instead
  of passing a null session to the media pipeline.
- Telegram photo path:
  - passes the caption as the analysis instruction, falling back to the
    existing “describe this image” prompt when empty;
  - preflights Core and session and shows localized specific errors;
  - starts Telegram Live Progress with the real label “Analyzing image” and
    finishes/deletes it through the existing progress mechanism;
  - uses an 8192-byte analysis output and reports `ESP_ERR_INVALID_SIZE`
    explicitly if the capability result does not fit. The published message is
    allocated to the exact result size instead of a fixed 1024/1200-byte crop;
  - if the capability returns an error, maps timeout / too-large / core /
    session to localized messages instead of only `ESP_ERR_INVALID_STATE`.
- The generic `attachment_saved` event is now published **after** the
  specialized path. For photos that were actually handed to `inspect_image`,
  the analysis/error response is the user-visible result, so the redundant
  “File received from telegram” default rule is not emitted. Files and voice
  keep the previous event behavior; Event Router rule files were not modified.
- Vision still uses the existing capability registry, root Core, Session
  Manager, media pipeline, memory reservation and runtime auth checks.

## Verification

- `idf.py build` passes.
- Application partition flashed.
- No Scheduler, user data, model settings or Event Router rule files changed.
- Live photo delivery through Telegram was **not executed**: the bot token is
  masked in the device API and there is no disposable Telegram chat/token
  available. The code path was verified by inspection/build; a real photo must
  be sent by the administrator to complete the end-to-end check.

## Known limitations

- The final provider-dependent image analysis text still depends on the
  configured vision model.
- If vision is unavailable, the existing “vision off” reply remains and the
  generic attachment event still fires because no auto-analysis occurred.
- A capability result larger than 8192 bytes is rejected with a localized
  “too large” error rather than being truncated.
