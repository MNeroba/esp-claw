# FATFS corrupted directory entries — audit and containment

Device: ESP32-S3 N16R8, `http://192.168.8.207`
Build audited: `Dec  8 2026 17:25:14`, commit `585f57c4` plus the FATFS changes
in this document (`git_dirty: true`), app partition only.
Filesystem: DATA `storage` partition, `0xcaa000`, size `0x300000` (3 MiB),
FAT12 over ESP-IDF Wear Levelling, 4096-byte sectors/clusters.
Final combined image after later memory-optimization changes: 3 306 624 B;
frontend 211 624 B gzip.

## 1. Backup before any filesystem work

The DATA partition was dumped before the audit changes:

| Artifact | Path | Size | SHA-256 |
| --- | --- | ---: | --- |
| Raw DATA storage (WL + FAT) | `/Users/mneroba/EspClawBackups/esp-claw-data-storage-2026-12-08.bin` | 3 145 728 B | `e588e8e34c27d772cfe6ff24155a1239ab2763d8b9dba467c809a5fdb1dd8b8c` |
| Extracted FAT12 image | `/Users/mneroba/EspClawBackups/esp-claw-data-fat-2026-12-08.img` | 3 104 768 B | `010fce729059e7204d4047da71c50e99c43fa46e7f0716cd488894399a6f175c` |

The FAT image was produced from the raw dump with the ESP-IDF-supported
`remove_wl()` function:

```bash
PYTHONPATH=$IDF_PATH/components/fatfs python - <<'PY'
from wl_fatfsgen import remove_wl
raw = open('esp-claw-data-storage-2026-12-08.bin', 'rb').read()
open('esp-claw-data-fat-2026-12-08.img', 'wb').write(remove_wl(raw))
PY
```

This is the only sound way to inspect the filesystem offline: running `fsck.fat`
directly on the raw partition is invalid because Wear Levelling remaps sectors.

## 2. Observed directory

`/api/files?path=/automations/state` on the device returns:

- 1 valid accessible entry: `at_1796723352000_000.json`, 145 B;
- `invalid_count: 128`, `inaccessible_count: 0`;
- a compact `problem` descriptor, not 128 entry objects.

The default JSON response is 376 bytes. The pre-optimization response was
24 305 bytes with 128 invalid objects. Details are now loaded from
`/api/files/problems?path=/automations/state&offset=0&limit=20` (maximum 50),
with `name_hex`, `encoding_lossy`, `stat_ok`, `stat_errno`, `stat_is_dir`,
`stat_size`, `error`, `total`, `offset`, `limit` and `has_more`.

With the previous `CONFIG_FATFS_API_ENCODING_ANSI_OEM` build the raw `d_name`
bytes were returned (before the UTF-8 switch):

```text
ff ff ff ff ff ff ff ff 2e ff ff ff
ff ff ff ff ff fd ff ff 2e ff ff ff
ff ff ff ff ff ff ff ff 2e ff ef ff
```

All 128 names have the same pattern: mostly `0xFF`, a `0x2E` inserted by FATFS
between the 8.3 base and extension, length 12. The first byte is never `0x00`
(end of directory) or `0xE5` (deleted), so FATFS exposes them; `attr` is `0xFF`
and the start cluster is `0xFFFF`.

`stat()` (the VFS implementation is backed by FATFS `f_stat`) was called with
the raw bytes without using the result for actions:

- `ENOENT` (errno 2) for 127 entries;
- `EINVAL` (errno 22) for 1 entry;
- `stat_ok: false` for all 128.

The old API's `is_dir: true, size: -1` was an artifact of the same invalid
directory slot; the entries are not usable directories. The current API reports
`is_dir: false`, empty path, no size and `actions disabled`.

## 3. Offline FAT12 verification

`fsck.fat 4.2`, read-only pass on the extracted image:

```bash
/opt/homebrew/Cellar/dosfstools/4.2/sbin/fsck.fat -vn esp-claw-data-fat-2026-12-08.img
```

Key output:

```text
4096 bytes per logical sector
4096 bytes per cluster
2 FATs, 12 bit entries
751 data clusters
/automations/STATE
  Has a large number of bad entries. (128/129)
  Not dropping it in auto-mode.
/automations/STATE/        .   
  Directory has non-zero size. Fixing it.
/automations/STATE/        .   
  Start cluster beyond limit (65535 > 752). Truncating file.
...
Checking for unused clusters.
Reclaimed 3 unused clusters (12288 bytes).
Leaving filesystem unchanged.
esp-claw-data-fat-2026-12-08.img: 200 files, 102/751 clusters
```

The FAT12 directory cluster for `STATE` contains 128 slots with first byte
`0xFF`, `ATTR=0xFF`, start cluster `0xFFFF` (one `0xFB`/`0xFD`/`0xFE` bit
variation). This is an erased/never-initialized directory cluster exposed as
8.3 entries, not a set of files or folders. The valid `.json` file is in the
same logical state area but in a separate valid cluster/entry.

The raw node is exactly one 4096-byte cluster (128 × 32-byte entries), matching
the 4 KiB FAT cluster size. This is a metadata/directory-chain corruption, not a
display-only encoding problem.

## 4. UTF-8 / LFN / code page

Before this audit the device used:

```text
CONFIG_FATFS_LFN_HEAP=y
CONFIG_FATFS_MAX_LFN=255
CONFIG_FATFS_CODEPAGE=437
CONFIG_FATFS_API_ENCODING_ANSI_OEM=y
```

The corrupt bytes are not a valid UTF-8 string and are not a valid Unicode LFN;
they are raw erased-cluster bytes. Changing only the display encoding cannot
repair them.

The API was switched to:

```text
CONFIG_FATFS_API_ENCODING_UTF_8=y
# CONFIG_FATFS_API_ENCODING_ANSI_OEM is not set
```

and the same change was added to `sdkconfig.defaults`.

With UTF-8 API the VFS converts the unrepresentable byte sequence to `?`
(`name_hex` becomes `3f`). The API marks it with `encoding_lossy: true` and
still treats it as invalid; it is never used to build a path. The raw bytes above
were captured before this switch and are preserved in this report.

Unicode regression checks after the switch (all passed): ASCII, Cyrillic
(`тест.txt`), Latvian diacritics (`latviešu-ēūī.txt`), `café.txt`, and an
80-character long name could be created, listed, downloaded and deleted. A path
containing invalid UTF-8 (`%FF`) is rejected with HTTP 400.

## 5. File API and Web UI fixes

`http_server_files_api.c` now:

- validates names as strict UTF-8; rejects overlongs, surrogates, control bytes
  and the VFS lossy `?`/U+FFFD representation;
- returns `invalid_name`, `name_hex` (when available), `encoding_lossy`, `stat_ok`,
  `stat_errno`, `stat_is_dir`, `stat_size`, and empty `path` for bad slots;
- returns `invalid_count` and `inaccessible_count`;
- never calls `stat`/open/delete using a converted or truncated name for normal
  operations;
- marks unknown/lossy/inaccessible entries as not actionable;
- decodes `%xx` in `/files/...` paths before validation and serving, so Unicode
  and space-containing downloads work; `+` is not treated as a space in paths;
- rejects paths with invalid UTF-8, control characters or backslashes.

`cap_files.c` applies the same strict UTF-8/path validation before invoking VFS
operations used by agent tools.

The Files page shows a localized warning and total count:

> Некорректное имя или повреждённая запись файловой системы

> Некорректных или повреждённых записей: 128

Invalid rows are hidden behind “Показать повреждённые записи” by default; the
first 20 come from the paginated problem endpoint, with “Load more damaged
entries”. They show no Folder/File type, no size, no Open/Download/Delete — only
the warning, the lossy-encoding note and a disabled-actions label. The valid
state file remains downloadable; normal directories use the separate 100/200
pagination path.

Screenshots:

- [collapsed state](../screenshots/fatfs-audit/files-invalid-collapsed-1440-ru.png)
- [expanded damaged entries](../screenshots/fatfs-audit/files-invalid-expanded-1440-ru.png)

## 6. Panic relationship

