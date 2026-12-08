# Web UI 2.1 — targeted polish

Baseline: `1b7c7871`. This pass keeps the Web UI 2.0 architecture and fixes the
remaining correctness and usability gaps listed in the 2.1 brief.

## Memory editor

`MemoryPage.tsx` now uses per-path operation tokens in addition to the dirty
baseline check:

- **Discard + Refresh actually refreshes.** After the user confirms discard, the
  current text becomes the new baseline and the request is allowed to replace
  it. Previously the still-dirty buffer caused every response to be skipped.
- **Edits made while the request is in flight survive.** A response is applied
  only if the editor is still clean and the request is still the newest one for
  that path.
- **Missing-file branch is guarded.** A directory refresh cannot clear text typed
  while the listing request was running.
- **Save uses the submitted snapshot.** The exact text sent to the device becomes
  the baseline after a successful save; edits typed during the save stay dirty.
- **Stale responses are ignored.** Loads and saves carry per-path tokens; a newer
  operation invalidates the older response. Unmount also invalidates responses.

Verified in a real browser with throttled requests: discard+refresh removed a
local marker, an edit made during a slow refresh survived and stayed dirty, and
an edit made during a slow save stayed dirty while the device received only the
submitted snapshot. The test files were restored afterwards.

## Automations

- The actions column has a fixed `6.5rem` width and enough room for Run/Stop plus
  the overflow trigger. At 1440 px the last action button ends at 1394 px while
  the table ends at 1402 px; no cell clipping.
- The table switches to cards by **container** width at 1020 px. At 1024 px the
  cards are shown; at 1440 px the table is shown.
- Mobile shows four compact KPI cards (Total, Scheduled, Running, Queued) and a
  localized Show more/less control for Paused, Failed and Next run.
- New automation is in the page header, above the KPI block, and works from any
  tab. It focuses the Tasks tab and opens the editor.
- Technical automation IDs were removed from table rows and mobile cards. The
  editor shows the ID with a Copy action instead.

Screenshots: [1440](screenshots/web-ui-2.1/automations-1440-ru.png),
[1024](screenshots/web-ui-2.1/automations-1024-ru.png),
[390 collapsed](screenshots/web-ui-2.1/automations-390-ru.png),
[390 expanded](screenshots/web-ui-2.1/automations-390-kpi-expanded-ru.png).

## Web Chat

- A queued request cannot be removed safely with the current Core/Session Manager
  API (the request is already in the FreeRTOS request queue). The UI therefore
  shows a disabled “Queued” state instead of a Stop button that is guaranteed to
  return 409. Stop is only offered for an in-flight request; it still targets one
  session.
- Core failure/cancellation notes are no longer rendered as normal LLM answers.
  `parseSystemNote()` maps the persisted note to a localized system notice
  (cancelled / timeout / failed), keeps the technical reason in a collapsible
  detail block, and uses the correct semantic role.
- The header no longer repeats Agent status; the top bar keeps the single global
  agent indicator. The model is hidden from the top bar on the Chat route and
  remains the single model control in the dialog header.
- Global model changes are blocked while any agent request is active. The LLM
  settings SavePanel is disabled with an explanatory note; the chat model control
  uses the same status check.
- The Chat model menu shows the active model and the saved configuration
  separately and states that a restart is required to apply a saved LLM change.

Screenshot: [localized system notice](screenshots/web-ui-2.1/chat-system-notice-1440-ru.png).

## LLM Settings

- Provider selector replaces the preset button row; Custom opens the advanced
  endpoint/compatibility fields.
- One searchable model field combines the editable Model ID and the provider
  catalog via a datalist. Manual IDs remain valid; the catalog is loaded on demand.
