# Attachment lifecycle

Status: partial. Transient Web Chat pins, a bounded durable Web Chat ownership
manifest with startup reconciliation, read-time identity verification and
bounded temporary-only cleanup are implemented. Telegram/core/Lua ownership,
destructive mutation fencing and device/FATFS power-loss validation remain
deferred.

## Web Chat Vision

The browser uploads a raster file to the existing Web Chat inbox. The session
send endpoint validates the reference, resolves it using the configured DATA
root, validates file size and magic bytes, and queues the original text and
structured attachment metadata. The OpenAI-compatible backend adds text and
image_url content blocks to the active user message; the existing history and
tool flow are retained. The Base64 data is request-local, not written to the
session history. The legacy /files/inbox/webim/ references remain usable by
inspect_image and the rebuilt frontend displays previews.

Limits: up to four files; each is subject to the model's limit (never above
512 KiB), with a conservative **512 KiB combined raw-file cap**. The runtime
checks the existing memory budget before preparing images. Unsupported
backends or remote-only image configurations are rejected. The path uses the
configured OpenAI-compatible backend; OpenCode Go is the reference provider.

## Telegram

Ordinary PhotoSize uploads are temporary; image documents and voice attachments
keep their existing storage semantics. After successful Vision analysis, the
attachment worker records the selected file_id, file_unique_id when available,
session/message identifiers and analysis in a bounded eight-slot JSON journal.
Each record is capped at 24 KiB. Only a successful journal write plus successful
text event handoff permits removal of that worker's freshly downloaded photo.
Neither the Telegram bot token nor the download URL is written to the journal.
Errors preserve the local photo. Replying to the original Telegram photo with
text downloads its appropriate PhotoSize again through getFile.

As of STO-01.4, the downloader stages data in an exclusive adjacent transaction
directory (target path plus `.claw-txn`); the final attachment name is published
only after a complete nonempty HTTP 200 and checked file publication. Existing
destinations are refused. A size-limit overflow aborts its owned stage and
permits the existing smaller-PhotoSize fallback; transport or filesystem errors
do not enable that fallback. Uncertain publication or cleanup can leave
transaction files for explicit recovery. Never remove them automatically based
on their name. This is not a verified FATFS power-loss guarantee or protection
against all other DATA writers. No directory-wide automatic deletion, migration
or format is performed. Existing images are untouched.

## Offline inventory

After creating a verified DATA backup, run
`python3 tools/data_restore.py inventory esp-claw-data.zip` on the computer.
It reports file counts and byte totals by top-level root and inbox subgroup.
It does not classify an attachment as temporary from its name or path, and
returns no automatic deletion candidates. The report does not scan or change
the live device. The on-device durable manifest described below is not consulted
by the offline inventory; that export remains a read-only observation.

## Transient attachment pins (STO-03 slice)

An accepted Web Chat image is now protected while it is queued or active. The
session send endpoint acquires a transient, in-RAM pin for every resolved
`inbox/webim/` path before validating, queueing and caching the accepted
receipt. A pin binds the absolute path to the file's size and SHA-256 at
acceptance time; it is not a durable ownership record and it writes no DATA
metadata.

```
accept -> pin(path, size, sha256) -> validate -> queue
       -> media preparation re-reads and verifies the same bytes -> Base64
       -> request terminal (success/error/cancel) -> release
```

Semantics:

- **Bounded and volatile.** Up to 16 paths, each up to 255 characters, may be
  pinned at once; a larger file than 1 MiB is refused before hashing. The
  registry is 4.75 KiB (4864 bytes) of static RAM and starts no task. Pins do not
  survive reboot, but neither does the in-RAM request queue.
- **Shared references.** Acquiring the same path with identical bytes adds one
  reference; acquiring it with different bytes returns a conflict instead of
  adopting the replacement. Release is reference-counted.
- **Read-time verification.** `claw_media_prepare_asset` verifies the exact
  bytes it read before Base64-encoding them, so a writer cannot swap the file
  between validation and consumption without an explicit conflict. Unpinned
  local media (Lua Vision and Telegram readers) keeps its existing behavior.
- **Mutation conflicts.** While a path is pinned:
  - `POST /api/files/upload` returns `409 file_pinned` at request start and
    again immediately before publishing;
  - `DELETE /api/files` returns `409 file_pinned` for the file itself and for a
    recursive directory that contains a pinned file;
  - `cap_files` `write_file`/`delete_file`/`copy_file` (destination) and
    `move_file` (source or destination) return an explicit error and leave the
    bytes untouched;
  - Lua `storage.write_file`, `storage.remove`, `storage.remove_tree` and
    `storage.rename` refuse an absolute DATA path that is pinned (or contains a
    pinned descendant for tree/rename operations). Relative Lua paths are not
    resolved by the pin check and remain outside this guard.
