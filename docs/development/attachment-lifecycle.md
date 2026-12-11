# Attachment lifecycle

Status: partial. Transient Web Chat pins, a bounded durable attachment
ownership manifest with startup reconciliation, read-time identity verification,
bounded temporary-only cleanup and cooperation-side mutation fencing (including
Lua relative mutation paths resolved against DATA) are implemented. Core media
preparation and session-history responses consume the manifest, and Telegram
photos/documents register bounded `owner=telegram` records. Non-cooperating writers and device/FATFS power-loss validation remain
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
  - Lua `storage.write_file`, `storage.remove`, `storage.remove_tree`,
    `storage.rename` and `storage.mkdir` resolve the path against the configured
    DATA root first, then refuse a pinned target (or a pinned descendant for
    tree/rename operations). Relative and absolute spellings are therefore
    fenced identically, and the resolved path is also the path used for the
    filesystem mutation.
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
records=<u32, <= 48>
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

Bounds: 48 records, 208-byte relative path, 32 KiB manifest, 24-byte owner and
80-byte message reference. Capacity was raised from 24 to 48 to widen the
recent window; the on-device budget is one loaded handle, with a
`claw_attachment_manifest_record_t` measured at 424 bytes on the host (no
pointers): 48 x 424 = 20,352 B of record table plus the roughly 180-byte
root/path/counter handle, about 20.1 KiB of internal heap. The production
source asserts a 448-byte per-row and 21 KiB loaded-structure ceiling, so a
target layout change cannot silently exceed the budget. The
worst-case serialized form is 48 x 600 + 76 = 28,876 B, below the unchanged
32 KiB load cap, so no file-format, flash or Kconfig growth is involved. A
host `_Static_assert` in the manifest source ties the record cap to that file
bound, and the focused test writes and reloads a worst-case 48-record manifest
(28,235 B) to prove both directions.

A full table evicts **metadata only**, in this order:

1. the oldest unreferenced temporary WebIM record (`owner=webim`, path below
   `/inbox/webim/`, `temporary=1`, `referenced=0`, oldest `last_seen_ms`);
2. otherwise the oldest accepted (non-temporary) known-owner record.

The attachment file and raw history are never touched. Unknown/ambiguous
owners are never evicted. Every other temporary record (referenced, or a
non-WebIM path) is also retained, so a full table containing only those rows
fails a new add closed with `ESP_ERR_NO_MEM` instead of discarding evidence.
Evicting an unreferenced temporary also removes its only durable cleanup
candidate: the file then stays on DATA as an untracked orphan, because cleanup
never deletes by name or age. Metadata eviction is not cleanup and does not
substitute for the bounded startup TTL pass.

Eviction is loss of ownership evidence, not deletion. The file stays on DATA,
but read-time verification returns `NOT_TRACKED`, the mutation fence no longer
protects the path, cleanup will not consider it, and a later add for that path
can only measure the then-current bytes: a replacement that happened while the
record was absent is no longer detectable. Raw history keeps its path
reference, and a consumer cannot distinguish that file from any other untracked
legacy file. The same evidence loss applies when the manifest is missing or is
quarantined as corrupt, and when a record is explicitly removed by path or
owner reference (for example deleting a Web Chat session). A non-cooperating
writer that replaces tracked bytes does not drop the record: read-time
verification still finds it and reports `CHANGED`. This window behavior is the
reason cleanup never deletes by filename or age and why an unknown owner is
never dropped.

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

### Consumer integration (core media, history, Telegram)

A process-wide attachment store (`claw_utils_attachment_store`) now wraps the
single durable manifest handle with a recursive mutex. The HTTP server owns its
lifecycle: `http_server_init()` opens it, `http_server_stop()` closes it. No
task is created and no DATA is migrated. The store performs bounded file reads
only (manifest object cap, 1 MiB) and keeps the manifest schema unchanged.

