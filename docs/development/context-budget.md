# Estimated context budget

The existing `context_target_tokens` setting is now enforced for production
chat requests (including tool rounds and Web Chat Vision). The default stored
value is 16384; values 4096–131072 are accepted, and 0 disables this extra guard.
This is an estimated total context and response budget, **not an exact provider
token count or a billing cap**. Model-specific context limits still apply.

The preflight walks the existing cJSON tree without allocating another serialized
copy. It counts system instructions, message fields, tool schemas, tool calls
and results, with additional weight for non-ASCII and escaped bytes. Vision
reserves an estimated 2048 tokens per attached image. It limits the requested
output to the remaining estimated budget, preserving lower existing output
caps. If the required context cannot fit with a response reserve, the request
fails before sending HTTP. No history, message or tool result is deleted by
this guard. The separate heap/PSRAM safety checks remain in force.

A rejected long request may still be recorded by the existing conversation
pipeline. Start a new conversation or adjust the target if necessary. The
setting is exposed in Memory / Context Management in both UI languages.
The guard does not implement automatic summarization, model-specific tokenization
or adaptive removal of complete historical turns; those remain separate work.
The legacy summary path is unchanged.

## Host regression

Run from the repository root:

```sh
python3 tools/tests/context_budget/run_tests.py
```

The test exercises the production estimator and parser with cJSON under
ASan/UBSan, including the disabled guard, invalid input, output reserve,
text/tool/image accounting, deep and oversized input, and byte-identical
message serialization before/after. The test passed against the installed
system libcjson. Full firmware linking, frontend build and measurements on
ESP32-S3 remain pending. Regenerate the canonical embedded Web bundle via
the standard frontend build before flashing.
