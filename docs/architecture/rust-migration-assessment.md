# Rust migration assessment — ESP-Claw agent runtime

Baseline: commit `8d1fc7a1be2b` (`v0.1.0-278-g8d1fc7a1-dirty`), ESP-IDF 5.5.3,
target `esp32s3`, board `esp32_s3_n16r8` (16 MB flash, 8 MB octal PSRAM,
`application/edge_agent/sdkconfig:569`, `:592`, `:1626`).

This document is an audit of the C runtime, not a migration plan and not a
proposal to rewrite anything today. It answers two questions: where does the
current implementation do avoidable work, and where would a Rust core plug in
without dragging FreeRTOS and ESP-IDF across the boundary.

---

## 1. Scope and method

### What was read

| Area | Files |
| --- | --- |
| Architecture rules | `AGENTS.md`, `.agents/design.md`, `.agents/gotchas.md` |
| Agent core | all of `components/claw_modules/claw_core/src/` and `include/`, including `llm/`, `llm/backends/` (4 backends), `llm/media/` |
| Memory | `claw_memory.c`, `_session.c`, `_storage.c`, `_extract.c`, `_profile.c`, `_lightweight.c`, `_utils.c`, `_cap.c`, `claw_memory_internal.h` |
| Manager | `claw_agent_mgr.c`, `claw_session_mgr.c`, `claw_session_catalog.c` (structure and lifecycle paths) |
| Eventing | `claw_event_router.c` (dispatch path, publishing, action execution), `claw_event.c`, headers |
| Transport | `claw_http.c`, `claw_llm_http_transport.c`, `claw_endpoint.c`, `claw_endpoint_static.c` |
| Capabilities | `claw_cap.c` (registry, tool JSON, dispatch), `cap_llm_inspect`, `cap_web_search`/`cap_files` CMake and registration |
| Wiring | `components/common/app_claw/app_claw.c`, `app_capabilities.c`, module `CMakeLists.txt` files, `application/edge_agent/main/main.c`, `sdkconfig.defaults`, generated `sdkconfig`, `partitions_16MB.csv` |
| Reference data | `docs/development/ram-psram-accounting.md` (PSRAM layout of this exact board), `docs/development/diagnostics-stabilization-progress.md` (image-size baseline) |

### What was not done

* **No runtime profiling on hardware.** No board was attached; nothing in this
  document is a measured cycle count or a measured heap watermark. Every
  quantity is either read from a file, derived from the code path, or computed
  from a configuration value (flash size, buffer sizes, iteration limits). When
  a number is an estimate, it is labelled as one and the derivation is shown.
* **No `idf.py build`, no flash, no serial logs.** The only build artifact used
  is the existing `application/edge_agent/build/edge_agent.bin`
  (3 027 408 bytes, matching `docs/development/diagnostics-stabilization-progress.md`)
  and the generated `sdkconfig`.
* Concurrency in `claw_session_mgr.c` / `claw_session_catalog.c` was read for
  structure only; per-function races there were not audited.
* Lua modules, the HTTP config server, board manager and the Lua capability
  runtime are outside scope except where they call into the audited seams.

Other agents were editing C files concurrently during this audit. Findings are
based on structure and on the call paths below; line numbers refer to the state
of the files when read. Where a claim depends on a single line that may be in
flux, the surrounding function is cited as well.

---

## 2. Module inventory

### 2.1 `claw_core` — agent loop, context assembly, LLM runtime

**Responsibility.** Owns the per-agent worker task: dequeue a request, gate it,
collect context providers, build a provider-neutral request, call the LLM,
validate and execute tool calls through `call_cap`, persist records, publish the
response. Public API in `include/claw_core.h`.

**Public surface** (`claw_core.h`): `claw_core_create/start/stop/destroy`,
`claw_core_post_message` (inbox-or-new-run decision, `:234`),
`claw_core_start_run`, `claw_core_receive[_for]`, `claw_core_cancel_*`,
`claw_core_add_context_provider`, `claw_core_add_completion_observer`,
`claw_core_update_llm_config`, `claw_core_get_diagnostics`. All callbacks are
plain C function pointers with a `void *user_ctx` (`:106`–`:151`).

**Instance model.** The only true object in the audited set: `struct
claw_core_state` (`claw_core_internal.h:89`) holds task handle, three mutexes,
two queues, provider array, LLM config and runtime. Two instances exist only
when subagents are spawned (`claw_manager`, `CLAW_AGENT_MGR_MAX_AGENTS = 1 + 3`,
`claw_agent_mgr.c:20`–`:25`).

**IDF/FreeRTOS dependencies.**

| Symbol | Where | Note |
| --- | --- | --- |
| `xQueueCreate`, `xQueueReceive`, `xQueueSend` | `claw_core.c:129`–`:130`, `claw_core_agent_loop.c:153`, `claw_core_messages.c:204` | request/response queues |
| `xSemaphoreCreateMutex`, `Take/Give` | `claw_core.c:131`–`:133` | `inflight_lock` guards restartable loop state, `llm_lock` serializes runtime init/chat, `response_lock` guards the pending-response list |
| `xTaskCreatePinnedToCoreWithCaps` | `claw_task.c:99` | stack placed in PSRAM (`stack_policy = CLAW_TASK_STACK_PREFER_PSRAM`, `claw_core.c:237`) |
| `vTaskDelay`, `xTaskGetTickCount` | `claw_core.c:270`–`:272`, `claw_core_messages.c:270` | stop polling, timeouts |
| `esp_timer_get_time` | `claw_llm_runtime.c:76`, `:137`, `:453` | deadlines and duration |
| `heap_caps_get_free_size(MALLOC_CAP_SPIRAM)` | `claw_llm_runtime.c:454`, `:468`–`:469` | PSRAM watermark per LLM call |
| `taskENTER_CRITICAL` + `portMUX_TYPE` | `claw_llm_runtime.c:35`, `:86`–`:89`, `:144`–`:217` | global diagnostics counters |
| `esp_err_t` | everywhere | public error type |

**Allocation ownership.** Strings handed back by providers (`claw_core_context_t.content`)
are owned by the core and freed with `free()` (`claw_core_context.c:568`, `:26`);
tool output is returned by `call_cap` as a heap string owned by the core
(`claw_core_context.c:279`–`:289`) and freed at `:321`. Responses handed to the
caller are owned by the caller and release with `claw_core_response_free`.
Because ownership is "malloc/free, implied by convention", every implementer of
a callback must use the same allocator; this is stated only in comments.

**Threading.** One worker task per core; ingress is callable from any task
(HTTP server, event router, scheduler, IM capability). Restartable state
(`agent_loop_phase`, `inflight_request_id`, `run_inbox`) is behind
`inflight_lock`; the agent loop mutates it under the same lock. `llm_lock` is
held across the *entire* HTTP call (`claw_core_llm.c:236`–`:245`), so
`claw_core_update_llm_config` and media inference block for the duration of an
LLM request — including the 120 s default timeout (`claw_llm_runtime.c:17`).