- **Core media preparation.** `claw_media_prepare_asset` checks whether a local
  path is tracked. A tracked file that disappeared returns an explicit
  `Attachment is no longer available` result (`ESP_ERR_NOT_FOUND`); a size or
  SHA-256 mismatch returns `Attachment changed since it was accepted`
  (`ESP_ERR_INVALID_STATE`) before Base64. Verification hashes the exact
  in-RAM bytes that will be encoded, so a writer cannot replace tracked content
  between read and encode. Untracked legacy paths keep the previous behavior.
  `claw_media_validate_web_images` also rejects a tracked missing/changed path
  before it is queued again. The transient pin check remains in place for
  active/queued consumers.
- **Session history.** `GET /api/webim/sessions/<id>/messages` parses the
  returned user-message text in memory and adds
  `attachments: [{path,status}]` for `/files/inbox/webim/...` references.
  Status is `available`, `missing`, `changed`, `invalid` or `untracked`. The
  stored history bytes, message text and JSON are never rewritten. References
  are deduplicated across a response and bounded to eight unique paths;
  further references set `attachments_truncated` instead of being dropped
  silently. Assistant messages are not annotated.
- **Telegram.** A successfully downloaded `photo` or `document` is measured and
  recorded with `owner=telegram`, the session as `owner_ref`, the message as
  `message_ref`, and `temporary=1` only for a disposable photo. Core media
  preparation then verifies the exact bytes before photo analysis, and a
  changed file is rejected explicitly. A disposable photo that is removed
  after a successful analysis/journal/handoff also releases its metadata
  record. Voice attachments and objects above the 1 MiB manifest cap remain on
  the legacy untracked path.
- **Mutation predicate.** `claw_attachment_store_check_mutation_absolute()`
  exposes the shared fence under the store lock so Files-style writers can
  conflict with tracked paths and the manifest self-paths without racing the
  manifest owner. It is a predicate only; callers retain their own policy.

The store's history/media verification hashes tracked files at read time. This
is intentionally proportional to the bounded reference count, not a global
writer lock or a power-loss guarantee.

### Mutation fencing and manifest self-protection

`claw_attachment_store_check_mutation_absolute(path, include_descendants)` is
the single decision point for cooperating destructive mutations. A conflict
(all mapped to `ESP_ERR_INVALID_STATE`) is returned for:

- an exact accepted record, matched ASCII case-insensitively after lexical
  normalization because the DATA volume may be FATFS;
- with `include_descendants`, the DATA root or any ancestor directory that
  contains a tracked path (recursive delete/rename);
- the manifest itself: `attachment_manifest.txt`, every `.corrupt[.N]`
  quarantine sibling and every `.claw-txn` transaction sibling (including its
  children), independent of whether any records loaded;
- an absolute path that cannot be normalized or is longer than 255 bytes
  (fail closed).

It is wired into `POST /api/files/upload` (before staging and again before
publication), `DELETE /api/files` (exact and recursive descendants, checked
before `stat`), `POST /api/files/mkdir` (self-paths), `cap_files`
`write_file`/`delete_file`/`copy_file` destination/`move_file` source and
destination, and Lua `storage.write_file`, `storage.remove`,
`storage.remove_tree`, `storage.rename` (both ends) and `storage.mkdir` for
relative and absolute DATA paths.

Lua mutation paths are resolved before either guard is consulted. A relative
path is anchored at the configured DATA root; an absolute path must already
resolve below DATA. Repeated separators, `.`, `..` and trailing separators are
normalized lexically, the DATA root itself is not mutable, and a path that
resolves outside DATA (including a sibling sharing the root name prefix) is
refused. Backslashes, embedded NULs, a missing/invalid root and input or
resolved paths of 256 bytes or more fail closed. The resolved absolute path is used for both
the fence and the filesystem operation, so a relative Lua mutation no longer
runs relative to the process working directory. Read-only `exists`, `stat`,
`read_file` and `listdir` keep the previous relative-path behavior; callers
should pass absolute DATA paths. The manifest self-paths remain reserved while
the store is closed (the pure predicate supplies the self-path fence); tracked
records are unavailable in that window.