- **Ownership transfer.** A successful post transfers pin ownership to the
  queued Agent Core request. That request releases the pins only at its
  terminal boundary (worker completion, cancel, shutdown/destroy); a failed
  enqueue keeps ownership with the HTTP handler, which releases immediately.
  Unknown or corrupt request metadata retains the pins instead of guessing.
- **Fail closed.** A full registry returns `503 busy_or_full`; a changed or
  missing file returns an explicit `404`/`409` error. No path is silently
  unpinned to make room.

## Durable attachment manifest (STO-03 follow-up)

A bounded, versioned manifest now records accepted Web Chat attachment
identities under DATA:

```
<DATA>/attachment_manifest.txt
```

It is a regular file, not NVS. The first line is `CLAW-ATTACH-MANIFEST/1`; the
rest is a line-oriented schema:

```
generation=<u32>
records=<u32, <= 24>
record
path=/inbox/webim/<leaf>        (DATA-relative, leading '/')
size=<u64, 1 .. 1 MiB>
sha256=<64 lowercase hex>
owner=webim                     (free-form bounded string; unknown retained)
owner_ref=<bounded session reference>
message_ref=<bounded client message reference>
created_at_ms=<i64>
last_seen_ms=<i64>
temporary=0|1
referenced=0|1
endrecord
...
endmanifest
```

Bounds: 24 records, 208-byte relative path, 32 KiB manifest, 24-byte owner and
80-byte message reference. A full table evicts **metadata only** for the oldest
positively owned accepted record (or an unreferenced temporary first); the
attachment file and raw history are never touched. Unknown/ambiguous owners are
never evicted and make a full table fail closed instead.

Publication uses the shared staged file transaction helper
(`claw_utils_file_txn_*`) and a generation number. A stale unresolved
transaction blocks replacement and leaves the previous manifest readable
(`ESP_ERR_INVALID_STATE`). A corrupt, partial, oversized or unknown-version
manifest is never adopted field by field: it is moved aside to
`attachment_manifest.txt.corrupt` (or `.corrupt.N`) and the handle starts empty.
If quarantine itself fails, the handle becomes read-only and refuses to
overwrite the bytes.

The HTTP server loads and reconciles the manifest in `http_server_init()`, before
handlers start. Reconciliation only stats records and reports
available/missing/changed/unknown-owner; it never writes, deletes or drops a
record. A positively owned record left as `temporary=1, referenced=1` by an
interrupted queue-acceptance promotion is promoted to accepted at startup,
because its file may already be represented in history; the file is retained and
unknown owners are left untouched. Startup also previews a bounded cleanup
batch, then performs at most two verified deletions. No permanent task is
started.

Web Chat acceptance flow:

```
pin(path, size, sha256)
  -> manifest add(path, size, sha256, owner=webim, session, message, temporary, referenced)
  -> save (fail closed)
  -> validate / queue
  -> success: mark accepted (referenced, not temporary) + save
  -> failure: mark temporary unreferenced + save, then release pins
```

The manifest records are metadata only and never replace raw history text or the
transient pin registry. Deleting a Web Chat session removes only that session's
positive manifest records; attachment files remain. A `/files/inbox/webim/...`
read now hashes tracked files and returns an explicit `404 attachment_unavailable`,
`409 attachment_identity_changed` or `409 attachment_identity_invalid` instead of
serving replacement bytes as the accepted image. Untracked legacy paths keep the
old behavior.

Cleanup is deliberately narrow: only records that are `owner=webim`,
`temporary=1`, `referenced=0`, older than 24 hours, under `/inbox/webim/`, and
whose current size and SHA-256 still match are unlinked. Missing, changed,
referenced, permanent and unknown-owner records are retained. The cleanup API
supports a dry-run preview and a caller-supplied deletion limit. Nothing is
deleted by filename, directory or age alone, and no unreferenced file is a
candidate without a manifest record.

### Verified by host tests

