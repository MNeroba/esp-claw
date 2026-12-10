# Telegram host tests

## Localization IDs and unchanged RU/EN text

```bash
python3 run_i18n_tests.py --cjson-dir "$IDF_PATH/components/json/cJSON"
```

This compiles the complete production localization module with its real internal
header. The expected table is the unchanged `cap_im_tg_i18n_strings.inc` from
commit `c9aa25adce39aeba15e938cb5309487ff00a819b`, frozen in
`fixtures/i18n_c9aa25a.inc` and checked by SHA-256. It is not regenerated from the
table being tested. Every one of the 497 baseline ID mappings and both language
strings must match the baseline byte for byte, including printf placeholders,
precision, escaped percent signs, newlines and UTF-8 bytes. Four AUTO-06
additions are appended after the frozen baseline and checked explicitly in
`test_i18n.c`; they do not change any historical ID or text.

The tests also cover negative/out-of-range IDs, EN fallback for unknown
language value, stable read-only string pointers, string/signed/unsigned/mixed
formatting, exact-fit and truncated outputs, zero-sized and NULL buffers.
The same ASan/UBSan and warnings-as-errors settings as the other runners apply.

Production lookup uses an immutable `{en, ru}` table indexed by a private enum,
without a key string, linear search or heap allocation. IDs are generated from
the same X-macro list as the translations and are local to the build: they must
never be persisted or used in commands, callbacks or external APIs. Transport,
progress and ingress mocks use enum names only as test markers; history and this
parity test exercise the actual translations.

## HTTP transport reliability

The runner compiles the complete production `cap_im_tg_http.c` and Markdown
renderer, replacing only platform includes with host stubs. HTTP responses and
delays are scripted: no Telegram API or network request is performed.

```bash
python3 run_http_transport_tests.py --cjson-dir "$IDF_PATH/components/json/cJSON"
```

Requires a C compiler, Python 3 and cJSON sources. The build enables AddressSanitizer,
UndefinedBehaviorSanitizer and compiler warnings as errors. Under an executor
that prevents LeakSanitizer from operating through ptrace, use
`ASAN_OPTIONS=detect_leaks=0` for that run and report the limitation.

The assertions cover:

- 2xx requires a valid JSON response with `ok: true`;
- retry only after HTTP 429 with Telegram `ok: false`, `error_code: 429` and a
  positive integer `parameters.retry_after` no greater than two seconds;
- at most one retry of the same serialized API request, with HTTP resources
  released before the bounded wait;
- no automatic retry after timeout, transport failure, 5xx, oversized response,
  malformed JSON, missing/invalid delay or a longer flood-control delay;
- a plain-text chunk failure stops the sequence and cannot be masked by a later
  successful chunk;
- confirmed HTTP 400 entity rejection permits a plain-text fallback for that
  HTML chunk only; ambiguous failures never trigger fallback or full-answer replay.