### 2.2 `claw_core/llm` — backend runtime and transports

**Responsibility.** `claw_llm_runtime.c` resolves a backend registration by
string id (`claw_llm_backend_custom.c:66`), creates an endpoint provider
instance, and dispatches `chat`/`infer_media` through a vtable
(`claw_llm_runtime.h:13`–`:33`). Backends: `openai_compatible`, `openai_responses`,
`anthropic`, plus a runtime-registration path for third-party backends
(`claw_llm_backend_custom.c:84`).

**IDF dependencies.** `esp_http_client`, `esp_crt_bundle`, `mbedtls` (SHA-256 for
the OpenCode session header, base64 for media), `esp_timer`, `heap_caps`,
`freertos`.

**Ownership.** `claw_llm_response_t` (`claw_llm_types.h:108`) owns five strings
and a tool-call array; freed by `claw_llm_response_free` (`claw_llm_runtime.c:558`).
HTTP responses own one `body` buffer (`claw_llm_types.h:170`), freed by
`claw_llm_http_response_free`.

**Threading.** The runtime is not internally locked; `claw_core` serializes it
with `llm_lock`. Diagnostics counters are global statics per scope
(`claw_llm_runtime.c:38`) — process-wide, not per instance, so two agent cores
share them.

### 2.3 `claw_memory` — session history and long-term memory

**Responsibility.** Append-only session log with a side index
(`claw_memory_session.c:1392`), compaction at a 150 KB limit
(`claw_memory_internal.h:28`, `claw_memory_session.c:1806`), long-term item store
with a keyword index (`claw_memory_storage.c:39`), three profile documents, an
optional LLM-backed memory extractor (`claw_memory_extract.c:607`), and four
context providers plus the persist/gate/stage-note callbacks.

**Public surface.** `claw_memory.h`: item CRUD, `claw_memory_recall`,
`claw_memory_read_session_messages`, `claw_memory_load_session_history_json`,
and the four `claw_core_context_provider_t` externs (`:109`–`:112`).

**Allocation ownership.** Singleton (`s_memory`, module statics); all returns are
heap strings or caller-provided structs. `claw_memory_item_t` is a fixed
~560-byte value type (`claw_memory.h:46`–`:58`), 128 items max
(`claw_memory_internal.h:25`).

**Threading.** Recursive mutex `history_lock` around every session read/write
(`claw_memory_session.c:2112`–`:2119`); a second task for async extraction
(`claw_memory_session.c:273`); global job list `s_async_extract` and
`s_pending_summaries` (`claw_memory_session.c:65`–`:67`).

**IDF dependencies.** `fopen/fread/fwrite/fseek` on FATFS (17 files in the
audited modules call `fopen`, 32 across `components/`), `xSemaphoreCreateRecursiveMutex`,
`xQueueCreate`, `xTaskCreate`, `esp_timer`/`time()`, `cJSON`.

### 2.4 `claw_manager` — agent and session lifecycle

**Responsibility.** Owns up to 4 `claw_core` instances (root + 3 subagents),
their system prompts, provider lists and session mapping; exposes post/spawn/
close/delete and session listing.

**IDF dependencies.** `xSemaphoreCreateRecursiveMutex` (`claw_agent_mgr.c:432`),
`freertos` task APIs indirectly through `claw_core`, `opendir/readdir`
(`claw_session_mgr.c:1444`), `esp_random` (`claw_session_catalog.c`).

**Ownership/threading.** Module singleton `s_mgr` with a recursive mutex; every
mutation (`create/destroy` core) happens under it, and core creation includes
`claw_core_start` (`claw_agent_mgr.c:630`), i.e. task creation, while holding it.

### 2.5 `claw_event_router` — declarative event dispatch

**Responsibility.** Loads `router_rules.json`, matches events, executes actions
(capability call, agent run, script, message, emit, drop), tracks a fixed-size
pending table for cancellation, and routes outbound messages through registered
bindings.

**IDF dependencies.** `xQueueCreateWithCaps`, `xSemaphoreCreateMutex`, task,
`esp_timer`/`time()`, FATFS via `fopen` on the rules file.

**Threading — the important part.** `claw_event_router_process_event` takes the
router mutex at `claw_event_router.c:2322` and keeps it while executing rule
actions (`:2390`–`:2402`), which include capability calls (`:1821`) and agent
submission with a 1 s timeout (`:1907`). Only the default-agent fallback
releases the lock first (`:2423`–`:2425`). So an event that runs a slow
capability serializes all other event processing and any rule reload.

### 2.6 `claw_cap` — capability registry and tool exposure

**Responsibility.** Registry of `claw_cap_descriptor_t` (id, description,
`input_schema_json`, lifecycle, `execute`), LLM visibility policy, and the
provider that exposes tools to the model.

**Call contract** (`claw_cap.h:84`–`:87`):
`execute(input_json, ctx, char *output, size_t output_size)` — the callee writes
into a caller-provided buffer; no allocation is returned. `claw_cap_call_from_core`
pre-allocates `CLAW_CAP_CORE_OUTPUT_SIZE` = 32 KB per call
(`claw_cap.c:30`–`:31`, `:464`), PSRAM-preferred, zeroed, and returns it to the
core even when the output is a few dozen bytes.

**Threading.** Registry mutex around lookup and `active_calls` accounting
(`claw_cap.c:1861`–`:1906`); `execute` runs outside the lock.

### 2.7 `claw_endpoint` — credential/URL resolution

**Responsibility.** Provider registry (`static` built-in, `:26`), per-request
`acquire` returning an owned URL + headers (`claw_endpoint.h:82`), `report` for
401-driven retry, and a shared deadline object (`claw_endpoint.h:62`–`:66`).

This module is the cleanest boundary in the codebase: it has no HTTP dependency,
it is host-testable (a complete fake IDF is vendored under
`components/claw_modules/claw_endpoint/test_host/`, including stub
`esp_http_client.h`, `esp_heap_caps.h`, `freertos/*` and `mbedtls/base64.h`), and
its ownership rules are documented in the header.

**Threading.** `acquire/report` are documented as concurrently callable
(`claw_endpoint.h:98`); the provider list is unsynchronized and documented as
startup-only (`:116`–`:118`).

### 2.8 `claw_http` — request execution

**Responsibility.** 108 lines: open, write the body in a loop with
`esp_http_client_write`, fetch headers, read the response in **128-byte stack
chunks** (`claw_http.c:73`–`:91`) into a caller-supplied sink, follow redirects,
and enforce the endpoint deadline by re-arming `esp_http_client_set_timeout_ms`
before every single I/O step (`claw_http.c:25`–`:34`).