- Reasoning effort, max output tokens and request timeout (seconds, converted to
  the device's milliseconds) are in the main form. Timeout units are explicit.
- A compact configured/verified capabilities strip distinguishes user switches
  from results measured by the device. The detailed diagnostics panel remains
  available.
- Active model, saved model, unsaved edits and pending restart are shown
  separately. Backend, endpoint, auth and compatibility parameters remain under
  Additional settings.
- SavePanel is sticky and states that saved LLM configuration requires a restart.
- Removed an eager `createMemo` TDZ bug that left the page at “Loading…” when the
  provider helpers were initialized after the memo ran; the page now loads its
  config group and renders.

Screenshots: [1440](screenshots/web-ui-2.1/llm-settings-1440-ru.png),
[390](screenshots/web-ui-2.1/llm-settings-390-ru.png).

## Skills catalog

- Read-only detail dialog with full summary, source, availability, capability
  groups, file path and SKILL.md body.
- New `/api/skills/content?id=…` reads the expanded document through the existing
  skill registry (`claw_skill_read_catalog_document`), so the browser does not get
  raw filesystem access to SYSTEM and no publication/edit path was added.
- Copy copies the document body (or the summary while content is unavailable).
- Screenshot: [app_creator detail](screenshots/web-ui-2.1/skill-detail-1440-ru.png).

## Panic reset reason

Available serial logs contain two earlier stack-overflow panics:

- `/tmp/auto_crash.log` (09:55): stack overflow in `httpd`;
- `/tmp/auto_run2.log` (10:07): stack overflow in `automation`.

Both are from the earlier automation work, before the Web UI 2.0 baseline, and
both have explicit backtraces. The `Panic` reset reason seen in the 15:15 System
Status screenshot belongs to the intermediate `15:05:19` build; there is no
retained serial log/backtrace for that reset. The current build (`16:28:45`,
commit `1b7c7871` plus working-tree changes) reports `reset_reason: Power on`
after a controlled flash and has not panicked in the checks below.

Conclusion: the observed Panic was on an intermediate build, not the current
final image; the root cause cannot be asserted without the missing backtrace.
No diagnostic subsystem was added solely for this check.

## Checks

| Check | Result |
| --- | --- |
| `pnpm typecheck` | pass |
| `pnpm build` | pass, 209 803 B gzip |
| `idf.py build` | pass |
| App-only flash `0x520000` | pass, hash verified |
| Memory discard + refresh | pass (browser, real device) |
| Memory edit during refresh | pass, dirty preserved |
| Memory snapshot save / edit during save | pass; device held snapshot only |
| Automations actions clipping | pass at 1440; last button inside table |
| Automations 1024 container switch | pass, cards |
| Mobile KPI collapse + show more | pass |
| Header create button | pass, opens editor without scrolling KPIs |
| Chat system notes | localized, not rendered as LLM answers |
| Chat queued request | Stop hidden; disabled Queued state |
| Global model lock | LLM Save disabled + busy note while agent active |
| Skills detail + SKILL.md | pass, 2940-byte document |
| Russian/Latvian/Unicode file names | covered by the separate FATFS audit |
| Page overflow (checked routes) | 0 px |

## Resources

| Item | Baseline 1b7c7871 | 2.1 | Δ |
| --- | ---: | ---: | ---: |
| Firmware | 3 290 928 B | 3 296 176 B | +5 248 B |
| Frontend gzip | 205 008 B | 209 803 B | +4 795 B |
| Internal RAM free | 173 931 B | 174 051 B | +120 B |
| PSRAM free | 4 678 216 B | 4 676 368 B | −1 848 B |
| DATA free | 2 723 840 B | 2 723 840 B | 0 B |
| Permanent tasks | 23 | 23 | 0 |

No DATA format, `erase_flash`, NVS, partition table or SYSTEM changes were made.
Test automations were removed; the memory test files were restored.

## Limitations

- Queued chat requests cannot be cancelled; the UI no longer offers a button that
  would fail with 409.
- System notices recognize the current Core text format; an unknown reason stays
  visible as technical detail.
- SKILL.md detail includes the frontmatter block as stored on disk.
- LLM model catalogs are available only for the providers that expose a catalog
  to the browser; other providers use manual Model ID.
- The Panic backtrace for the intermediate build was not retained; no cause is
  claimed.
- During targeted Memory race tests the test harness addressed the third editor
  by index and inadvertently overwrote `identity.md`. It was temporarily
  restored from the on-device recovery seed (309 B). The user then supplied the
  original Identity Card; with explicit approval it was restored at 1026 B,
  SHA-256 `7e1cf62029f7baebe0c8696fc992baf6bf925bd963fa12c09cf30bfe6bb7f990`.
  `soul.md` and `user.md` were restored/untouched. All other 57 accessible user
  files were verified unchanged by before/after logical exports.
