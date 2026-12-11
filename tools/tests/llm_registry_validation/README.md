# LLM registry validation (SEC-02 residual)

Host regression for the rule that `llm_backend_type` and
`llm_endpoint_provider` must name an entry that the live LLM registries know
before a configuration save publishes them. It compiles the production
`app_config_validate.c`, `http_server_config_patch.c`, the LLM backend
registry (`claw_llm_backend_custom.c`) and the endpoint provider registry
(`claw_endpoint.c`) under ASan/UBSan. The three backend implementations are
represented by registration getters returning the production IDs, so no HTTP
transport, ESP-IDF build, device or network is involved.

Run from the repository root:

```bash
python3 tools/tests/llm_registry_validation/run_tests.py
```

## Contract

- Syntax is still checked unconditionally by the configuration field table
  (`APP_CONFIG_KIND_IDENTIFIER` for both fields).
- The application installs two live probes with
  `app_config_set_llm_registry_probes()` after the boot snapshot is loaded.
  From then on, `app_config_field_validate()`, `app_config_field_set()` and
  `app_config_validate()` reject a non-empty unknown ID with a static,
  field-specific error: `llm_backend_type: unknown LLM backend type` or
  `llm_endpoint_provider: unknown LLM endpoint provider`. The atomic HTTP
  patch validates the candidate before its single save callback, so a mixed
  valid/unknown body changes nothing.
- Probes are live lookups, not a boot-time snapshot. A custom backend or
  provider registered later is accepted by the next save. An ID is empty
  only when it means "not configured yet" (backend) or the static default
  (provider), so those values skip the existence check.
- With no probes installed (composition root has not reached the call, or
  `app_config_set_llm_registry_probes(NULL)` was called), validation keeps
  the historical syntax-only contract. `app_config_load()` never calls
  validation, so a stored custom ID always loads at boot. The next save fails
  closed until its registration exists; the caller retries after
  registration instead of losing the stored configuration.
- Read-only enumeration lists built-ins first, then custom registrations
  newest-first. Backend IDs: `openai_compatible`, `openai_responses`,
  `anthropic_compatible`. Endpoint providers: `static` at index 0. Matching is
  exact (case-sensitive) in both the registry and the runtime lookup.
  Registry registration and the read-only queries are not synchronized;
  registration belongs to startup before concurrent validation or request
  handling.
- Runtime remains the last line of defense: an unknown backend fails
  `claw_llm_runtime_init()` with `ESP_ERR_NOT_SUPPORTED` and
  `Unknown LLM backend type`; an unknown provider fails with
  `ESP_ERR_NOT_FOUND` and `Unknown LLM endpoint provider`.
  `claw_core_llm_config_ready()` reports the same distinction before a chat
  request.

## Covered cases

- built-in backend/provider enumeration, containment, out-of-range indexes,
  NULL/empty provider aliases and unknown IDs;
- uninitialized registry: syntax-only validation and save compatibility;
- built-in IDs accepted and syntax-valid unknown IDs rejected both through
  direct validation and through the atomic POST helper, with no save call and
  no snapshot mutation;
- late backend/provider registration after an initial rejection, live
  acceptance on the next validation and save, duplicate-registration
  rejection;
- runtime lookup contract: unknown backend/provider lookups fail,
  `claw_endpoint_create()` returns `ESP_ERR_NOT_FOUND`, and a late provider
  can be created and deleted.