### 2.9 Capabilities (spot-checked: `cap_files`, `cap_llm_inspect`, `cap_web_search`)

Descriptors are `const` structs with a JSON schema literal; `execute` parses the
input with cJSON, runs the operation, and writes into the fixed output buffer.
They are compiled into the image unconditionally (see §9) and gated only at
registration time in `app_capabilities.c:418`–`:660`.

---

## 3. Allocation and copy audit

### 3.1 The dominant pattern: the context is rebuilt from scratch on every iteration

`claw_core_agent_loop_task` runs `claw_core_build_iteration_context` inside the
`while (true)` loop (`claw_core_agent_loop.c:273`, call at `:302`) — once per
LLM round, up to `CONFIG_APP_CLAW_MAX_TOOL_ITERATIONS` = **64** by default
(`components/common/app_claw/Kconfig:19`–`:22`; passed in at
`app_claw.c:769`). That function (`claw_core_context.c:473`–`:622`):

1. duplicates the system prompt (`:500`);
2. re-runs every provider that is not flagged `REQUEST_START_ONLY` (`:530`),
   then re-applies the *cached* content of the flagged ones (`:513`–`:527`);
3. grows the system prompt with one `realloc` per section (`:172`–`:198`);
4. injects the active user message (`:587`);
5. deep-duplicates every runtime message into the new array
   (`append_message_array`, `:593`, implemented at `:81`–`:99` with
   `cJSON_Duplicate(item, true)`);
6. re-serializes the tools array into a string (`:600`).

The loop also frees and recreates `messages`, `system_prompt` and `tools_json`
at the top of every round (`claw_core_agent_loop.c:276`–`:281`), so nothing is
reused between rounds.

Consequence: for `N` rounds and a session history of `H` bytes with `M` messages,
the request does `N × (parse H + duplicate M + render tools)` work. With the
150 KB session cap (`claw_memory_internal.h:28`) and `N = 64`, that is up to
~9.6 MB of JSON re-parsing and a comparable amount of tree duplication **for a
single turn**.

### 3.2 Concrete instances, ranked

| # | Instance | Mechanism | Cost per turn (estimate) | Kind |
| --- | --- | --- | --- | --- |
| 1 | Session history re-parsed per iteration | `request_start_contexts[i].content` is the *whole session JSON string*; `apply_context_content` → `append_message_array_json` does `cJSON_Parse` + `cJSON_Duplicate` per item (`claw_core_context.c:61`–`:78`, `:365`–`:366`, `:513`–`:526`) | `N × H` parsed + `N × H` copied | CPU + PSRAM |
| 2 | Runtime messages re-duplicated per iteration | `append_message_array` duplicates the accumulated tool-call messages (`claw_core_context.c:593`, `:90`) | `Σ 2k ≈ N²` message copies (`k` = round) | CPU + PSRAM |
| 3 | Tools JSON rebuilt + re-parsed 3× per iteration | `claw_cap_build_llm_tools_json` parses every descriptor's `input_schema_json`, builds a raw array, duplicates each schema into a wrapped array, prints (`claw_cap.c:380`–`:381`, `:429`, `:442`); the core then parses the string and duplicates each tool (`claw_core_context.c:110`–`:127`), prints again (`:600`); the backend parses it a third time (`openai_compatible.c:393`) | 3 full parse/serialize passes over ~12 KB of schemas + descriptions | CPU |
| 4 | Whole request body materialized twice before send | `build_chat_body` → `cJSON_PrintUnformatted(body)` (`openai_compatible.c:404`), then `sanitize_utf8_body_copy(request->body)` makes a **second full copy** of the same bytes (`claw_llm_http_transport.c:308`, implementation `:66`–`:128`) | 2 × body (~history + tools + system prompt) | PSRAM peak |
| 5 | Message tree duplicated inside the backend | `build_chat_body` deep-duplicates `request->messages` (`openai_compatible.c:373`–`:382`); Anthropic converts into a *new* tree and duplicates supported blocks (`claw_llm_backend_anthropic.c:191`–`:211`, `:213`–`:386`) | 1 extra full tree per call | CPU + PSRAM |
| 6 | Provider file I/O per iteration | profile reads `user.md`/`soul.md`/`identity.md` (`claw_memory_profile.c:80`–`:144`); long-term reads `MEMORY.md` (`claw_memory_lightweight.c:27`) or `memory_index.json` + full `cJSON_Parse` (`claw_memory.c:761`, `claw_memory_storage.c:50`–`:64`); skills list rebuilt (`app_claw.c:143`–`:168`) | `N × (4 files + index parse + skills string)` | CPU + flash/FATFS |
| 7 | Response body double-buffered | `receive_body` appends into a growing buffer starting at 4 KB and doubling (`claw_llm_http_transport.c:22`, `:130`–`:173`); then the backend parses the whole thing (`openai_compatible.c:204`) | capacity up to 2× body + a full cJSON tree (~50–60 B/node incl. allocator header) | PSRAM peak |
| 8 | Anthropic media: base64 copied four times | data URL built in one allocation (`claw_media_pipeline.c:139`–`:203`, good) → `parse_data_url` `strdup`s the base64 payload (`claw_llm_backend_anthropic.c:486`) → `cJSON_AddStringToObject(..., "data", ...)` copies again (`:949`) → body print (`:962`) → sanitize copy (`claw_llm_http_transport.c:308`) | 512 KB image → 683 KB base64 × 4 ≈ **2.7 MB** plus the 512 KB read | PSRAM peak |
| 9 | OpenAI-compatible media: data URL copied three times | `prepared.payload` → `cJSON_AddStringToObject` (`openai_compatible.c:593`) → print (`:606`) → sanitize | ~2.0 MB for a 512 KB image | PSRAM peak |
| 10 | Tool output buffered at a fixed 32 KB | `heap_caps_calloc_prefer(1, 32*1024, ...)` per tool call (`claw_cap.c:464`) | 32 KB alloc + zero per call | PSRAM + CPU |
| 11 | Tool results serialized twice | `cJSON_Duplicate(tool_message)` for runtime, then `cJSON_PrintUnformatted(tool_results)` for persistence (`claw_core_context.c:323`, `:333`) | 2 × tool output per round | CPU |
| 12 | Responses backend stores and replays the whole provider output | `cJSON_Duplicate(output, true)` embedded into `raw_message_json` (`claw_llm_backend_openai_responses.c:779`–`:792`), then replayed and duplicated again on every later turn (`:156`–`:184`) | full output (incl. encrypted reasoning) per turn, twice | PSRAM + tokens |
| 13 | Log snippets scan whole strings | `claw_core_log_snippet_len` calls `strlen` on the full text, `_suffix` calls it again (`claw_core_utils.c:23`–`:45`), used for tool args and 32 KB tool output (`claw_core_context.c:272`–`:298`) | 2 extra full scans per logged string | CPU |

