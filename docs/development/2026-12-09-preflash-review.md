# Preflash review — 9 December 2026

## Scope and verdict

Requested window: **09.12.2026 from 08:00 Europe/Riga (06:00 UTC)**.
The comparison covers the six changesets on `main` after
`0bab0bc402593eedd3ead80269ddeccd2188e7cf`, ending at
`2b051e106f5b032057c40b2c5f5635bba3606bb1`: 149 changed paths including
production code, generated frontend, tests and documentation.

| Riga time | Commit | Subject |
| --- | --- | --- |
| 09:01 | `833c999` | Web Chat images and processed Telegram photo lifecycle |
| 09:29 | `1a0fb8a` | Web UI 2.2 navigation, settings and drafts |
| 10:32 | `d307ae1` | Retained buffers and request allocation peaks |
| 11:29 | `c9aa25a` | Telegram conversation identity and delivery recovery |
| 12:12 | `7ae79bc` | Headless display footprint and Telegram string IDs |
| 13:53 | `2b051e1` | Board-only profile, temporary memory and history safety |

**The software checks support proceeding to controlled board testing after the
review fixes below. Hardware validation is still pending.** No board was flashed,
no real Telegram/LLM request was sent, and no user DATA/NVS was accessed in this
review. Passing host tests does not establish hardware heap, latency, stack or
FreeRTOS/Wi-Fi/TLS behavior.

## Findings corrected during review

### Saved module IDs could enable all available modules

The Lua/Capability serializers recognized the default-all selection by count
alone. After the N16R8 profile reduction, eight unavailable IDs plus seven
available IDs had the same count as the 15 compiled modules. Saving that set
produced an empty string, which the backend interprets as all available modules.

The serializers now require both equal counts and membership of every available
ID. Unknown IDs remain explicit. The counters show available enabled entries;
LLM-visible capability counts also respect whether the group is enabled.
The regression executes the actual production functions through the TypeScript
AST and verifies default, none, unknown-only and mixed selections. A browser
check also saves the real collision scenario and inspects the outgoing payload.

Sources: `SkillsPage.tsx`, `CapabilitiesPage.tsx`,
`frontend_source/tools/visual-check/selection-contract.mjs`.

### Chat JSON allocation errors could send partial requests and leak trees

The OpenAI-compatible `build_chat_body()` ignored failures while constructing
required fields and assigning the messages/tools trees to the body. A failed
key allocation leaves ownership with the caller; clearing that pointer lost
the entire tree, including image content in Web Chat.

Using the actual backend and managed cJSON, fault injection reproduced partial
HTTP requests at required-field allocations 4–17, 15 lost allocations at plain
Chat messages transfer (25), 30 at Web Chat messages transfer (43), and 15 at
tools transfer (41/59). These defects predated the review but affect the paths
touched in today's changes.

Every required construction/transfer now checks success. Cleanup retains
ownership until transfer succeeds, and no HTTP request is sent when assembly
fails. Successful plain/image request bodies remain byte-identical. The final
regression covers **43 plain Chat and 62 Web Chat allocation positions**.

Source: `claw_llm_backend_openai_compatible.c`; regression in
`claw_endpoint/test_host/test_endpoint.c`.

### Backend initialization missed a model-string cleanup

If `strdup(model)` succeeded and `strdup(reasoning_effort)` failed, initialization
freed the context without releasing the model string. The missing cleanup is
now present. The regression extracts the production init/deinit and context
structure, then checks successful initialization and all context/model/reasoning
allocation failures. Before the fix, failure 3 retained five bytes for the test
model `"test"`; after the fix the tracked allocation balance is zero.

### Installation documentation confused NVS with DATA preservation

Generated `flash_args` includes `storage.bin`. A full `idf.py flash` can preserve
NVS while still overwriting sessions, memory and files in DATA. EN/RU README,
the application README and Web Flash guidance now distinguish first installation
from updating the same partition layout.

The documented data-preserving update writes only OTA metadata, `ota_0` and
SYSTEM. The blank OTA metadata deliberately selects `ota_0`; writing that image
without changing an existing `ota_1` selection could boot the old application.
Addresses/options were compared with the generated flash manifest and SDK boot
selection code. The recipe requires a private full-flash backup and confirmation
that the device uses the same unencrypted 16 MiB layout. It was **not executed
against hardware**.

## Review coverage

