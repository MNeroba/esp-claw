# Attachment lifecycle (source-only candidate)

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
backends or remote-only image configurations are rejected. This candidate
targets the configured OpenCode Go OpenAI-compatible path.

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
the live device. Durable ownership and cleanup remain deferred.

## Deliberately deferred

Automatic 24-hour expiry for Web Chat uploads and failed Telegram photos, and
a bulk temporary-file cleanup/save interface require durable ownership and
active-reference tracking across all consumers. They are not enabled in this
candidate: retaining files is safer than deleting an untracked user file or an
attachment still needed by a queued action. Use the existing Files interface
for explicit deletion in the meantime. The Telegram journal is bounded, not
an indefinite archive.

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