### 3.3 Call trace: one assistant tool-call message, per turn

`openai_compatible`, one round with one tool call:

1. response body string (`claw_llm_http_transport.c:391`) → freed at
   `openai_compatible.c:507` (not retained; this part is fine);
2. `cJSON_Parse(body)` — tree #1 (`openai_compatible.c:204`);
3. `raw_message_json = cJSON_PrintUnformatted(message)` — string copy #1 of the
   message (`:242`);
4. `text = strdup(...)`, `id/name/arguments_json = strdup(...)` — copies of the
   payload portions (`:251`, `:297`–`:303`);
5. `claw_core_append_assistant_tool_calls` parses `raw_message_json` — tree #2
   added to `runtime_messages` (`claw_core_context.c:212`);
6. in round *k*, `append_message_array` duplicates it — tree #(2+k);
7. `build_chat_body` duplicates it again — one more tree (`:374`);
8. `cJSON_PrintUnformatted(body)` — string copy of the entire body (`:404`);
9. `sanitize_utf8_body_copy` — second full string copy
   (`claw_llm_http_transport.c:308`);
10. persistence writes `raw_message_json` to FATFS and `tool_results_json`
    separately (`claw_core_agent_loop.c:501`–`:506`);
11. the next *request* reloads the log record, re-parses it, re-serializes the
    whole history (`claw_memory_session.c:1001`, `:1226`), and step 1 of §3.1
    parses it again.

So a single assistant message is parsed 3–4 times and copied 4–5 times in the
turn that produced it, and then **re-copied on every subsequent round and every
subsequent turn**. The multiplier is the round count, not the message size.

### 3.4 Where copies would be unnecessary with explicit ownership

cJSON has no reference counting and `cJSON_Duplicate(..., true)` is a deep copy
(`managed_components/espressif__cjson/cJSON/cJSON.c`), so the current code
cannot share a message between `runtime_messages`, the per-round `messages`
array and the backend body. A Rust core with `Arc<Message>`/borrowed views would
keep one copy and pass slices; the C side would need only to stop rebuilding
arrays per round (see §10).

---

## 4. Streaming opportunities

### Does the protocol stream today? No.

No request builder sets `"stream": true` and there is no SSE parser anywhere in
`components/` (no `text/event-stream`, no `data:` frame handling outside data
URLs). Every backend posts a monolithic JSON body and expects a monolithic JSON
response: `openai_compatible.c:404`/`:499`, `anthropic.c:767`/`:974`,
`openai_responses.c:542`/`:829`. The transport reads the response to EOF and
only then hands it to the parser (`claw_llm_http_transport.c:371`–`:392`).

### Where incremental parsing would pay off

| Target | Why | Current code |
| --- | --- | --- |
| Response `choices[0].message` | the only part used; usage/finish_reason are siblings | `openai_compatible.c:183`–`:337` |
| `content` text | can be delivered to the stage channel while it arrives | `claw_core_events.c:184` exists but is only called with complete text |
| `tool_calls[].function.arguments` | can be accumulated per call and validated once complete | `openai_compatible.c:283`–`:310` |
| Anthropic `content[]` blocks | text/thinking/tool_use arrive as separate blocks | `anthropic.c:498`–`:700` |

With an incremental parser the peak for a response becomes the largest single
field rather than the whole body plus its tree: for a 40 KB response with
several tool calls, roughly `body (64 KB capacity after doubling) + tree
(~50–60 B/node)` collapses to `largest field + one small parser state`.

### What the HTTP transport would have to expose

Today the sink is a whole-body accumulator (`claw_llm_http_transport.c:185`).
A streaming path needs:

1. `claw_llm_http_post_json` variant that takes a `sink(ctx, bytes, len)` plus
   the abort flag; the sink is called from the transport's own task context
   (`claw_http.c:88`).
2. A response chunk size that is not 128 bytes (`claw_http.c:73`); at 16 KB
   framing, a 40 KB body becomes 3 calls instead of 320, and the per-read
   `esp_http_client_set_timeout_ms` (`claw_http.c:33`) drops accordingly.
3. A way to stop early (e.g. `[DONE]`, or a complete tool call) with a defined
   close path; `claw_http.c` currently only exits on EOF.
4. Ownership rules for the buffer handed to the sink: borrowed for the call,
   never retained (the current accumulator already keeps `data` alive across
   calls, so a streaming sink must copy what it keeps).

### Risks

* **Partial tool calls.** The codebase already refuses to execute a tool call
  whose arguments are not valid JSON (`claw_core_agent_loop.c:21`–`:35`,
  `:431`–`:442`) and drops the whole array on `finish_reason == "length"`
  (`openai_compatible.c:313`–`:327`). A streaming path must accumulate arguments
  per `index` and apply the same rule at end-of-stream; otherwise a truncated
  call becomes an execution.
* **A persisted assistant message must be reconstructible.** Persistence writes
  `raw_message_json` (`claw_core_agent_loop.c:481`, `:505`), so the streaming
  parser must still emit the canonical message object — either by building it
  incrementally or by re-rendering it from accumulated fields.
* **SSE framing.** Lines arrive split across TCP reads; `data:` frames can be
  multi-line; keep-alive comments and `event:` lines must be ignored. Doing this
  in C with cJSON means a hand-written frame reader; doing it in Rust is a
  natural `BufRead`-style state machine.
* **Provider differences.** Anthropic streams typed events (`content_block_delta`
  with `input_json_delta`), Responses streams typed output items; a single
  internal event enum is needed before any of this is worth implementing.
* **Cancellation semantics change.** Today abort is polled by the transport
  (`claw_http.c:28`) and also forced by the run-inbox mechanism
  (`claw_core_messages.c:123`–`:127`). With streaming, an abort mid-tool-call
  must discard the partial call and still drain the inbox — the current code
  already models this (`claw_core_agent_loop.c:367`–`:400`).

---

## 5. Hot paths and expensive operations

