# Files listing streaming hash regression

The opt-in `GET /api/files?hash=1` listing hashes regular files with a flat
4 KiB buffer and an 8 MiB per-request byte budget. This host test extracts the
production `files_sha256_file()` helper and checks:

* exact SHA-256 for empty, sub-block, block-boundary, >1 MiB and 8 MiB files;
* rejection when the file exceeds the supplied budget;
* rejection for a budget smaller than one read (the old `max_bytes - got`
  underflow path);
* digest equality against Python `hashlib.sha256`.

The mbedTLS SHA-256 API is provided by a host-only OpenSSL EVP shim; it is not
part of the firmware build. Run from the repository root:

```sh
python3 tools/tests/files_hash_budget/run_tests.py
```

Residual: this validates the helper, not HTTP scheduling or FATFS read latency
for an 8 MiB file on the target.