The response policy follows Telegram's
[ResponseParameters](https://core.telegram.org/bots/api#responseparameters).
Longer rate limits return failure promptly. There is no global sleep gate,
background resend queue, multipart upload retry or live delivery test here.

## Progress, Stop and captured sessions

```bash
python3 run_progress_session_tests.py --cjson-dir "$IDF_PATH/components/json/cJSON"
```

This compiles the complete progress implementation and extracts the production
Stop handler, final-answer handler, router session-binding helpers and input
validators. Platform tasks, diagnostics, session lookup and network delivery
are scripted. The same sanitizer and compiler settings apply.

Covered cases include exact-request Stop; old message, wrong chat, stale ID and
reboot-reused ID rejection before Core cancellation; no Stop for another
session or image preprocessing; updating Stop when the active request changes;
generation changes while a progress send/edit is in flight; rejecting late
photo labels/finish from an older generation in the same session; and final
answers preserving newer queued/running progress. Router cases reject deleted
aliases and mismatched chat/agent/channel, reject an old public session ID after
the same alias/internal ID is deleted and recreated, preserve a captured alias
after the current selection changes, copy its ID before freeing JSON metadata, and keep
custom non-chat routing policies. These are host simulations, not device or
live Telegram checks.

## Markdown renderer

```bash
cc -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror test_markdown.c ../src/cap_im_tg_markdown.c -o /tmp/test_markdown
/tmp/test_markdown
```

The renderer tests cover escaping, balanced tags, text limits and splitting of
Russian, Latvian and non-BMP characters.

## Persisted-history actions and confirmation dispatch

```bash
python3 run_history_tests.py --cjson-dir "$IDF_PATH/components/json/cJSON"
```

The runner compiles production history actions, keyboards and RU/EN strings,
plus the actual registry/confirmation functions extracted without changing their
bodies. Session storage and delivery are fixtures. It covers a complete 40,000-byte
Russian prompt, switching sessions before confirmation, the real `cfm:<token>`
callback, single-use/expired/evicted receipts, stale Continue, failed persistence
with identical old answer text, modified/deleted sources and busy sessions.
Resend tests verify large answers and saved failure notes, delivery-state errors
and zero agent submissions. Disabled quick actions perform zero history reads
on completion. Returned history strings transfer ownership without a second
full-text allocation.

## Automation draft confirmation callback (AUTO-06)

```bash
python3 run_automation_callback_tests.py
```

This extracts the production `auto:ok|no|pg` callback and its argument parsers.
Localization, interactive delivery and Automation Manager confirmation/discard
are scripted. It covers honest Cancel results (success, expired, missing,
owner mismatch, and discard I/O failure), Confirm result mapping (success,
expired, mismatch, creation failure), approval-carrying callback syntax and
page-offset validation. The tests exercise deterministic host branches, not a
live Telegram request.

## Attachment ingress and Reply context

```bash
python3 run_ingress_tests.py --cjson-dir "$IDF_PATH/components/json/cJSON"
```

This compiles the actual extracted ingress helpers with mocked queue, storage
and capability boundaries. It checks session capture before enqueue and
alias switching, explicit image context, deleted/foreign session rejection,
same-chat/forwarded/caption replies, UTF-8 quote boundaries and an untruncated
5,999-byte new message. Invalid message ids, queue exhaustion, failed publication
and sequential allocation failures are covered. An allocation ledger checks
cleanup even when the host prevents LeakSanitizer from running.

## Context export and help buffer lifetimes

Run from the repository root after resolving the firmware's managed dependencies:

```bash
python3 components/claw_capabilities/cap_im_platform/test_host/run_context_memory_tests.py \
  --cjson-dir application/edge_agent/managed_components/espressif__cjson/cJSON
```

This extracts the current Markdown export and help handlers without rewriting
their bodies, then compares them with the original functions frozen from
`7ae79bcaff0826cfe4f2677993ddb9bb524cd48e`. The fixture is checked by SHA-256;
expected output is not rebuilt from the current handlers. Both paths use the
real production RU/EN localization module and cJSON, with scripted history and
delivery boundaries. No session files or Telegram requests are used.

The checks cover empty/missing message arrays, absent/non-string content,
mixed roles, empty strings, RU/EN text, UTF-8, alias sanitization, exact-fit
and overflowing 240 KiB documents, unchanged truncation, saturating byte counts,
page errors, absent pages, text allocation failure, send/close failures,
help category filters, unavailable commands and every help allocation failure.

An allocation ledger tracks both real cJSON allocations and handler buffers,
and requires balanced cleanup on every path. Small exports allocate exactly
their output length plus one byte; the two-message fixtures need 123 bytes in
EN or 180 bytes in RU instead of 245,760. Help preserves the exact output and
allocation sizes but releases 12,544 temporary bytes before the reply call.
The ledger remains active when the host requires `ASAN_OPTIONS=detect_leaks=0`;
the runner itself retains normal sanitizer defaults.

All six runners use ASan/UBSan and warnings as errors. They exercise deterministic
host scenarios, not real FreeRTOS scheduling, Telegram delivery, Wi-Fi or hardware
heap/stack measurements.

The cJSON-using runners compile the vendored `cJSON.c` as a separate object. On
macOS only that object is compiled with `-Wno-deprecated-declarations`, because
the SDK headers deprecate `sprintf(3)`; the Telegram production code and test
sources remain under `-Werror`. The context/help export test constructs its
multi-message fixture through a named constant rather than adjacent string
literals inside the page array initializer.