| Area | Evidence and result |
| --- | --- |
| Web UI navigation/settings | Route aliases, preferences, dirty navigation, preserved drafts, changed-field saves, retention placement/dependency and visible image settings reviewed. Browser checks pass. |
| Lua/Capability selection | Actual functions and real UI save cover stale-ID collision; no NVS format change. |
| Web Chat images/receipts | Static ownership review through upload/reference validation, queue cloning, context/body assembly and receipt deduplication; host image/body OOM tests pass. Live provider upload remains a device check. |
| Telegram ingress/actions | Session internal/public IDs followed through queue, event router, manager/core and outbound actions. Retry/Continue/Stop/Resend, confirmations, Reply and stale/reboot identities covered by host suites. |
| Telegram delivery/media | Bounded explicit 429 retry, ambiguous failure without replay, chunk failure handling, exclusive attachment creation and successful-photo cleanup reviewed/tested where host boundaries allow. |
| Localization | All 497 EN/RU pairs and formatting/ID mappings pass; call-site normalization found no wrong string-ID substitution. |
| Memory/history | Non-destructive error handling, exclusive creation, index bounds/order, compaction scratch/preflight, context-note order and Top-8 capacity reviewed with callers. |
| Automation | Response ownership transfer, retries, cancellation and final release reviewed. |
| Display/profile/XIP | Headless API/CMake contracts, real font operations, board-only module graph and ELF accounting pass. Limits remain explicit. |

## Repeated validation

- **Firmware:** ESP-IDF 5.5.3, regenerated/current N16R8 defaults and final
  `idf.py reconfigure build`; see the build snapshot below.
- **Frontend:** `pnpm typecheck`, `pnpm build` and the focused selection contract
  pass. Production gzip is 217,295 bytes, +25 bytes over `2b051e1`.
- **Browser:** 23 checks pass, zero runtime JavaScript exceptions. Includes actual
  draft/save and Back/Forward behavior, legacy aliases, collapsed sidebar,
  mobile menu navigation, and seven pages at 390 px in each locale without
  document overflow. A local demo API is used; external page HTTP is blocked.
- **Telegram:** all six host runners plus the standalone Markdown renderer pass.
- **LLM/endpoint:** final lifetime suite includes all three backends, credentials,
  bounded redirects/retries, cancellation/deadlines, 42 media allocation failures,
  43/62 plain/image Chat failures, 42/70 raw/wrapped tool failures, context ownership,
  response trimming and backend initialization cleanup.
- **History:** 39 production functions, 92 allocation-failure positions and 338
  assertions of byte-identical history files; tracked allocations are balanced.
- **Headless display:** both configurations, source selection and 43-function API
  pass with the real Lua VM and font reader.
- **XIP:** eight arithmetic/configuration/parser tests pass; the final ELF and
  matching map are measured separately from runtime heap.
- **Documentation:** EN/RU README command parity, Bash syntax and local targets
  checked; the documentation alignment checker and production site build pass.

ASan/UBSan are enabled in the host suites. LeakSanitizer cannot run under the
executor's ptrace restrictions, so invocations set `ASAN_OPTIONS=detect_leaks=0`.
Explicit allocation ledgers remain active; this limitation does not justify a
claim that all possible device leaks or timing races have been excluded.

### Reproduce the checks

Use the firmware's managed cJSON, a native compiler and Python 3. From the repo
root, run the session and LLM commands in their
[history](../../tools/tests/session_memory_safety/README.md) and
[LLM](../../tools/tests/llm_memory_lifetime/README.md) guides, the
[Telegram runners](../../components/claw_capabilities/cap_im_platform/test_host/README.md),
`python3 -m unittest tools.tests.test_xip_footprint`, and the headless contract
in [tools](../../tools/README.md). Use `--sanitize` where supported.

From `application/edge_agent/components/http_server/frontend_source`:

```bash
pnpm typecheck
pnpm build
node tools/visual-check/selection-contract.mjs
node tools/visual-check/review-ui.mjs --browser /path/to/chrome --screenshots ../../../../../docs/readme
```

The browser executable is supplied explicitly. No browser package is added to
frontend dependencies. `docs/readme/web-ui-en.png` and `web-ui-ru.png` are real
1440 × 960 UI captures with synthetic, visibly labeled demo conversations, not
hardware or provider-test evidence.

### Fresh checkout bootstrap

The documented `esp-bmgr-assist==0.8.4` route was executed in an isolated source
snapshot with no managed components, generated board files, sdkconfig or project
lock. With `IDF_TARGET=esp32s3`, the actual helper downloaded Board Manager and
generated N16R8 defaults while leaving sdkconfig and the project lock absent.
The first subsequent configure used cached component downloads, included the
board defaults and produced the same active configuration values as the main
build, with 15 Lua modules and the expected LED dependency. No full second
firmware compile was needed for this bootstrap check.

## Device test sequence

