<div align="center">

# ESP-Claw

**A personal AI agent on ESP32-S3.**

Chat in Telegram or your browser. Work with memory, files, skills and automations.

[![Board](https://img.shields.io/badge/ESP32--S3-N16R8-e8362d?style=flat-square)](#hardware-and-lua)
[![SDK](https://img.shields.io/badge/ESP--IDF-5.5.3-2563eb?style=flat-square)](#quick-start)
[![Interface](https://img.shields.io/badge/Web%20%2B%20Telegram-EN%20%7C%20RU-7c3aed?style=flat-square)](#web-console)
[![License](https://img.shields.io/badge/license-Apache%202.0-16a34a?style=flat-square)](LICENSE)

**English** · [Русский](README.ru.md)

[Quick start](#quick-start) · [Web Console](#web-console) · [Telegram](#telegram) · [Safe update](#install-or-update) · [Validation](#validation)

</div>

ESP-Claw runs the agent loop, tools, sessions and automation on the board. Model
inference uses your configured external API. This community fork of
[Espressif ESP-Claw](https://github.com/espressif/esp-claw) focuses on an
**ESP32-S3 N16R8 with no external peripherals**, Telegram and a bilingual Web Console.

> [!IMPORTANT]
> **Development firmware.** The 9 December 2026 changes have firmware, host and
> browser checks; validation on the physical board is still pending. See the
> [review and device test plan](docs/development/2026-12-09-preflash-review.md)
> before installing. Historical device measurements do not certify this build.
> The [10 December audit](docs/development/repository-audit-2026-12-10.md) identifies open release blockers; the current source is not approved for a new stable release.

## What you can do

| Area | Available today |
| --- | --- |
| **Conversations** | Web Chat and Telegram, named sessions, history, text and supported image input. |
| **Memory** | User profile, identity and soul, structured long-term memory, bounded conversation context and optional incremental session summaries. |
| **Automations** | Reminders, scheduled agent tasks, monitoring and capability tasks with run history and execution limits. |
| **Skills & tools** | Manage agent skills, select capability groups, run Lua and work with files. |
| **Internet** | Configured HTTP access, Brave Search or Tavily, MCP server allowlists, and network integrations through Lua. |
| **Diagnostics** | Device/heap/storage status, LLM connection/tool/vision tests, request profiling and redacted reports. |

Choose **OpenCode Go**, **OpenRouter**, or an **OpenAI-compatible API** connection.
Go and OpenRouter have searchable model catalogs. Tool calling and vision depend
on the selected model and endpoint; the diagnostic checks exercise the configured
connection and make real API calls.

## Web Console

![ESP-Claw Web Console in English](docs/readme/web-ui-en.png)

*Actual Web Console rendered with demo API data. This preview is not a measurement
from a running board.*

| Navigation | Pages |
| --- | --- |
| **Agent** | Chat · Automations · Memory · Skills |
| **Device** | Status · Storage & Files |
| **Settings** | Network · AI Models · Telegram · Internet & Search · System · Developer |

The console provides a dark theme, desktop and mobile layouts, a collapsible
sidebar and English/Russian localization. Edited forms and unsent chat drafts
survive navigation within the signed-in console. **Saved**, **Unsaved changes**
and **Restart required** reflect different states.

Network separates Wi-Fi Station from Access Point. AI Models groups provider,
generation, images, advanced options and diagnostics. System owns timezone,
restart and the optional status indicator. Internet & Search owns search
credentials, the HTTP allowlist and MCP server permissions. Developer contains
**Capability Groups** and **Lua Modules**; user-facing Skills have their own
Agent page. Storage & Files can browse, edit, upload, download and export folders
as complete-or-error TAR archives; write actions require **Dev Mode**. Existing
hash routes and browser preferences remain compatible.
[Web Console guide](docs/src/content/docs/en/tutorial/web-config.mdx).

## Telegram

The bot serves **one configured administrator in a private chat**. A bot token
and the administrator's numeric Telegram User ID are required. Groups and other
users are ignored. Commands, menus and progress messages support EN/RU.

| Workflow | Commands or controls |
| --- | --- |
| Start or organize a conversation | `/new`, `/sessions`, `/switch`, `/rename`, `/history` |
| Control an answer | `/stop`, confirmed `/retry`, inline Continue |
| Recover delivery | `/resend` sends the saved answer again without another LLM/tool run |
| Work with memory | `/memory`, `/remember`, `/forget`, `/recall`, `/pin` |
| Run scheduled work | `/tasks`, `/remind`, `/schedule` |
| Export and inspect | `/export md`, `/export json`, `/health`, `/diagnostics`, `/help` |

Text Reply includes a bounded quote. Session-bound actions retain their original
conversation across session switches. Photos use the existing vision path;
image documents and failed analyses have different retention rules from
successfully processed ordinary photos.
[Telegram behavior](docs/development/telegram-integration.md) ·
[Attachment lifecycle](docs/development/attachment-lifecycle.md).

## Hardware and Lua

| Item | N16R8 profile |
| --- | --- |
| MCU | ESP32-S3, 240 MHz |
| Flash | 16 MiB; two 5 MiB application slots |
| PSRAM | 8 MiB Octal, 80 MHz; instruction and rodata XIP enabled |
| Connectivity | 2.4 GHz Wi-Fi and BLE |
| On-board LED | WS2812 on GPIO38, as defined by this board profile; optional status indicator, Off by default |
| External hardware | No display, camera, microphone, external sensors or peripheral buses required |

The profile excludes raw peripheral Lua drivers and external-device bindings.
Native drivers needed by the board remain. **Incoming Telegram/Web Chat image
analysis and Image/JPEG are preserved.** The optional status indicator in
**Settings → System** uses the onboard WS2812: Off releases GPIO38 to Lua, while
Automatic and Manual claim it through the same resource registry as `led_strip`
and apply changes on the next status sample without a restart. See
[status indicator](docs/development/status-indicator.md). Physical PSRAM
capacity is not the same as free heap; see
[PSRAM accounting](docs/development/ram-psram-accounting.md).

<details>
<summary><strong>The 15 available Lua modules</strong></summary>

`ble`, `board_manager`, `button`, `capability`, `delay`, `display`,
`event_publisher`, `http_server`, `image`, `json`, `led_strip`, `mqtt`,
`storage`, `system`, `thread`.

`display` retains real color/font helpers; screen operations require a display.
The existing `button` binding is retained without assuming a BOOT pin. Saved IDs
for modules excluded from this build are ignored by registration; their presence
does not enable other modules automatically. Other board profiles remain separate.

</details>

## Quick start

Use a working **ESP-IDF 5.5.3** environment. A dedicated SDK checkout is useful:
this project's configure step applies its existing ESP-IDF compatibility patches.
The commands below use Bash and build a fresh checkout.

```bash
git clone --recursive https://github.com/MNeroba/esp-claw.git
cd esp-claw
. "$IDF_PATH/export.sh"
python -m pip install "esp-bmgr-assist==0.8.4"

cd application/edge_agent
export IDF_TARGET=esp32s3
idf.py bmgr -c ./boards -b esp32_s3_n16r8
idf.py reconfigure build
```

Generate the board configuration **before** the first configure/menuconfig step.
On an existing checkout, review `CONFIG_APP_CLAW_LUA_*` in `sdkconfig`: saved
values can override the new board defaults. Recreating build configuration does
not require erasing device NVS.

The embedded Web UI is checked in as a gzip asset. If changing frontend sources,
rebuild it **before** the firmware. From the repository root, with Node.js 22.12+
and pnpm installed:

```bash
cd application/edge_agent/components/http_server/frontend_source
pnpm install --frozen-lockfile
pnpm typecheck
pnpm build
```

### Install or update

**Fresh board / intentional DATA replacement:** from `application/edge_agent`,
set the serial port and flash the complete build:

```bash
export CLAW_PORT=/dev/ttyACM0  # replace with your serial port
idf.py -p "$CLAW_PORT" flash monitor
```

> [!WARNING]
> A full `idf.py flash` writes `storage.bin` and **replaces DATA**, including
> sessions, memory and user files. Preserving NVS does not preserve DATA.
> For an existing installation, use the update procedure below instead.

<details>
<summary><strong>Update the same N16R8 layout while preserving DATA and NVS</strong></summary>

This procedure requires the **same installed, unencrypted 16 MiB partition
layout**. It is not a partition migration. Run from `application/edge_agent` in
the activated ESP-IDF environment, with `CLAW_PORT` set as above.

1. Save a full flash backup outside the build directory. It contains credentials
   and user data; keep it private.

   ```bash
   mkdir -p "$HOME/esp-claw-backups"
   export CLAW_BACKUP="$HOME/esp-claw-backups/$(date +%Y%m%d-%H%M%S)"
   python -m esptool --chip esp32s3 --port "$CLAW_PORT" \
     read_flash 0x0 0x1000000 "$CLAW_BACKUP.bin"
   python -m esptool --chip esp32s3 --port "$CLAW_PORT" \
     read_flash 0x9000 0x1000 "$CLAW_BACKUP-partitions.bin"
   python "$IDF_PATH/components/partition_table/gen_esp32part.py" \
     "$CLAW_BACKUP-partitions.bin"
   ```

2. Confirm the installed table matches this build. In particular:

   | Partition | Offset | Size |
   | --- | --- | --- |
   | NVS | `0xa000` | `0x6000` |
   | OTA metadata | `0x10000` | `0x2000` |
   | ota_0 | `0x20000` | `0x500000` |
   | ota_1 | `0x520000` | `0x500000` |
   | SYSTEM | `0xa20000` | `0x28a000` |
   | DATA / storage | `0xcaa000` | `0x300000` |

3. Write only the application, SYSTEM and initial OTA metadata:

   ```bash
   python -m esptool --chip esp32s3 --port "$CLAW_PORT" \
     --before default_reset --after hard_reset \
     write_flash --flash_mode dio --flash_freq 80m --flash_size 16MB \
     0x10000 build/ota_data_initial.bin \
     0x20000 build/edge_agent.bin \
     0xa20000 build/system.bin
   idf.py -p "$CLAW_PORT" monitor
   ```

This deliberately resets OTA selection so the device starts the new `ota_0`
image. It does not write NVS, DATA, the bootloader, partition table or `ota_1`.
Updating SYSTEM also updates the built-in skills and Lua documentation; an
application-only update leaves the old SYSTEM resources installed.

If the table differs, stop and plan the migration before writing these offsets.
Do not add `storage.bin` or an erase-flash command to a data-preserving update.

</details>

### First connection

1. Open `http://esp-claw.local/` on the same LAN, or use the IP in the serial log.
   For initial Wi-Fi setup, connect to the board's `esp-claw-XXXXXX` access point
   and open its default address, `http://192.168.4.1/`.
2. Create the Web administrator on first use; an existing installation keeps its
   administrator when NVS is preserved.
3. Set **Network**, then **AI Models** and the provider API key. Pick a model
   with the tool/vision capabilities you intend to use.
4. Optionally configure **Telegram** and **Internet & Search**. Leave Telegram
   credentials empty if you only need Web Chat.
5. Set **System → Timezone**. Riga with DST: `EET-2EEST,M3.5.0/3,M10.5.0/4`.
   Save changes and restart when the console requests it.

## Validation

The [9 December review](docs/development/2026-12-09-preflash-review.md) records
all six changesets since 08:00 Europe/Riga, review fixes and the subsequent
integration of the pending memory-safety work into the sole maintained branch,
`main`. It includes commands, results and remaining device checks.
Host tests use real production functions and cJSON,
with allocation/I/O fault injection and ASan/UBSan.

Before using this build for everyday work, test boot and reconnection, preserved
settings/files, RU/EN navigation and drafts, plain/image chat, status-indicator
modes and GPIO38 handoff, Telegram session switches and
Retry/Continue/Stop/Resend. Use a disposable session for errors and
track minimum heap, largest free block and task stack watermarks. The detailed
[test sequence](docs/development/2026-12-09-preflash-review.md#device-test-sequence)
keeps this reproducible.

### Current boundaries

- LLM requests are non-streaming; the configured provider must be reachable.
- Incremental conversation summaries are implemented in Smart mode with optional
  auto-compaction and verified checkpoints. The isolated codec tests pass; full
  worker/device behavior and remaining limitations are tracked in the [audit](docs/development/repository-audit-2026-12-10.md). Manual/Off disable the background worker, not existing history.
- Session retention defaults to never. Automatic cleanup depends on the running
  Telegram gateway and a valid clock; pinned and otherwise protected sessions
  are excluded.
- Voice-file transcription through the same OpenCode Go model channel is not
  implemented; this build does not add a separate transcription service.
- Physical history compaction remains in place and is not power-loss atomic.
  Its preflight reads at most 150 KiB; device latency still needs measurement.

### Access and data

[DATA backup and offline recovery](docs/development/data-backup.md): export a verified
ZIP on your computer using the existing authenticated file API, with SHA-256 and
selective local recovery. Live restore and NVS backup are not part of this tool.

The Web Console uses HTTP on the local network. Use a trusted LAN; do not expose
it directly to the Internet. Password verification is stored in NVS, but this
profile does not encrypt NVS or the HTTP channel. Backups and configuration
exports can contain secrets. Model requests send the selected context and images
to the configured provider.

## Project map

| Location | Purpose |
| --- | --- |
| [Application](application/edge_agent/) | Boot, board definitions, HTTP service and firmware configuration |
| [Frontend](application/edge_agent/components/http_server/frontend_source/) | SolidJS Web Console |
| [Components](components/) | Agent, memory, capabilities, Lua and platform integrations |
| [Tools](tools/README.md) | Diagnostics, XIP accounting and host checks |
| [Development notes](docs/development/) | Design decisions, validation and known limits |
| [Changelog](CHANGELOG.md) · [TODO](TODO.md) | Delivered changes and outstanding work |

## Credits and license

Based on [Espressif ESP-Claw](https://github.com/espressif/esp-claw). This fork is
maintained independently; original copyright and attribution notices are retained.
Licensed under [Apache License 2.0](LICENSE).
