# DATA backup and offline recovery

This is the first stage of Backup & Restore. It works with the existing
authenticated Web file API; no firmware change, new device task, SDK or
third-party Python package is required. Run the Python 3 tool on a computer
on the same trusted LAN, not on ESP32.

## Back up

Pause scheduled writes/automations and do not chat or edit files during the
operation. The tool refuses a busy agent, stale status, unmounted DATA,
invalid/inaccessible directory entries, incomplete pagination and changed
files. It uses the existing challenge/proof login; the administrator password
is prompted without echo. It does not retrieve the configuration API, copy NVS,
or issue file mutations. HTTP is not encrypted; use a trusted network.

```bash
python3 tools/data_backup.py backup http://esp-claw.local esp-claw-data.zip
python3 tools/data_backup.py verify esp-claw-data.zip
```

All files are downloaded sequentially. Every file's actual size and SHA-256
are recorded in manifest.json; the directory tree, sampled agent state and
all file hashes are checked again. The resulting ZIP is read and verified
before success is reported. This **is not an atomic filesystem snapshot**:
the device has no global maintenance/write barrier yet. The user must quiesce
writers. A failed operation does not leave a successful-looking archive and
an existing output archive is never overwritten.

If the full backup encounters damaged FATFS entries, do not repair or delete
them to make the backup pass. Create an explicitly scoped backup of readable
top-level directories instead:

```bash
python3 tools/data_backup.py backup http://esp-claw.local memory-sessions.zip --only /memory --only /sessions
```

Use directory names actually present on the device. A scoped backup records
its exact scope; it is not a full DATA backup. It still validates the root
and all selected subtrees. Empty directories are retained. The utility
rejects ambiguous/unsafe or nonportable paths instead of changing their names,
and applies the current 256-byte URI path limit, 8192-entry and 16 MiB host
safety limits.

Keep backups private: DATA itself may contain personal files, conversation
history or secrets. ZIP integrity checks detect corruption, not malicious
replacement of the whole unsigned archive. Store the archive on a trusted
computer; preserve an independent raw Flash backup for NVS and disaster
recovery under the existing installation instructions.

## Selective offline restore

```bash
python3 tools/data_backup.py restore esp-claw-data.zip recovered-data --only /memory --only /sessions
```

Omit --only to recover the entire archive scope. The destination must be
a new local directory. All archive members, manifest paths, sizes and hashes
are checked before creating it. Extraction verifies hashes again, never
overwrites an existing destination, and rejects duplicate, unexpected, special,
or traversal members. Restore complete logical groups together (e.g. session
catalog/history/index and memory files), not just an index file.

This operation prepares files **on the computer only**. Do not copy the files
into a running DATA filesystem as a bulk restore: the current upload API
can truncate a destination before the transfer completes, and memory, session
and automation writers may hold their own state. Device restore requires the
maintenance barrier, validated staging, free-space preflight, commit/recovery
protocol and cache reload described in the next-stage roadmap. No format,
erase, partition changes, recovery image, NVS reset or live overwrite is
performed by this utility.

## Plan and prepare a complete recovery tree (stage 2a)

The separate host tool `tools/data_restore.py` combines a verified **full
current DATA backup** with selected whole top-level roots from a recovery
archive. Everything outside the selected roots is preserved from the current
backup. Within a selected root, current-only entries are removed from the
proposed recovery tree; review the explicit add/remove/replace lists before
preparing it. Use complete dependent roots (including referenced attachments
when appropriate). The tool checks archive integrity and path consistency,
not application-level reference integrity.

Use the actual usable FATFS capacity reported by the target, not the raw
partition size. The following capacity and allocation unit are examples;
verify them for the device. Estimated allocation includes file clusters,
directories and long filename entries. It is not a proof that a generated
filesystem image will fit.

```bash
python3 tools/data_restore.py plan current.zip older.zip --only /memory --usable-bytes 3000000 > review.json
# Review the entire plan, including changes, estimated space and plan_id.
python3 tools/data_restore.py prepare current.zip older.zip recovered --only /memory --usable-bytes 3000000 --plan-id REVIEWED_ID
python3 tools/data_restore.py verify recovered
python3 tools/data_restore.py inventory current.zip
```

Replace REVIEWED_ID with the exact plan_id. The prepare step recalculates the
plan and refuses a changed plan, insufficient estimated capacity or existing
destination. It verifies the complete materialized tree again and writes a
completion record outside the recovered DATA directory. Both input archives
remain unchanged. Explicit `--all` instead of `--only` requires a full recovery
archive. The inventory reports file counts and bytes by root/inbox subgroup;
it does not infer deletion eligibility.

This is **offline preparation only**. It creates no flash image, does not
write the device, and does not provide a maintenance barrier or transactional
live restore. NVS is outside its scope. Archive and plan digests detect
accidental changes, not malicious substitution of unsigned files.

Run the additional 16 host tests with:

```bash
python3 -m unittest discover -s tools/tests -p test_data_restore.py -v
```

The tests cover verified input, whole-root replacement, explicit full recovery,
capacity estimates, conflicts, changed plans, failed output, corrupt/missing/
extra files, symlinks, completion records and read-only inventory. The tested
new Python blobs match the checked-in files; the local harness used the exact
relevant validation helpers from the existing backup tool. No board was accessed.

## Validation

```bash
python3 -m unittest discover -s tools/tests -p test_data_backup.py -v
```

17 host tests pass against a local HTTP server implementing the actual
challenge/proof, cookie, status and paginated file API contract. Coverage
includes UTF-8/binary/empty files and empty directories, pagination, scoped
backup, changed same-size content, truncated reads, busy/damaged DATA,
redirects, path collisions/traversal, duplicate JSON and ZIP members,
manifest/hash mismatch and non-overwriting recovery. The checked-in Python
blobs match the tested files. The physical board was not accessed.