Conflicts are explicit: Files returns HTTP 409 with
`{"error":"attachment_manifest_conflict",...}`; cap_files returns
`ESP_ERR_INVALID_STATE` with a message; Lua raises a `write`/`remove`/
`rename`/`mkdir refused` error. Tracked bytes are untouched in every case and a
conflicted upload creates no transaction directory.

Missing or corrupt manifest policy:

- **Missing.** The store opens with zero records and the device is not
  bricked: only the manifest self-paths are fenced and ordinary writes/uploads
  stay allowed.
- **Corrupt/partial.** The rejected file is quarantined and the store stays
  open in a degraded, zero-record state. The manifest path and the quarantine
  copy remain protected, so that evidence cannot be deleted or overwritten
  through these writers. Previously tracked paths cannot be enumerated, so
  they are no longer recognized and a user write can replace them; manifest
  cleanup has no records and deletes no file. This is deliberate: no global
  `/inbox/webim/` lockout and no deletion by name alone.
- **Store closed** (HTTP not started or already stopped). Files fences the
  manifest self-paths from the configured DATA root; Lua resolves DATA and also
  fences those self-paths through the pure predicate, while tracked records are
  unavailable; cap_files has no root and allows the mutation. No production
  writer runs in that window today.

Forgetting a record (session deletion, verified TTL cleanup or bounded metadata
eviction) releases its path from the fence; the file itself is still removed
only by the existing verified cleanup rules. The fence is a predicate before
publication, not a global writer lock: a non-cooperating writer, an evicted
record or an 8.3/non-ASCII alias outside ASCII folding can still change bytes,
after which read-time verification reports the explicit unavailable/changed
state. Lua path resolution is lexical and does not follow symlinks; the device
DATA filesystems expose none, and the host suite rejects symlinked ancestors for
recursive deletion.

### Verified by host tests

`python3 tools/tests/attachment_manifest/run_tests.py --sanitize` compiles the
real manifest module and the real staged publication helper, linking OpenSSL for
streaming SHA-256. It covers atomic save/load, interrupted-publication refusal,
corrupt/partial quarantine, restart reconciliation retention, same-path
replacement, unknown-owner retention, TTL selection, dry-run/deletion limits and
bounded-table eviction. `python3 tools/tests/attachment_pins/run_tests.py
--sanitize` still checks the pin registry plus syntax of the modified Files/Web
Chat HTTP units. `python3 tools/tests/attachment_consumers/run_tests.py
--sanitize` compiles the real process-wide store, mutation fence, core media
pipeline and history annotator; it covers tracked/untracked/changed/missing
media, the locked mutation predicate, batch acceptance, Telegram-owned identity
across a store reopen and the bounded read-time history projection.
`python3 tools/tests/attachment_mutation_fence/run_tests.py --sanitize`
compiles the real predicate, store/manifest, pin registry, pinned files and the
extracted Files/cap_files handlers; it covers exact/descendant/boundary/case/
self-path conflicts, release after forgetting, missing and corrupt manifest
policy, and byte preservation for Files upload/delete/recursive-delete/mkdir and
cap_files write/delete/copy/move. The same runner now compiles the repository's
vendored Lua 5.4 sources and executes the real `lua_module_storage.c` through a
Lua state: relative/absolute normalization, traversal and prefix-boundary
rejection, DATA root self-path rejection, overlong/NUL/backslash failures,
manifest self-paths while the store is open and closed, tracked and pinned
relative paths, and exact byte preservation. No ESP-IDF build, device run or
FATFS power-loss test was performed.

### Remaining gates (not covered by this slice)

