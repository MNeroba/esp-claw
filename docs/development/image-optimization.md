# Image Optimization 1.0

Baseline: `fbeedf52` (plus the applied Telegram vision/progress fixes). Target:
ESP32-S3 N16R8, existing OpenCode Go provider, no additional vision service.

## Quality profiles

| Profile | Long side target | Byte target | Default |
| --- | ---: | ---: | --- |
| Fast | 640 px | 128 KiB | no |
| Balanced | 1024 px | 256 KiB | yes |
| High Quality | 1600 px | 512 KiB | no |

The hard ceiling remains 512 KiB. The effective Telegram image ceiling is the
minimum of the configured incoming limit, `llm_default_image_max_bytes`, the
512 KiB maximum, available DATA storage (minus 64 KiB reserve), and the existing
media-pipeline memory check. Targets are not guarantees.

Persistent fields: `image_quality` (`fast|balanced|high`, default
`balanced`) and `image_auto_optimize` (default true). Missing fields in an
existing NVS configuration resolve to these safe defaults; quality changes
apply after restart.

## Telegram

`cap_im_tg_select_best_photo()` now scores every PhotoSize by width/height,
file size and the selected quality target, ignores invalid entries, rejects
known-oversize entries, does not assume array order, and selects the closest
acceptable resolution/size. Missing `file_size` is handled as unknown rather
than as zero. Only the selected variant is downloaded; the existing attachment
queue and caption/session handling are preserved.

Supported image documents (JPEG/PNG/WebP/GIF by MIME or extension) are queued
through the same image path. HEIC/HEIF is rejected before download with a
localized message and no decoder dependency was added. A known-oversize
document is rejected before download with the requested RU/EN message. Unknown
size is still bounded by the existing download limit; an oversize download is
removed and reported.

The photo path keeps the existing `inspect_image`, session resolution, memory
reservation, media pipeline and Live Progress. Progress stages use:
`📥 Receiving photo`, `🖼 Preparing image`, `🧠 Analyzing image`,
`✍️ Forming answer`. The generic `attachment_saved` reply is suppressed for
photos actually handled by analysis.

## Web UI

`src/utils/imageOptimization.ts` uses browser-native `createImageBitmap`,
Canvas/OffscreenCanvas and Blob conversion. It:
- limits source to 50 MiB and 60 MP;
- applies EXIF orientation through `imageOrientation: 'from-image'`;
- never upscales;
- keeps an already-acceptable image untouched;
- prefers PNG for PNG screenshots/text when it fits, then JPEG quality/resize
  loops (5 quality steps × at most 5 resolution steps);
- validates the final blob against the effective limit;
- processes files sequentially and releases ImageBitmap/canvas/object URLs.

`WebImPage` applies it to the single `onFiles` entry point, which covers picker,
drag/drop, paste and mobile picker. Attachment previews show source → target
resolution, original → final bytes, reduction percentage and processing status.

## Browser measurements (real Edge headless)

| Source | Input | Output | Dimensions | Time |
| --- | ---: | ---: | --- | ---: |
| iPhone-style JPEG | 5 641 176 B | Balanced 70 696 B | 4032×3024 → 1024×768 | 67 ms |
| Same | 5 641 176 B | Fast 83 879 B | 4032×3024 → 640×480 | 204 ms |
| Same | 5 641 176 B | High 484 575 B | 4032×3024 → 1600×1200 | 77 ms |
| EXIF orientation 6 | 192 012 B | 5 495 B | 3024×4032 → 768×1024 | — |
| PNG screenshot | 339 217 B | 125 940 B PNG | 1440×2560 → 576×1024 | — |
| 48 MP JPEG | 850 720 B | 12 007 B | 8000×6000 → 1024×768 | — |

All outputs were below their target limits. These are browser-side results; no
claim is made about a Telegram-recompressed PhotoSize.

## Diagnostics

Photo analysis logs a bounded `image_diag` line with source, quality, result,
duration and current minimum/free Internal/PSRAM. No image bytes, Base64 or
prompt text is logged. Browser-side metadata is not persisted to the device.

## Device build

- Firmware: **3 318 720 B** (previous build 3 312 496 B, +6 224 B).
- Frontend gzip: **213 812 B** (previous 211 792 B, +2 020 B).
- Application partition flashed; DATA not formatted; no erase_flash; no NVS
  schema destruction; Scheduler and existing automations untouched.
- Defaults verified: balanced / auto optimize true / 524288 B hard limit.
- Quality persistence verified: balanced → high → restart → high →
  balanced; final value restored to balanced.

## Limitations / not verified

- No live Telegram photo/document test: the bot token is masked and no
  disposable Telegram chat/token was available. Selection, caption, document
  detection and progress were compile-verified but not exercised end-to-end.
- No real 128/256/512 KiB Vision request through Telegram was possible for the
  same reason; the synthetic 96×96 diagnostic is not counted as proof.
- No device-side PSRAM/Internal peak numbers for a large real photo; browser
  timings and sizes above are the actual measurements obtained.
- Telegram retry to a smaller PhotoSize after an unknown-size download overflow
  is reported with a localized error but a multi-candidate retry loop is not
  implemented. Only the selected variant is downloaded.
- HEIC is intentionally rejected; no decoder was added.
- Image-quality UI was added to Web UI LLM settings; Telegram `/settings` does
  not yet expose the three quality profiles.
- Effective maximum is enforced by backend limits; the Web UI shows the
  configured limit and computes the same 512 KiB cap, but no separate read-only
  effective-max widget was added.