Available serial logs contain two real panics:

- `/tmp/auto_crash.log` (09:55): stack overflow in `httpd`;
- `/tmp/auto_run2.log` (10:07): stack overflow in `automation`, immediately after
  a failed state-file write.

Both predate the Web UI 2.0 baseline and have backtraces. The `Panic` reset reason
seen in the 15:15 System Status screenshot belongs to the intermediate
`15:05:19` build; that boot's serial log/backtrace was not retained. The current
`17:25:14` build reports `Power on` after app-only flashing and has not panicked
during the checks.

The corruption is in `/automations/state`, the same directory the old automation
task was writing when it overflowed; an interrupted directory update is a
plausible mechanism. The available evidence does **not** prove that the old panic
caused this exact cluster damage, and no cause is asserted without a backtrace.
It is also not a UTF-8 conversion bug: `stat` fails and the raw slots are bad.

## 7. Safe recovery proposal (not executed on the device)

The corrupt entries are still present. They were not deleted, renamed or
repaired automatically. No format, erase_flash, NVS, SYSTEM or partition-table
change was made.

`fsck.fat -a` is **not** a safe blind repair here. On a copy of the extracted
image it deleted `STATE` directories and reduced the tree from 203 to 75 files:

```text
/automations/STATE/        .    Start does point to root directory. Deleting dir.
/automations/STATE/   ²    .    Start does point to root directory. Deleting dir.
fat-repair-test2.img: 75 files, 105/751 clusters
```

A safe, staged recovery:

1. Keep both raw and extracted-image backups immutable; verify their SHA-256.
2. Export the valid DATA tree/logical files (including the one valid state JSON)
   and verify sizes/hashes. Do not rely only on the raw image for selective
   recovery.
3. Work only on a **copy** of the FAT image. Inspect the `STATE` directory slots
   and FAT12 chain. Preserve the valid LFN/SFN entries and the valid file data;
   either terminate the directory at the first truly unused slot after moving
   valid entries, or rebuild the directory chain.
4. Alternatively build a fresh FAT12 image from the verified exported tree with
   the ESP-IDF `fatfsgen.py` + `wl_fatfsgen.py`, then compare every restored file
   hash.
5. Run `fsck.fat -vn` on the repaired copy and confirm no “bad entries/start
   cluster beyond limit” reports remain. Check `/automations/state` via a test
   mount before touching the device.
6. Only after a second full DATA backup, write the repaired storage partition.
   Re-verify `/api/files`, automations, settings and memory; do not touch NVS or
   the partition table.

Because the corruption includes directory metadata and the FAT chain, deleting
individual rows through the Web UI or running `fsck -a` is unsafe. A fresh DATA
image or a reviewed offline FAT repair is the reliable path; both preserve valid
files and avoid formatting the current filesystem.

## 8. Checks

| Check | Result |
| --- | --- |
| Raw DATA backup | 3 MiB, SHA-256 recorded |
| WL extraction | pass, FAT12 image SHA-256 recorded |
| `fsck.fat -vn` | 128/129 bad STATE entries, start clusters > limit |
| `stat()` invalid entries | ENOENT ×127, EINVAL ×1 |
| Raw bytes | 0xFF cluster slots, not UTF-8 and not real names |
| `readdir` | 129 entries, 128 bad |
| UTF-8 API | Cyrillic/Latvian/café/long/ASCII create/list/download/delete pass |
| Invalid UTF-8 path | HTTP 400 |
| UI count/warning | 128, localized |
| Actions on invalid rows | none; valid file still downloadable |
| Existing non-ASCII DATA names | none found, migration safe |
| Repair executed | no |

## 9. Limitations

- The 128 corrupt entries remain on the device and are contained, not repaired.
- Raw name bytes are lost under UTF-8 VFS conversion (`3f`); the pre-switch hex
  capture is the authoritative record.
- Offline fsck requires the WL extraction step; a raw partition dump cannot be
  checked directly.
- `fsck.fat -a` on a copy deleted directories and valid files; it must not be
  used as an automatic repair.
- The Panic backtrace for the intermediate build is unavailable; no causal claim
  is made.