- **History projection bounds.** History annotations are computed on every
  Web Chat history read and hashed only for tracked references, at most eight
  unique references per response. A page above that bound sets
  `attachments_truncated`; a client must not treat the remaining messages as
  verified. Raw history remains unannotated, so the projection depends on the
  current manifest (a quarantined/evicted record becomes `untracked`, not a
  proven-available attachment). Other readers (for example Telegram history or
  a core context replay) still see the original text; consuming a path through
  `inspect_image` is verified by the media pipeline, but merely rendering the
  path does not imply identity.
- **Mutation fencing boundaries.** Cooperating Files, cap_files and relative or
  absolute Lua writers are fenced. Non-cooperating libc/VFS writers, evicted
  records and 8.3/non-ASCII aliases outside ASCII folding are not. A racing
  writer that starts before the check can still publish; read-time verification
  then reports a conflict instead of silently accepting it. Lua path resolution
  is lexical; read-only Lua functions still use the process working directory
  for relative paths. The durable manifest fence folds ASCII case, but the
  transient pin registry matches the resolved path exactly, so a FATFS
  case-only alias is not proven for a pin outside the manifest records.
- **Telegram attachments.** Photos and documents up to the 1 MiB manifest
  object cap are recorded and verified before photo analysis, but voice input,
  larger files and the STT reader remain untracked. Tracking is best-effort
  when the store is unavailable or its manifest is degraded; in that case the
  pre-existing untracked analysis path is used and must not be described as
  verified. The journal and disposable-photo removal rules are unchanged.
- **Direct writers.** Other libc/VFS writers, startup recovery, package
  installation and diagnostic writers are not fenced. Only cooperating HTTP and
  capability mutations are guarded.
- **Race windows.** Pin acquisition is atomic with respect to the registry, not
  with the filesystem. A writer that starts before a pin appears can still
  publish; read-time verification then reports a conflict rather than silently
  processing different bytes. Recursive-delete tree checks and the
  upload-check/commit window are best-effort conflicts, not a global writer
  lock.
- **Durable manifest scope.** The manifest is bounded to 48 Web Chat/Telegram
  records and is metadata, not an archive. Older accepted records can have their
  metadata evicted when full; the files and raw history remain, but those paths
  become `NOT_TRACKED` and are no longer identity-checked or mutation-fenced
  (see the eviction/evidence-loss rules above). Web Chat, Telegram
  photos/documents, core media and history reads use it; retry receipts, voice
  and other producers do not. There is still no bulk cleanup UI and no cleanup
  outside the startup trigger. If the manifest itself is corrupt and
  quarantined, its records are unavailable for verification until an operator
  restores or rebuilds them; the quarantine copy is retained. Cooperating
  Files/cap_files/Lua writers use the shared fence to protect the manifest
  self-path; a non-cooperating writer can still remove it, after which a
  missing manifest loads as empty and never deletes attachment files but prior
  identity records are lost.
- **Files API root deletion.** A recursive DATA-root delete now conflicts in the
  Files API because the manifest self-path lies below it (even with the store
  closed), and a tracked descendant conflicts regardless of record count. A
  non-recursive delete of an empty root (no manifest file, no records) is still
  handled by the broader Files API hardening, not this slice.

Validation for the pin slice: `python3 tools/tests/attachment_pins/run_tests.py
--sanitize` (pin acquire/release/limit, identity conflict, stopped-by-pin
capability mutations, core release helper and host syntax checks of the
modified HTTP/cap_files/agent-loop units) and the existing
`components/claw_modules/claw_endpoint/test_host` media-pipeline suite. The
durable-manifest slice adds
`python3 tools/tests/attachment_manifest/run_tests.py --sanitize`; the consumer
slice adds `python3 tools/tests/attachment_consumers/run_tests.py --sanitize`;
the mutation-fencing slice adds
`python3 tools/tests/attachment_mutation_fence/run_tests.py --sanitize`, which
also executes the real Lua storage module through the vendored interpreter.
No ESP-IDF build, FATFS power-loss test or device run was performed; IDF is not
installed in the host environment.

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
