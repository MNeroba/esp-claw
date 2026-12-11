# Lua Storage

Filesystem access through `local storage = require("storage")`.

## API

| Function | Behavior / return value |
| --- | --- |
| `get_root_dir()` | Return the configured writable DATA root path. |
| `join_path(...)` | Join path strings, ignoring empty components and duplicate separators between components. Does not resolve `..` or create directories. |
| `exists(path)` | Return whether the path exists. |
| `stat(path)` | Return `{ type, size, mtime, mode }`, or `nil, err, detail` on failure. |
| `mkdir(path)` | Create a directory; return `true` on success. The path is resolved as described below. |
| `write_file(path, content)` | Stage and publish file contents (including binary strings); return `true` on success or raise a Lua error. The path is resolved as described below. |
| `read_file(path)` | Return file contents as a string. |
| `listdir(path)` | Return entries with `name`, `type`, and, when available, `size`, `mtime`, and `mode`. |
| `remove(path)` | Delete a file or empty directory; return `true` on success. The path is resolved as described below. |
| `remove_tree(path)` | Recursively delete a DATA child path; return `true` if deleted or already missing, or `nil, detail` on failure. The path is resolved as described below. |
| `rename(old_path, new_path)` | Rename or move a path; return `true` on success. Both paths are resolved as described below. |
| `get_free_space()` | Return `{ total, free, used }` in bytes for DATA storage. |

## Path resolution

`mkdir`, `write_file`, `remove`, `remove_tree` and `rename` resolve every path
before touching the filesystem:

- A relative path is anchored at the configured DATA root.
- An absolute path must resolve below the configured DATA root; the root itself
  is not a mutable target.
- Repeated `/`, `.` segments and trailing separators are removed; `..` is
  resolved lexically. A relative path whose `..` would leave DATA is rejected.
- A path that resolves outside DATA (including a sibling that only shares the
  root name prefix) is rejected.
- Backslashes (some FAT path layers treat them as separators), embedded NUL
  bytes, a missing/invalid DATA root, and input or resolved paths of 256 bytes
  or more fail closed.
- The resolved absolute path is used for both the mutation fence and the actual
  filesystem operation. A relative mutation therefore no longer runs relative
  to the process working directory, and mutation targets outside DATA (for
  example `/system/...`) are refused instead of attempted.
- A path that conflicts with a transient attachment pin, a durable
  manifest-tracked attachment, or the attachment manifest itself raises an
  explicit Lua error and leaves the bytes untouched. The manifest self-paths
  remain reserved even while the attachment store is closed.

`exists`, `stat`, `read_file` and `listdir` are read-only and keep their
previous behavior: a relative path is still interpreted by the process working
directory, not DATA. Pass absolute paths built with `get_root_dir()` and
`join_path()`.

## File publication and errors

- Resolve the destination against the configured DATA root; create required parent directories first. A path containing a NUL byte is rejected.
- `write_file()` stages the complete content, checks flush, sync, close and size, then attempts recoverable publication. Use `pcall(storage.write_file, path, content)` to handle errors. It does not truncate the existing file during staging.
- If publication or rollback is uncertain, the adjacent transaction directory (target path plus `.claw-txn`) and recovery files may remain. Do not retry blindly or remove recovery artifacts by suffix alone. Quiesce writers and verify the destination and backup before explicit recovery.
- This is not a storage-wide writer lock or a verified FATFS power-loss guarantee. Raw Lua I/O, other mutation APIs and concurrent scripts must be coordinated separately.

## Removal and errors

- `remove()` raises a Lua error on failure, including missing paths and non-empty directories. Use `pcall(storage.remove, path)` to handle it.
- `remove_tree()` accepts relative paths and normalized absolute descendants of DATA. `.`/`..`, repeated separators and trailing separators are normalized lexically; the DATA root itself and any path that resolves outside DATA are rejected. Resolved paths must be shorter than 256 bytes; directory depth is limited to 16 levels, including the target directory.
- Recursive deletion may be partial on failure. Do not modify the target tree concurrently.
- `detail` returned by `stat()` and `remove_tree()` contains `code`, `errno`, `operation`, `path`, and `message`. `code` can be `ENODEV` when the DATA root is not configured. Invalid arguments may raise Lua errors instead.

## Example

```lua
local storage = require("storage")

local dir = storage.join_path(storage.get_root_dir(), "demo")
local file = storage.join_path(dir, "test.txt")

storage.mkdir(dir)
storage.write_file(file, "hello")
print(storage.read_file(file))
storage.remove(file)
storage.remove(dir)
```
