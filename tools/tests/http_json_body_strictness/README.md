# HTTP JSON request-body strictness (SEC-01)

Host regression for the strict request-body admission used by HTTP mutation
endpoints. It compiles the production pure-C validator
`application/edge_agent/components/http_server/http_server_json_body.c` with
the bundled cJSON source under ASan/UBSan. The common parser and the
authentication/automation request-body readers all call this validator. No
ESP-IDF build, device, network, NVS or DATA is involved.

Run from the repository root:

```bash
python3 tools/tests/http_json_body_strictness/run_tests.py
```

Covered behavior:

- ordinary object-root mutation payloads (nested objects/arrays, escaped
  strings, literal UTF-8, escaped Unicode, empty objects and whitespace) are
  accepted;
- the common mutation readers require an object root: array, string, number,
  boolean and `null` roots are rejected before a handler can consume a tree,
  including arrays whose elements are objects;
- the explicit `HTTP_SERVER_JSON_ROOT_ARRAY` and `HTTP_SERVER_JSON_ROOT_ANY`
  modes preserve deliberate non-object parsing for a future non-mutation
  caller; no current HTTP mutation reader uses them;
- duplicate keys are rejected at the root and recursively in objects nested in
  objects or arrays (including under the explicit ARRAY/ANY modes), including
  differently escaped spellings of the same decoded key;
- trailing documents, embedded NULs, incomplete/malformed input and trailing
  non-JSON bytes are rejected in every root mode;
- rejection leaves `*out_root == NULL`, so no handler can consume a partially
  accepted tree;
- exactly `HTTP_SERVER_JSON_MAX_BODY` bytes are accepted and one byte more is
  rejected before parsing.

Add `--no-sanitize` to build without ASan/UBSan. The test depends only on the
repository's vendored cJSON at
`application/edge_agent/managed_components/espressif__cjson/cJSON`.
