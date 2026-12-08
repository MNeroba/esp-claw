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

## Hotfix 1.0.1

- An effective image limit of zero now blocks the download before Telegram
  `getFile`/HTTP work starts and reports a localized storage error. The shared
  download helper no longer substitutes a 2 MiB limit when passed zero.
- Telegram download failure logs omit the full Bot API URL (and therefore the
  bot token).
- Web Chat now removes every file uploaded earlier in the same batch when a
  later file fails type validation or browser optimization, not only when the
  upload promise rejects.
- Browser compression uses `min(preset.targetBytes, effectiveMaxBytes)`.
  Already-acceptable small files remain untouched; files that fit the effective
  ceiling but exceed the profile target are compressed to the profile target.
- Telegram photo download now retries at most two smaller PhotoSize variants
  selected from the same message when the first variant exceeds the download
  limit. If none succeeds, a localized size/download error is sent.
- Photo Live Progress is finished on zero-limit, download, retry-exhaustion,
  payload-build and analysis error paths.

Measured browser target check: a 1 024×768 JPEG of 513 692 B compressed to
258 973 B at Balanced (256 KiB target); a 1 618 B/300×200 JPEG was returned
unchanged; with auto-optimization disabled the 513 692 B file was returned
unchanged (it is below the 512 KiB effective ceiling).

## Diagnostics

Photo analysis logs a bounded `image_diag` line with source, quality, result,
duration and current minimum/free Internal/PSRAM. No image bytes, Base64 or
prompt text is logged. Browser-side metadata is not persisted to the device.

## Device build

- Firmware: **3 320 240 B** (Image Optimization baseline 3 318 720 B,
  hotfix +1 520 B; original baseline 3 312 496 B).
- Frontend gzip: **213 841 B** (hotfix +29 B; original 211 792 B).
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
- Telegram retry is bounded to the selected variant plus two smaller declared
  variants; it is not a general re-encode or arbitrary re-download loop.
- HEIC is intentionally rejected; no decoder was added.
- Image-quality UI was added to Web UI LLM settings; Telegram `/settings` does
  not yet expose the three quality profiles.
- Effective maximum is enforced by backend limits; the Web UI shows the
  configured limit and computes the same 512 KiB cap, but no separate read-only
  effective-max widget was added.