| Operation | Frequency | Evidence | Observation |
| --- | --- | --- | --- |
| Context assembly | once per round (≤64/turn) | `claw_core_agent_loop.c:302` | see §3.1; dominates CPU |
| Tool schema rendering | once per round | `claw_cap.c:344`–`:446` | ~60 descriptors across 19 capability components (`input_schema_json` assignments), of which 19 carry inline literal schemas totalling ~11.6 kB; descriptions capped at 256 B (`claw_cap.c:28`) |
| Provider file reads | 4–5 files per round | `claw_memory_profile.c:80`, `claw_memory_lightweight.c:27`, `claw_memory.c:761` | FATFS on flash/SD; not cached across rounds |
| TLS handshake | once per LLM call | `claw_llm_http_transport.c:339` (`esp_http_client_init` per call), `:335` (crt bundle) | No connection reuse: the async path never calls `esp_http_client_perform`, and the reuse pool only retains handles that did (`components/common/http_reuse/esp_http_client_reuse.c:648`–`:690`). Pool is disabled anyway: `CONFIG_HTTP_REUSE_ENABLE` unset (`application/edge_agent/sdkconfig:671`, `sdkconfig.defaults:84`). Client session tickets are off (`sdkconfig:1190`), so no resumption either. |
| Response read | per call | `claw_http.c:77` | 128-byte reads with a timeout re-arm each iteration |
| Base64 of images | per media request | `claw_media_pipeline.c:187` | single-allocation encode, but 3–4 downstream copies (§3.2 #8/#9) |
| LLM call for memory extraction | once per user turn in FULL mode | `claw_memory_session.c:496`–`:566`, `:290` | a second concurrent HTTPS request with its own runtime, endpoint and TLS handshake |
| Event routing | per event | `claw_event_router.c:2322`–`:2414` | global mutex held across actions |
| Session compaction | when the log exceeds 150 KB | `claw_memory_session.c:1806` | rewrites the log; runs while `history_lock` is held |
| Logging | per round, ~6–10 INFO lines | e.g. `claw_core_context.c:554`, `claw_core_agent_loop.c:272`, `:292` | console is UART0 at 115 200 baud (`sdkconfig:1743`, `:1754`), log level INFO (`sdkconfig:2048`) — ~11.5 KB/s, so a 200-byte line costs ~17 ms of blocking output. With `CONFIG_CLAW_CORE_STAGE_VERBOSITY_VERBOSE=y` (`sdkconfig.defaults:36`) extra stage messages are published per round. |

Build-level facts that change any CPU estimate:

* `CONFIG_COMPILER_OPTIMIZATION_DEBUG=y` → `-Og` (`sdkconfig:677`). cJSON
  parse/serialize and the memcpy-heavy paths are not compiled for speed.
* `CONFIG_SPIRAM_XIP_FROM_PSRAM=y` (`sdkconfig.defaults:38`): application
  `.text` executes from PSRAM (2.19 MB mapped, per
  `docs/development/ram-psram-accounting.md`), so instruction fetch is not from
  flash cache.
* `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0` (`sdkconfig:1647`): the small-allocation
  internal-RAM floor is disabled, so the many tiny cJSON allocations are
  eligible for PSRAM. Whether they actually land there was **not** measured;
  heap tracing per allocation size would settle it.

---

## 6. Buffer reuse and pooling

Candidates, in order of payoff:

| Candidate | Lifetime constraint | What must change to make reuse safe |
| --- | --- | --- |
| Parsed request-start contexts (history tree) | valid for one request; must not alias `messages` | providers would have to return a parsed array with an explicit release function instead of a JSON string (`claw_core_context.c:61`) |
| Tools JSON string + parsed array | descriptors are static, but visibility is not: `claw_cap_enable_group`/`disable_group` can change it mid-turn, and the per-agent ctx selects root vs subagent tools (`claw_agent_mgr.c:618`–`:621`) | cache keyed on (agent, registry generation); add a generation counter to `claw_cap` and rebuild only when it changes |
| Request body buffer (`post_data`) | must outlive the send call only (`openai_compatible.c:491`–`:501`) | allocate from a per-core scratch arena sized to the largest body; `cJSON_PrintPreallocated` (available, unused) can render into it directly |
| Sanitized body copy | same lifetime as the body | remove it (§10): validate UTF-8 while writing, or sanitize only message strings at ingestion |
| HTTP response buffer | until parsing finishes | keep one growable buffer per core, reset `len` instead of `free`+`calloc` (`claw_llm_http_transport.c:136`) |
| Base64 scratch | one media request | encode directly into the request body buffer via a splice API instead of a standalone data URL |
| Tool output buffer (32 KB) | one tool call | allocate exact size after the capability reports what it wrote, or pool one buffer per core |

Hard constraints that make naive pooling unsafe:

* **No refcounting in cJSON.** Any pooled node that is added to two arrays is a
  double free. Reuse is only safe for buffers, not for trees.
* **`cJSON_InitHooks` is global** (`managed_components/espressif__cjson/cJSON/cJSON.h:150`).
  A per-request arena cannot be installed without affecting every task
  (HTTP server, event router, memory) and without racing at runtime.
* **Two cores can run concurrently** (root + subagent, `claw_agent_mgr.c:25`),
  each with its own worker task (`claw_core.c:232`); a shared scratch buffer
  must therefore be per core, not per module.
* **The LLM test panel** in the HTTP server calls
  `claw_llm_runtime_infer_media` from another task
  (`application/edge_agent/components/http_server/http_server_llm_api.c:692`)
  and shares the same runtime lock, so a pooled buffer owned by the runtime is
  reachable from two tasks.
* **PSRAM task stacks** (`claw_task.c:66`–`:73`): stack-allocated scratch is
  cheap to write but costs PSRAM and is slow; buffers should be heap-allocated
  once per core rather than per call.

---

## 7. C/Rust FFI boundaries

Design rule for every seam below: **C keeps what FreeRTOS/ESP-IDF owns; Rust
owns message data and the decision logic.** No cJSON node, `esp_err_t` value,
task handle or queue handle crosses the boundary; strings cross as
`(ptr, len)` and buffers are allocated and freed by the side that owns the
allocator.

Common conventions:

```c
typedef struct { int32_t code; char message[128]; } claw_ffi_err_t;  /* code 0 == ok */
typedef struct { uint8_t *ptr; size_t len; } claw_ffi_buf_t;   /* Rust owns ptr */
/* Every ABI struct starts with a version field. */
```

* Errors: `int32_t` code + out-parameter message. No `esp_err_t` in Rust, no
  Rust `Result` in C.
* Panics: build the staticlib with `panic = "abort"`; nothing may unwind into C.
* Threading: every entry point is called from the core worker task; a handle is
  affine to that task and documented as such. Callbacks are called
  synchronously, never from an ISR, and must not block.
* No C pointer is retained by Rust beyond the documented call; no Rust pointer
  is retained by C beyond the documented call.

### Seam 1 (first candidate): message kernel — JSON ↔ messages, tool-call validation

**Why first.** It is the only seam that pays off twice: it removes the largest
CPU cost today (re-parse + deep-copy per round, §3.1) and it is the prerequisite
for streaming, because an incremental parser needs a place to accumulate
messages outside cJSON.

```c
typedef struct claw_msg_list claw_msg_list_t;   /* opaque, Rust-owned */

typedef struct {
    uint32_t abi_version;                       /* == 1 */
    int32_t (*list_from_json)(const char *json, size_t len, claw_msg_list_t **out);
    void    (*list_free)(claw_msg_list_t *list);
    int32_t (*append_assistant_raw)(claw_msg_list_t *list, const char *raw, size_t len);
    int32_t (*append_tool_result)(claw_msg_list_t *list, const char *call_id,
                                  const char *content, size_t len, bool is_error);
    int32_t (*append_user_text)(claw_msg_list_t *list, const char *text, size_t len);
    /* Allocates and renders the body; C releases with buf_free. */
    int32_t (*render_chat_body)(const claw_msg_list_t *list, const claw_body_spec_t *spec,
                                claw_ffi_buf_t *out);
    void    (*buf_free)(claw_ffi_buf_t *buf);
    /* Returns index + byte span of each tool call; no allocation. */
    int32_t (*validate_tool_calls)(const char *raw, size_t len,
                                   claw_tool_call_span_t *out, size_t cap, size_t *out_count);
} claw_msg_api_t;
```

* **Ownership:** `claw_msg_list_t` is Rust-owned; C only holds it for the
  duration of a request. `render_chat_body` returns a Rust-allocated buffer that
  C must release with `buf_free` — never `free()`.
* **Threading:** a list is affine to one task. The API has no shared state.
* **Must not cross:** cJSON nodes (C must not expect a mutable tree back),
  `char *` ownership transferred by `malloc`, and any pointer that Rust would
  have to interpret as a struct layout.
* **C-side adapter for the first landing:** keep `claw_llm_chat_request_t`
  (`claw_llm_types.h:136`) unchanged; implement `list_from_json` by parsing the
  same canonical array produced today by `claw_core_build_iteration_context`, so
  the backends are untouched.

### Seam 2: LLM I/O — transport upcall (also the streaming seam)

C keeps `esp_http_client` + `esp_crt_bundle` + the endpoint provider; Rust asks
for bytes in and out.

```c
typedef struct {
    void *user;
    /* Called on the transport task; return non-zero to abort the transfer. */
    int32_t (*on_chunk)(void *user, const uint8_t *data, size_t len);
} claw_llm_sink_t;

typedef struct {
    uint32_t abi_version;
    int32_t (*post_json)(void *io_ctx, const char *url, const char *body, size_t body_len,
                         const claw_llm_header_t *headers, size_t header_count,
                         uint32_t timeout_ms, volatile bool *abort_flag,
                         const claw_llm_sink_t *sink, int32_t *out_status);
} claw_llm_io_api_t;
```

* **Ownership:** C owns the client, URL and headers for the call; Rust owns the
  body it passes in (borrowed) and the data it copies out of `on_chunk`.
* **Threading:** `on_chunk` runs on the core worker task (the same task that
  called `post_json`), so no synchronization is required, but it must not call
  back into `claw_core`/`claw_cap`.
* **Must not cross:** `esp_http_client_handle_t`, the accumulator buffer, and
  the abort flag as a Rust reference (it is a `volatile bool *` owned by C).
* This seam is also where TLS reuse belongs: one client per core kept alive in
  C, re-armed per request, instead of `esp_http_client_init` per call
  (`claw_llm_http_transport.c:339`).

### Seam 3: media preparation

```c
int32_t claw_media_prepare(const claw_media_req_t *req, claw_media_out_t *out);
/* req: path or bytes, mime hint, max bytes, "remote url only" flag
   out: kind (data_url | remote_url), Rust-allocated payload, mime, original_size */
```

* Pure function modulo `fopen`/`stat`; no FreeRTOS state.
* **Ownership:** output buffer Rust-allocated, freed by `claw_media_free`.
* **Must not cross:** `FILE *`, and the `claw_media_prepared_t` struct by value
  (it embeds a 32-byte array with an implicit ABI).
* Extension for later: a streaming variant that base64-encodes a file through
  the body renderer so the data URL never exists as a separate allocation.

### Seam 4 (last): context providers / agent loop state machine

The existing provider ABI is already close to a usable seam
(`claw_core.h:135`–`:145`): `collect(request, out_context, user_ctx)` returns an
owned `char *` plus a kind. To make it FFI-safe it needs two additions:

1. an explicit release function supplied by the C side
   (`void (*release_content)(char *)`) so Rust never calls `free()` on memory it
   did not allocate with the same allocator;
2. a declared freshness contract — currently encoded as the presence of
   `REQUEST_START_ONLY` (`claw_core.h:54`), which the provider list uses
   inconsistently (§3.2 #6).

Do this seam last: it touches memory, skills and capabilities at once, and its
threading is not self-contained (providers call FATFS and take their own locks).

### Migration order

| Step | Seam | Why this order | Rough size |
| --- | --- | --- | --- |
| 1 | message kernel | pure, host-testable, removes the N× re-parse and the extra tree per call, enables streaming later | ~1.2–1.6k lines of Rust replacing `claw_core_context.c` message helpers + `claw_cap_build_llm_tools_json` wrapping |
| 2 | media | pure, small, removes the largest single PSRAM spike | ~250 lines |
| 3 | LLM I/O + streaming | unlocks connection reuse and incremental parse; needs step 1 to have somewhere to put partial results | ~600 lines |
| 4 | context/agent loop | the state machine; do it only after 1–3 have stabilised the data model | ~1.5k lines |

Alternative order if the business goal is latency only: 3 → 1 → 2 → 4. Step 3
alone recovers one TLS handshake per round, which is likely the single largest
wall-clock item per round (§5), but it does not reduce copies.

---

## 8. ESP-IDF/FreeRTOS coupling map

| Subsystem | IDF/FreeRTOS symbols used | Portable wrapper needed for a Rust core | `esp-idf-hal` / `esp-idf-svc` required? |
| --- | --- | --- | --- |
| `claw_core` loop | `xQueueCreate/Receive/Send`, `xSemaphoreCreateMutex`, `Take/Give`, `xTaskCreatePinnedToCoreWithCaps`, `vTaskDeleteWithCaps`, `vTaskDelay`, `xTaskGetTickCount` (`claw_core.c:129`–`:133`, `claw_task.c:99`) | yes: queue + mutex + task-create + tick, all behind one `claw_rt` header | **no** for the data model; yes if Rust must own tasks/queues |
| `claw_core/llm` runtime | `esp_timer_get_time`, `heap_caps_get_free_size`, `taskENTER_CRITICAL` (`claw_llm_runtime.c:35`–`:217`) | yes: monotonic clock + heap watermark + per-instance counters (the critical section disappears if counters move into the instance) | no |
| HTTP transport | `esp_http_client_*`, `esp_crt_bundle_attach`, `vTaskDelay` (`claw_llm_http_transport.c:335`–`:371`, `claw_http.c:25`–`:91`) | no wrapper if transport stays in C — this is the recommended split | **yes** if Rust owns HTTP (would pull `esp-idf-svc`) |
| Endpoint/credentials | `esp_timer_get_time`, `esp_err_to_name` (`claw_endpoint.c:33`, `:175`) | trivial clock wrapper; already host-testable | no |
| Media | `mbedtls/base64.h`, `fopen/stat/fread` (`claw_media_pipeline.c:15`, `:231`–`:259`) | yes: file read + base64 (or reimplement base64 in Rust) | no |
| Memory | `fopen/fread/fwrite/fseek`, `xSemaphoreCreateRecursiveMutex`, `xQueueCreate`, `xTaskCreatePinnedToCoreWithCaps`, `time()` (`claw_memory_session.c:469`, `:476`, `:2115`) | yes: filesystem + clock; if Rust owns persistence it needs a VFS abstraction | **yes** if Rust owns the filesystem (`esp-idf-svc` `fs`) |
| Manager | recursive mutex, `esp_random` (`claw_agent_mgr.c:432`) | mutex + RNG | no |
| Event router | queue, mutex, task, FATFS (`claw_event_router.c:131`–`:144`, `:78`) | queue + mutex + file read | **yes** if Rust owns routing |
| Capabilities | `heap_caps_calloc_prefer` (`claw_cap.c:464`), `esp_err_t`, FATFS/HTTP/timer per capability | no: capabilities stay C | no |
| Config/persistence split | NVS is used by `app_config` and `cap_scheduler_store` only; the audit found **no** `esp_event` and **no** NVS use inside `claw_core`, `claw_memory`, `claw_endpoint`, `claw_http` or `claw_cap` | — | no |

Two consequences:

* A Rust "agent brain" that owns message data, prompt assembly, tool-call
  validation and the round state machine can be built **without**
  `esp-idf-hal`/`esp-idf-svc`: it needs `alloc`, a monotonic clock, and a
  callback into C for I/O. This is the cheapest integration and the one that
  keeps the two allocators apart.
* The moment Rust owns tasks, sockets or the filesystem, `esp-idf-svc` comes in,
  bringing its own `esp-idf-sys` bindings and a second view of IDF
  configuration. That is a much larger compatibility surface than the seams
  proposed in §7 and should be avoided for the first migration.

---

## 9. Alternative backend selection at build time

Today backend choice is **runtime**: `backend_type` is a string from
`app_config` (NVS), validated against the registry
(`claw_llm_runtime.c:309`–`:319`, `:356`), and dispatched through a vtable
(`claw_llm_runtime.h:13`). All three protocol backends plus the custom-backend
registry are always compiled (`claw_core/CMakeLists.txt:17`–`:20`). The builtin
lookup table is a static array inside a function
(`claw_llm_backend_custom.c:26`–`:30`), and it is the only reference to the
per-backend accessors — so it is also the only place that decides what gets
linked in.

### What to add

1. **Kconfig choice** in `components/claw_modules/claw_core/Kconfig`
   (which currently only holds `CLAW_CORE_STAGE_VERBOSITY`):

   ```
   choice CLAW_LLM_BACKEND
       prompt "Compiled LLM backends"
       default CLAW_LLM_BACKEND_ALL
   config CLAW_LLM_BACKEND_OPENAI_COMPATIBLE
       bool "openai_compatible only"
   config CLAW_LLM_BACKEND_OPENAI_RESPONSES
       bool "openai_responses only"
   config CLAW_LLM_BACKEND_ANTHROPIC
       bool "anthropic only"
   config CLAW_LLM_BACKEND_ALL
       bool "all backends (runtime selectable)"
   endchoice
   ```

   A `choice` enforces "exactly one" at compile time, which matches the goal
   (ship one backend to save flash) and still allows an `ALL` option for
   development boards.

2. **Guard the registration table, not the files.**
   `find_builtin_backend_registration` is the single point of truth
   (`claw_llm_backend_custom.c:24`–`:46`); wrap each entry in
   `#if CONFIG_...` there. The accessors are non-static
   (`claw_llm_backend_anthropic.c:1040` and equivalents), so this also decides
   what the linker pulls out of `libclaw_core.a`: components are linked as
   ordinary archives (`build/build.ninja` whole-archives only
   `esp_board_manager`), so an object nobody references is not linked.

3. **Make the tail of the pipeline agree with the head.**
   `claw_memory` has its own backend-format enum built from the *string*
   (`claw_memory_utils.c:160`–`:175`); `claw_llm_runtime_endpoint_is_configured`
   returns false for an unregistered backend (`:311`–`:316`). If a backend is
   compiled out, the config path must produce "backend not compiled in", not
   "unknown backend type", otherwise the settings UI is indistinguishable from a
   typo.

4. **Expose the compiled set to the UI.** `cap_llm_config` writes
   `backend_type` into NVS; the settings page must only offer compiled
   backends, otherwise a saved value silently fails after a firmware update.
   The cheapest form is a `claw_llm_backend_list()` returning the compiled ids,
   which the UI already consumes through the config capability.

5. **CMake filtering (only if flash pressure demands it).** Removing a source
   from `claw_core/CMakeLists.txt:17`–`:20` requires the Kconfig guard in (2) as
   well, because `claw_llm_backend_custom.c` references the accessors
   unconditionally today.

### Pitfalls

* **DCE works here, but only by accident of archive semantics.** Because
  `libclaw_core.a` is a plain archive, removing a table entry is enough for the
  linker to skip the backend object — but the mechanism is invisible in the
  source, breaks if the component gains `--whole-archive`, and regresses
  silently if anything (a test, a future capability) takes the accessor's
  address. `#if` guards are deterministic and self-documenting; do both.
* **Flash budget.** `edge_agent.bin` is 3 027 408 bytes and the OTA slots are
  5 MB (`partitions_16MB.csv`), so ~2.1 MB of headroom exists. Backend response
  parsers are small (the three backends total ~2.9k lines including media);
  the win from compiling out two of them is on the order of tens of KB, not
  hundreds. Do not expect a size argument to justify the work — the argument is
  build determinism and a smaller attack surface.
* **Two backends are not equivalent at the message level.** Responses embeds
  provider state in `raw_message_json`
  (`claw_llm_backend_openai_responses.c:779`–`:792`) and replays it
  (`:156`–`:184`); Anthropic merges consecutive `tool` messages
  (`claw_llm_backend_anthropic.c:248`–`:302`). Persisted history is therefore
  backend-shaped, and `claw_memory` already records a backend format per record
  (`claw_memory_session.c:1457`, `claw_memory_utils.c:160`). Compiling out the
  backend that wrote an existing session must degrade, not crash — the
  degradation path exists (`claw_memory_session.c:1142`–`:1150`) and should be
  exercised by a test before any Kconfig filtering ships.
* **The Rust equivalent is `#[cfg(feature = ...)]` + a feature-selected
  registration table.** If a Rust core is ever introduced, the feature set must
  be driven from the same Kconfig choice, or the two build systems will
  disagree about which backends exist.

---

## 10. Recommended pre-migration cleanups in C (ordered, low risk)

Each item is small, independently testable, and worth doing even if the Rust
migration never happens. Ordered by payoff per unit of risk.

| # | Change | Files | Effect |
| --- | --- | --- | --- |
| 1 | Mark the profile, long-term, lightweight and skills providers `REQUEST_START_ONLY` | `claw_memory_profile.c:146`, `claw_memory_lightweight.c:41`, `claw_memory.c:803`, `app_claw.c:170` | removes 4–5 file reads + an index parse per round; one-line-per-provider change |
| 2 | Cache the tools JSON per (agent, registry generation) instead of per round | `claw_cap.c:562`–`:566`, `claw_cap.c:344` | removes ~60 schema parses + 3 serializations per round; needs an invalidation hook on enable/disable |
| 3 | Drop `sanitize_utf8_body_copy` and sanitize at the source | `claw_llm_http_transport.c:308` | halves peak request memory; the only data that can be invalid UTF-8 enters through tool output and user text, both of which are already normalized on ingest (`claw_memory_utils.c:119`) |
| 4 | Hand the tools `cJSON *` to the backend instead of a string | `claw_llm_types.h:136`, `claw_core_context.c:600`, `claw_cap.c:442`, each backend's `cJSON_Parse(tools_json)` | removes one full parse + one full print per call |
| 5 | Render the body with `cJSON_PrintBuffered`/`PrintPreallocated` | `openai_compatible.c:404`, `anthropic.c:767`, `openai_responses.c:542` | fewer reallocs and memcpys; the API exists and is unused |
| 6 | Stop duplicating `request->messages` in `build_chat_body` | `openai_compatible.c:373`–`:382` | one full tree per call disappears |
| 7 | Right-size the capability output buffer | `claw_cap.c:30`, `:464` | 32 KB → actual size per tool call |
| 8 | Skip the `strlen` in log snippets | `claw_core_utils.c:23`–`:45` | avoids scanning 32 KB twice per tool call |
| 9 | Release the event-router mutex around actions | `claw_event_router.c:2390`–`:2402` | removes head-of-line blocking between events (the default-agent path already does this at `:2423`) |
| 10 | Keep one HTTP client per core, reuse the connection | `claw_llm_http_transport.c:339`–`:371`, `:396`–`:400` | removes one full TLS handshake per round; interacts with `CONFIG_HTTP_REUSE_ENABLE` (issue #101) and needs a keep-alive/error-retry test |
| 11 | Compile the claw modules at `-O2` | per-component `target_compile_options` | changes the baseline for every CPU measurement; do it *before* deciding what to migrate |
| 12 | Turn off verbose stage publishing by default | `sdkconfig.defaults:36` | removes per-round event + outbound sends on the IM path |

Items 1–3 are one-afternoon changes with a clear behavioural invariant ("content
does not change within a request"). Items 10–11 are the ones that make a
before/after measurement meaningful; without them, any Rust-vs-C comparison will
be dominated by `-Og` and TLS setup rather than by the code under comparison.

---

## 11. Risks and open questions

**Measurement risk (highest).** No hardware was available, so no claim in §3–§5
has been validated against a trace. The model in §3.1 predicts that CPU is
dominated by per-round context rebuild, but the actual split between JSON
parsing, TLS, and token generation is unknown. Before any migration decision,
the existing instrumentation should be used: `claw_llm_runtime` already records
`psram_free_before/after` and `duration_ms` per request
(`claw_llm_runtime.c:219`–`:229`), and `context_loaded ... context_len=%u`
(`claw_core_context.c:554`) already logs exactly the per-provider sizes needed to
fill in `H` in the model.

**PSRAM headroom.** The board registers about 5.16 MiB of PSRAM heap
(`docs/development/ram-psram-accounting.md`). A single 512 KB image at the
default `image_max_bytes` (`claw_llm_runtime.c:19`) costs ~2.7 MB of transient
copies with Anthropic (§3.2 #8). Any second concurrent allocation of that size —
a subagent, the LLM test panel, or an IM upload — can fail. This is a
correctness risk today, not only a performance one.

**Concurrency.** `llm_lock` is held across a whole HTTP call
(`claw_core_llm.c:236`–`:245`), so media inference from the HTTP server
(`http_server_llm_api.c:692`) blocks behind the agent loop for up to the 120 s
timeout. The event router holds its global mutex across capability and agent
actions (`claw_event_router.c:2322`–`:2402`). Both are structural, independent of
language.

**Two allocators.** A Rust core on ESP-IDF means `alloc` backed by
`heap_caps_malloc` (PSRAM) for Rust types while C keeps `malloc`. Every buffer
that crosses must be freed by its owner — the seams in §7 encode this, but it is
the most likely source of leaks in an incremental migration, and it is invisible
to both compilers.

**Task stacks.** Worker stacks are placed in PSRAM
(`claw_core.c:237`, `claw_task.c:66`–`:73`). Rust stack frames are typically
larger than C frames for the same logic, and PSRAM is slower; the current
16 KB (`app_claw.c:766`) may need to grow, which costs PSRAM that is already the
scarce resource in the media path.

**Open questions.**

1. How many capabilities are actually LLM-visible per session at runtime? The
   inline schemas (~11.6 KB across 19 descriptors) are a lower bound;
   `claw_cap_set_llm_visible_groups` and the authorizer (`claw_cap.h:104`) can
   change the set per session.
2. Is `CONFIG_APP_CLAW_MEMORY_MODE_FULL` the shipping default on the target
   board? If yes, every turn includes a second LLM request for memory
   extraction (`claw_memory_session.c:496`–`:566`) — a large, unexamined cost.
3. Does the target board ship with the console on UART0 at 115 200 baud
   (`sdkconfig:1743`) or on USB-Serial-JTAG
   (`application/edge_agent/sdkconfig.console.jtag`)? This changes the logging
   cost estimate in §5 by an order of magnitude.
4. Do the small cJSON allocations actually land in PSRAM given
   `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0` (`sdkconfig:1647`)? Needs heap
   tracing by size class.
5. Is subagent use common in practice? If subagents run concurrently with the
   root agent, two cores × two TLS connections × media buffers is the worst-case
   memory profile, and the PSRAM numbers above must be multiplied.
6. Does any deployment rely on switching backends at runtime through the
   settings UI? If yes, a single-backend Kconfig build (§9) is a product
   regression, not an optimization.
7. How is the Rust staticlib to be linked: as a prebuilt archive added to
   `claw_core`'s sources, or via a Cargo-driven build that owns the whole
   firmware? The first keeps the IDF CMake graph authoritative (recommended,
   given `application/edge_agent/CMakeLists.txt` is heavily customized for
   board/FATFS staging); the second drags in `esp-idf-sys`. This was **not**
   prototyped, so the build-integration cost is unverified.