Use a disposable session for mutation/error tests. Keep retention off during
initial validation. Take a flash backup and use the matching-layout update
procedure in [English README](../../README.md#install-or-update) or
[Russian README](../../README.ru.md#установка-или-обновление).

| Step | Exercise | Expected result / evidence to keep |
| --- | --- | --- |
| 1. Boot and preservation | Cold boot, then idle for 5–10 minutes. Confirm board/Flash/PSRAM, Web login, Wi-Fi credentials, old sessions and a known file. | Correct new firmware; no boot loop/watchdog; DATA/NVS contents retained. Capture serial log and initial Status report. |
| 2. UI | RU/EN, desktop/mobile/collapsed menu; edit a harmless field, navigate away/back, discard; then save an intended change and restart if required. | Draft survives navigation; saved value persists; stale Lua IDs do not enable all modules. Developer lists 15 available modules. |
| 3. LLM | Connection, tool-calling and vision diagnostics, then ordinary chat with several tool rounds. | Complete responses, correct tool roundtrip and image interpretation. These tests use the configured provider and can consume API quota. |
| 4. Web Chat | Text, image-only and text+image sends; navigate during a request; stop and retry in the test session. | Image reaches the model; correct session/history; no duplicated accepted request. Inspect attachment behavior after navigation. |
| 5. Telegram | Text Reply, photo, image document; switch session while downloading/processing; Retry, Continue, Stop and Resend, including an old inline button. | Actions use the intended session/run; stale actions are rejected; Resend does not run LLM/tools; ordinary photo cleanup does not delete failed analyses/documents. |
| 6. History/export | Several turns, pin/unpin, rename, RU/EN Markdown/JSON export, reopen history and reboot. | Content/encoding/order remain correct and old history survives; no unexpected reset or disappearance. |
| 7. Scheduled work/board | A short test reminder/automation, on-board LED operation and an intended BLE scan, then remove the test task. | One expected execution/delivery, usable native LED/BLE paths, no extra external peripheral required. |
| 8. Recovery and memory | Disconnect/reconnect Wi-Fi during a disposable request. Repeat representative text/image/tool workloads and watch internal/PSRAM metrics and stack watermarks. | Bounded failure/recovery, no automatic ambiguous replay; no monotonic retained-heap loss after comparable completed workloads; no watchdog/stack failure. |

Record the firmware commit, sdkconfig/profile, model/provider, image size, token
settings and scenario with each observation. Keep **free**, **minimum free** and
**largest free block** separate. Minimum-free counters are cumulative low
watermarks, so a lower value alone is not a leak; compare settled free/largest
values after the same workload and account for normal caches.

If testing physical compaction, use disposable history and record its duration.
It remains in-place, with at most 150 KiB extra preflight reads; a power failure
or I/O error after writes begin is not rollback-safe. Do not test that guarantee
by interrupting power on valuable history.

For a failure report, preserve the serial log, redacted Status/profiling report,
exact reproduction and firmware commit. Do not publish API keys, bot tokens,
raw NVS or the full flash backup.

## Build snapshot

Final review candidate, compiled with ESP-IDF 5.5.3 and the same N16R8
configuration as the saved `2b051e1` build. The complete sdkconfig is
byte-identical. The reviewed frontend gzip occurs byte-for-byte inside the
application binary. No runtime dependency was added.

| Metric | Saved `2b051e1` build | After review fixes | Delta |
| --- | ---: | ---: | ---: |
| Application binary | 2,740,064 B | 2,740,160 B | +96 B |
| Web UI gzip | 217,270 B | 217,295 B | +25 B |
| `.flash.text` | 1,853,370 B | 1,853,438 B | +68 B |
| `.flash.rodata` | 744,532 B | 744,548 B | +16 B |
| Instruction / rodata MMU pages | 29 / 12 | 29 / 12 | Unchanged |
| XIP whole-page reservation | 2,686,976 B | 2,686,976 B | Unchanged |
| Main geometric PSRAM region | 5,676,920 B | 5,676,920 B | Unchanged |
| Reclaimable rodata gap | 41,612 B | 41,596 B | -16 B |
| Combined geometric PSRAM budget | 5,718,532 B | 5,718,516 B | -16 B |
| Internal `.dram0.data` / `.dram0.bss` | 27,268 / 44,896 B | 27,268 / 44,896 B | Unchanged |
| IRAM total / external BSS | 114,688 / 24,712 B | 114,688 / 24,712 B | Unchanged |

The application size check leaves 48% of its 5 MiB partition free. The memory
figures are linker-derived budgets before allocator metadata and runtime work;
they do not measure free/minimum heap or the largest free allocation on a board.
Existing unused-symbol and duplicate/unknown Kconfig warnings remain; there
were no compiler or partition-size errors.

SHA-256 of the measured artifacts:

- Application ELF: `6495fcafd5003af5458142e84e7bf587bcdbaafc4dcd1f62257c951b9fa580eb`
- Application binary: `374dd9d1b2029659bc50f9a458c6bf73cc686d43d673011ecc121f7c89b70e39`
- Web UI gzip: `d0b50919f9c297f56c239095fc41aa5c53df13bdcc6025ce0e50b428a03612c8`
- SYSTEM image: `ee44cf99be81a988692460e3d20bcb9acb7c86877bd5d3a3055f9fcbb3424c62`

## Branch consolidation follow-up

After the six-commit review, the repository still had two feature refs.
`web-chat-vision-attachments` pointed to `833c999`, already in `main` ancestry.
`memory-2.2-context-safety` pointed to `0fbbce5`, with one genuinely unique
commit based on `0bab0bc`; deleting it immediately would have discarded prepared
memory safeguards. It is now integrated after `aeb3ca2` with both parent
histories retained. `main` is the only maintained branch; the owner requested
no additional branches or PRs. Release tags are outside this cleanup.

The merge keeps the later checked JSON insertion, early buffer release,
non-destructive history error handling, Vision and other fixes from `main`.
It adds the pending complete-turn history selector and final 48 KiB serialized
ceiling, validates legacy summary boundaries, serializes public memory write
transactions and recall/list snapshots, and invalidates stale extraction after
partial write failures. Completed failure traces, cancellations and incomplete
answers remain persistable but cannot enqueue automatic extraction.

This serialization does not make every internal provider read transactional or
provide power-loss recovery. No storage format, partition layout, NVS schema,
frontend dependency or runtime subsystem is added.

Validation after integration:

- ESP-IDF 5.5.3 N16R8 firmware build passes with the same byte-identical sdkconfig.
- The standalone production history selector passes 10 assertions.
- The integrated history suite passes: 39 production functions, 117 allocation
  failure positions and 400 assertions of byte-identical files. It now covers
  the valid post-summary range in a larger file, complete tool turns, consecutive
  user messages, invalid summary boundaries and exact 49,152/49,153-byte output.
- [Context/transaction regression](../../tools/tests/memory_context_merge/README.md):
  37 scenarios exercise 16 actual production functions, including persistence
  success gating, partial failures, nested recursive locking and exclusion of a
  concurrent reader until a writer finishes. Native locks do not simulate
  FreeRTOS scheduling or device contention.
- The LLM lifetime/endpoint suite passes again, including plain/image Chat JSON,
  tools, all three protocols, cancellation/deadlines and allocation failures.
- ASan/UBSan are enabled with the same LeakSanitizer restriction described above.
  No physical board, provider API or existing user data is accessed.
- Frontend source and the 217,295-byte gzip are unchanged from `aeb3ca2`;
  the earlier typecheck/build and browser results apply to those identical files.
- Documentation alignment and site build pass after the integration edits.

| Metric | Reviewed `aeb3ca2` build | Integrated build | Delta |
| --- | ---: | ---: | ---: |
| Application binary | 2,740,160 B | 2,741,088 B | +928 B |
| Web UI gzip | 217,295 B | 217,295 B | 0 B |
| `.flash.text` | 1,853,438 B | 1,854,370 B | +932 B |
| `.flash.rodata` | 744,548 B | 744,548 B | 0 B |
| Instruction / rodata MMU pages | 29 / 12 | 29 / 12 | Unchanged |
| Main geometric PSRAM region | 5,676,920 B | 5,676,920 B | 0 B |
| Combined geometric PSRAM budget | 5,718,516 B | 5,718,516 B | 0 B |
| Internal data / BSS | 27,268 / 44,896 B | 27,268 / 44,896 B | Unchanged |

No new XIP page is reserved. These are linker budgets, not measured free heap.
The integrated application SHA-256 is
`6acfd6938117f8df77c97bc8bdf1360c6ead4b6dbe8f2d5b5b123db711d1ce91`;
the ELF is
`e672cd5fa165db2617271bda113c84010b786039ead3e0347a355a034a63ae18`.
The matching SYSTEM image SHA-256 is
`ca893ceb581f00fdb11a02623922f412f5450ab3ec05b9b3d5a7637c53746c64`.
Hardware validation remains pending. In addition to the device sequence above,
check a disposable long/tool-heavy conversation and verify that failed,
cancelled and incomplete turns do not start an auxiliary extraction request.
