# Configuration field validation (SEC-02)

Host regression for the single configuration field catalogue and validation
contract shared by the HTTP `POST /api/config` handler (also used by the setup
wizard) and the runtime save paths. It compiles the production
`app_config_validate.c`, `http_server_config_patch.c`,
`http_server_json_body.c`, `http_server_secrets.c` and the real MCP policy
parser under ASan/UBSan. No ESP-IDF build, device, network, NVS or DATA is
involved.

Run from the repository root:

```bash
python3 tools/tests/config_field_validation/run_tests.py
```

Covered behavior:

- 45-field table completeness: unique API and NVS names, documented group,
  buffer-fitting defaults, and every default accepted by its own rule and by
  whole-snapshot validation;
- one invalid value per field, rejected both per field and through
  `app_config_validate()` with the offending field named;
- numeric ranges, enum domains, boolean spellings, CSV token lists, host
  allowlists, URLs, POSIX/IANA timezones, Telegram admin IDs and bot tokens,
  secret length/ASCII bounds, and the LED indicator parser contract;
- UTF-8 boundaries: truncated, overlong, surrogate and out-of-range sequences,
  and values that would split a multi-byte character at the buffer limit;
- mixed valid/invalid bodies, unknown keys, non-string values, non-object
  roots rejected by the shared object-root reader, empty bodies, duplicate keys
  and decoded `\u0000` rejection;
- atomic POST behavior: a rejected body never calls the save callback, a save
  failure leaves the caller's snapshot unchanged, and a valid full wizard
  payload is saved exactly once;
- `********` secret placeholder keep and explicit empty-string clear.

The live LLM backend/endpoint-provider registry probes are installed by the
composition root; their built-in, unknown, late-registered and
uninitialized-registry contract is covered separately by
`tools/tests/llm_registry_validation/run_tests.py`.