`python3 tools/tests/attachment_manifest/run_tests.py --sanitize` compiles the
real manifest module and the real staged publication helper, linking OpenSSL for
streaming SHA-256. It covers atomic save/load, interrupted-publication refusal,
corrupt/partial quarantine, restart reconciliation retention, same-path
replacement, unknown-owner retention, TTL selection, dry-run/deletion limits and
bounded-table eviction. `python3 tools/tests/attachment_pins/run_tests.py
--sanitize` still checks the pin registry plus syntax of the modified Files/Web
Chat HTTP units. No ESP-IDF build, device run or FATFS power-loss test was
performed.

### Remaining gates (not covered by this slice)

- **History text and inspect_image.** Session history still stores plain
  `/files/inbox/webim/...` references. The Files download endpoint verifies
  tracked paths at read time, but `inspect_image`/core media preparation does not
  consult the manifest, so a replaced path can still be consumed there. The
  history JSON is not annotated with attachment status; a future slice should
  add a bounded read-time status projection without rewriting raw history.
- **Manifest-aware mutation fencing.** The manifest does not yet block Files
  API, cap_files or Lua writes/deletes of tracked paths. Only transient pins
  fence active consumers; accepted history attachments can be replaced or
  removed, after which read-time verification reports an explicit unavailable
  state rather than preserving the old bytes.
- **Relative Lua storage paths.** Absolute DATA paths are checked against the
  pin registry by `storage.write_file`, `storage.remove`, `storage.remove_tree`
  and `storage.rename`, but relative paths are not resolved and can still reach
  a pinned file. They must be routed through the same canonical resolver.
- **Telegram attachments.** The Telegram download/journal/photo-cleanup path
  does not pin its own files and does not consume Web Chat `image_input`. It is
  unchanged; the existing narrow cleanup safeguard must be preserved when
  ownership is extended to it.
- **Direct writers.** Other libc/VFS writers, startup recovery, package
  installation and diagnostic writers are not fenced. Only cooperating HTTP and
  capability mutations are guarded.
- **Race windows.** Pin acquisition is atomic with respect to the registry, not
  with the filesystem. A writer that starts before a pin appears can still
  publish; read-time verification then reports a conflict rather than silently
  processing different bytes. Recursive-delete tree checks and the
  upload-check/commit window are best-effort conflicts, not a global writer
  lock.
- **Durable manifest scope.** The manifest is bounded to 24 Web Chat records and
  is metadata, not an archive. Older accepted records can have their metadata
  evicted when full; the files and raw history remain. Telegram, core media,
  retry receipts and other producers do not use it yet. There is still no bulk
  cleanup UI and no cleanup outside the startup trigger. If the manifest itself
  is corrupt and quarantined, its records are unavailable for verification until
  an operator restores or rebuilds them; the quarantine copy is retained. The
  manifest file is not yet protected from Files API deletion/overwrite; a missing
  manifest loads as empty and never deletes attachment files, but prior identity
  records are lost.
- **Files API root deletion.** Deleting the DATA root itself is still accepted
  when nothing is pinned. Managed-root exclusion belongs to the broader Files
  API hardening, not this slice.

Validation for the pin slice: `python3 tools/tests/attachment_pins/run_tests.py
--sanitize` (pin acquire/release/limit, identity conflict, stopped-by-pin
capability mutations, core release helper and host syntax checks of the
modified HTTP/cap_files/agent-loop units) and the existing
`components/claw_modules/claw_endpoint/test_host` media-pipeline suite. The
durable-manifest slice adds
`python3 tools/tests/attachment_manifest/run_tests.py --sanitize`. No ESP-IDF
build, FATFS power-loss test or device run was performed; IDF is not installed
in the host environment.

## Deliberately deferred

Automatic expiry for accepted/history Web Chat uploads, expired retry receipts
and failed Telegram photos remains disabled. Those objects can still be needed
by a retry, a reply or an already-persisted message, and ownership/reference
tracking is not yet uniform across consumers. Only the narrow temporary,
unreferenced, positively owned Web Chat path described above is collected. A
bulk cleanup/save interface also remains deferred; use the existing Files
interface for explicit deletion. The Telegram journal is bounded, not an
indefinite archive.

## Verification on the target

Rebuild the frontend before building firmware; the checked-in gzip is unchanged.
Run typecheck and ESP-IDF build, then verify on the board:
- ordinary text chat, attachment-only message, text plus image, two images
  inside the total cap, retry/reload previews;
- unsupported format, missing file, excessive combined size, disabled vision;
- Telegram ordinary photo success, reply reanalysis, failure preservation,
  image document preservation, unchanged existing files;
- model/tool follow-up, boot stability, heap and free DATA.

The hardware and full build were not available during this change. Local
isolated helper checks do not replace the target validation.
