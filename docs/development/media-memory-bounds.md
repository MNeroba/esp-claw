# Media payload memory bounds

The LLM media pipeline does not decode images. It verifies the encoded bytes
(PNG/JPEG/GIF/WebP signature, pinned SHA-256 and optional attachment manifest),
then builds one `data:<mime>;base64,<payload>` string. Memory therefore scales
with the **encoded file size**, not with pixel dimensions.

## Host measurements

Measured by `tools/tests/llm_memory_lifetime` through the production
`claw_media_prepare_asset()` for both a local path and inline bytes, with a
512 KiB `image_max_bytes` limit:

| Encoded image | data-URL payload | Payload / input | Raw + payload peak |
|---|---:|---:|---:|
| 128 KiB | 174,786 B | 1.33x | ≈ 305 KiB |
| 256 KiB | 349,550 B | 1.33x | ≈ 605 KiB |
| 512 KiB | 699,074 B | 1.33x | ≈ 1.21 MiB |

The peak column counts the temporary raw file buffer plus the base64 data URL,
which coexist while the URL is built. The request JSON/transport may add another
copy. A file one byte over `image_max_bytes` is rejected with
`ESP_ERR_INVALID_SIZE` before encoding.

## Limits

* Web Chat image validation caps individual and aggregate bytes at 512 KiB.
* `image_max_bytes` is the model/backend limit; the default remains unchanged.
* The data URL is allocated in one block; no image decode buffer is allocated by
  this pipeline.
* These are host measurements. PSRAM/internal-heap placement and the real
  request peak still require the board; see the stabilization hardware gates.
