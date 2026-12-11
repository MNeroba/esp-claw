# Atomic 45-field configuration publication (SEC-03)

Host regression for `app_config_save()` compiling the production
`application/edge_agent/components/app_config/app_config.c` and
`app_config_validate.c` against an in-memory, fault-injecting settings store.
No ESP-IDF, NVS, network or device is involved.

Run from the repository root:

```bash
python3 tools/tests/config_publish_atomicity/run_tests.py
```

Covered behavior:

- the field catalogue has exactly 45 fields and a healthy save publishes all
  of them;
- a commit reported as failed after writes have been applied restores the
  complete previous snapshot;
- a post-commit readback mismatch is detected and rolled back;
- a write failure before commit rolls back using the readable previous
  snapshot;
- if the previous snapshot cannot be read, `app_config_save()` fails closed
  with `ESP_ERR_INVALID_STATE` before writing any key, because no rollback
  source exists. This closes the earlier mixed-image path where an unreadable
  prior snapshot silently disabled rollback.

The fake store keeps the real per-key string contract and injects failures
only through the `settings_store_*` boundary, so the production publication
logic and 45-field table are exercised unchanged. NVS power-loss behavior and
actual flash commit ordering remain device-level residuals.
