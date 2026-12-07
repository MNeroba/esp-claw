/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "llm/media/claw_media_pipeline.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "mbedtls/base64.h"

#define CLAW_MEDIA_DATA_URL_PREFIX "data:"
#define CLAW_MEDIA_BASE64_MARKER   ";base64,"
/* Offset of the "WEBP" fourcc inside a RIFF container ("RIFF" + size). */
#define CLAW_MEDIA_WEBP_TAG_OFFSET 8U

static const char *const k_supported_image_mimes[] = {
    "image/png",
    "image/jpeg",
    "image/gif",
    "image/webp",
};

static char *dup_printf(const char *fmt, ...)
{
    va_list args;
    va_list copy;
    int needed;
    char *buf;

    va_start(args, fmt);
    va_copy(copy, args);
    needed = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (needed < 0) {
        va_end(args);
        return NULL;
    }

    buf = calloc(1, (size_t)needed + 1);
    if (!buf) {
        va_end(args);
        return NULL;
    }

    vsnprintf(buf, (size_t)needed + 1, fmt, args);
    va_end(args);
    return buf;
}

static const char *image_mime_from_path(const char *path)
{
    const char *dot;

    if (!path || !path[0]) {
        return NULL;
    }

    dot = strrchr(path, '.');
    if (!dot) {
        return NULL;
    }

    if (strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0) {
        return "image/jpeg";
    }
    if (strcasecmp(dot, ".png") == 0) {
        return "image/png";
    }
    if (strcasecmp(dot, ".gif") == 0) {
        return "image/gif";
    }
    if (strcasecmp(dot, ".webp") == 0) {
        return "image/webp";
    }

    return NULL;
}

static bool image_mime_is_supported(const char *mime)
{
    size_t i;

    if (!mime || !mime[0]) {
        return false;
    }
    for (i = 0; i < sizeof(k_supported_image_mimes) / sizeof(k_supported_image_mimes[0]); i++) {
        if (strcasecmp(mime, k_supported_image_mimes[i]) == 0) {
            return true;
        }
    }
    return false;
}

/** Identify the container from its magic bytes. Returns NULL when the prefix
 *  is too short or not a known image signature, in which case the declared
 *  MIME type is trusted as-is. */
static const char *image_mime_from_signature(const uint8_t *bytes, size_t byte_count)
{
    static const uint8_t png_signature[] = { 0x89, 0x50, 0x4E, 0x47 };
    static const uint8_t jpeg_signature[] = { 0xFF, 0xD8, 0xFF };
    static const uint8_t gif_signature[] = { 'G', 'I', 'F', '8' };
    static const uint8_t webp_riff_signature[] = { 'R', 'I', 'F', 'F' };
    static const uint8_t webp_tag[] = { 'W', 'E', 'B', 'P' };

    if (!bytes) {
        return NULL;
    }
    if (byte_count >= sizeof(png_signature) &&
            memcmp(bytes, png_signature, sizeof(png_signature)) == 0) {
        return "image/png";
    }
    if (byte_count >= sizeof(jpeg_signature) &&
            memcmp(bytes, jpeg_signature, sizeof(jpeg_signature)) == 0) {
        return "image/jpeg";
    }
    if (byte_count >= sizeof(gif_signature) &&
            memcmp(bytes, gif_signature, sizeof(gif_signature)) == 0) {
        return "image/gif";
    }
    if (byte_count >= CLAW_MEDIA_WEBP_TAG_OFFSET + sizeof(webp_tag) &&
            memcmp(bytes, webp_riff_signature, sizeof(webp_riff_signature)) == 0 &&
            memcmp(bytes + CLAW_MEDIA_WEBP_TAG_OFFSET, webp_tag, sizeof(webp_tag)) == 0) {
        return "image/webp";
    }
    return NULL;
}

/** Build "data:<mime>;base64,<payload>" with a single allocation.
 *
 *  The base64 encoder writes directly after the prefix, so no intermediate
 *  raw/encoded buffer exists. Sizes are checked against SIZE_MAX before any
 *  addition or allocation because "((n + 2) / 3) * 4" overflows for large n. */
static esp_err_t build_data_url(const uint8_t *bytes,
                                size_t byte_count,
                                const char *mime,
                                claw_media_prepared_t *out_prepared,
                                char **out_error_message)
{
    size_t prefix_len;
    size_t encoded_len;
    size_t total_len;
    size_t encoded_written = 0;
    char *payload = NULL;
    int written;

    if (!bytes || byte_count == 0 || !mime || !mime[0]) {
        *out_error_message = dup_printf("Media data is incomplete");
        return ESP_ERR_INVALID_ARG;
    }

    /* Guard the additions below as well as (byte_count + 2) itself. */
    if (byte_count > SIZE_MAX / 2) {
        *out_error_message = dup_printf("Media is too large to encode");
        return ESP_ERR_INVALID_SIZE;
    }
    encoded_len = ((byte_count + 2) / 3) * 4;
    prefix_len = strlen(CLAW_MEDIA_DATA_URL_PREFIX) + strlen(mime) +
                 strlen(CLAW_MEDIA_BASE64_MARKER);
    if (encoded_len > SIZE_MAX - prefix_len - 1) {
        *out_error_message = dup_printf("Media is too large to encode");
        return ESP_ERR_INVALID_SIZE;
    }
    total_len = prefix_len + encoded_len + 1;

    payload = calloc(1, total_len);
    if (!payload) {
        *out_error_message = dup_printf("Out of memory building media payload");
        return ESP_ERR_NO_MEM;
    }

    written = snprintf(payload, prefix_len + 1, "%s%s%s",
                       CLAW_MEDIA_DATA_URL_PREFIX, mime, CLAW_MEDIA_BASE64_MARKER);
    if (written < 0 || (size_t)written != prefix_len) {
        free(payload);
        *out_error_message = dup_printf("Failed to build media data URL prefix");
        return ESP_FAIL;
    }

    /* The remaining capacity is exactly encoded_len + 1 (payload bytes plus
     * the terminating NUL), which is what mbedtls requires. */
    if (mbedtls_base64_encode((unsigned char *)payload + prefix_len,
                              encoded_len + 1,
                              &encoded_written,
                              bytes,
                              byte_count) != 0) {
        free(payload);
        *out_error_message = dup_printf("Failed to base64-encode media");
        return ESP_FAIL;
    }
    payload[prefix_len + encoded_written] = '\0';

    out_prepared->kind = CLAW_MEDIA_PREPARED_KIND_DATA_URL;
    out_prepared->payload = payload;
    out_prepared->original_size = byte_count;
    strlcpy(out_prepared->mime_type, mime, sizeof(out_prepared->mime_type));
    return ESP_OK;
}

static esp_err_t prepare_local_path_asset(const claw_media_asset_t *asset,
                                          size_t image_max_bytes,
                                          claw_media_prepared_t *out_prepared,
                                          char **out_error_message)
{
    struct stat st = {0};
    FILE *file = NULL;
    unsigned char *raw = NULL;
    size_t read_len;
    const char *mime;
    esp_err_t err;

    if (!asset->path || !asset->path[0]) {
        *out_error_message = dup_printf("media path is empty");
        return ESP_ERR_INVALID_ARG;
    }
    if (asset->path[0] != '/') {
        *out_error_message = dup_printf("media path must be an absolute path");
        return ESP_ERR_INVALID_ARG;
    }

    mime = asset->mime_type ? asset->mime_type : image_mime_from_path(asset->path);
    if (!mime) {
        *out_error_message = dup_printf("Only local jpg/jpeg/png/gif/webp files are supported");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (stat(asset->path, &st) != 0) {
        *out_error_message = dup_printf("Media file not found: %s", asset->path);
        return ESP_ERR_NOT_FOUND;
    }
    if (st.st_size <= 0) {
        *out_error_message = dup_printf("Media file is empty: %s", asset->path);
        return ESP_ERR_INVALID_SIZE;
    }
    if ((size_t)st.st_size > image_max_bytes) {
        *out_error_message = dup_printf("Media file is too large (%ld bytes > %u bytes)",
                                        (long)st.st_size,
                                        (unsigned)image_max_bytes);
        return ESP_ERR_INVALID_SIZE;
    }

    file = fopen(asset->path, "rb");
    if (!file) {
        *out_error_message = dup_printf("Failed to open media file: %s", asset->path);
        return ESP_FAIL;
    }

    raw = malloc((size_t)st.st_size);
    if (!raw) {
        *out_error_message = dup_printf("Out of memory reading media");
        fclose(file);
        return ESP_ERR_NO_MEM;
    }

    read_len = fread(raw, 1, (size_t)st.st_size, file);
    fclose(file);
    if (read_len != (size_t)st.st_size) {
        free(raw);
        *out_error_message = dup_printf("Failed to read full media file: %s", asset->path);
        return ESP_FAIL;
    }

    err = build_data_url(raw, (size_t)st.st_size, mime, out_prepared, out_error_message);
    free(raw);
    return err;
}

static esp_err_t prepare_inline_asset(const claw_media_asset_t *asset,
                                      const claw_llm_model_profile_t *profile,
                                      size_t image_max_bytes,
                                      claw_media_prepared_t *out_prepared,
                                      char **out_error_message)
{
    const char *detected_mime;

    if (!asset->bytes) {
        *out_error_message = dup_printf("Media image bytes are missing");
        return ESP_ERR_INVALID_ARG;
    }
    if (asset->byte_count == 0) {
        *out_error_message = dup_printf("Media image is empty");
        return ESP_ERR_INVALID_ARG;
    }
    if (!asset->mime_type || !asset->mime_type[0]) {
        *out_error_message = dup_printf("Media image MIME type is missing");
        return ESP_ERR_INVALID_ARG;
    }
    if (!image_mime_is_supported(asset->mime_type)) {
        *out_error_message = dup_printf("Unsupported media MIME type: %s "
                                        "(supported: image/png, image/jpeg, image/gif, image/webp)",
                                        asset->mime_type);
        return ESP_ERR_NOT_SUPPORTED;
    }
    /* Inline bytes always become a data: URL, which these profiles reject. */
    if (profile->image_remote_url_only) {
        *out_error_message = dup_printf("Selected profile only supports remote image URLs");
        return ESP_ERR_NOT_SUPPORTED;
    }
    /* Trust the declared type only when the magic bytes do not contradict it. */
    detected_mime = image_mime_from_signature(asset->bytes, asset->byte_count);
    if (detected_mime && strcasecmp(detected_mime, asset->mime_type) != 0) {
        *out_error_message = dup_printf("Media content is %s but the declared MIME type is %s",
                                        detected_mime,
                                        asset->mime_type);
        return ESP_ERR_INVALID_ARG;
    }
    if (asset->byte_count > image_max_bytes) {
        *out_error_message = dup_printf("Media image is too large (%lu bytes > %u bytes)",
                                        (unsigned long)asset->byte_count,
                                        (unsigned)image_max_bytes);
        return ESP_ERR_INVALID_SIZE;
    }

    return build_data_url(asset->bytes, asset->byte_count, asset->mime_type,
                          out_prepared, out_error_message);
}

esp_err_t claw_media_prepare_asset(const claw_media_asset_t *asset,
                                   const claw_llm_model_profile_t *profile,
                                   size_t image_max_bytes,
                                   claw_media_prepared_t *out_prepared,
                                   char **out_error_message)
{
    if (out_prepared) {
        memset(out_prepared, 0, sizeof(*out_prepared));
    }
    if (out_error_message) {
        *out_error_message = NULL;
    }
    if (!asset || !profile || !out_prepared || !out_error_message) {
        return ESP_ERR_INVALID_ARG;
    }

    if (asset->kind == CLAW_MEDIA_ASSET_KIND_REMOTE_URL) {
        if (!asset->url || !asset->url[0]) {
            *out_error_message = dup_printf("media url is empty");
            return ESP_ERR_INVALID_ARG;
        }
        out_prepared->kind = CLAW_MEDIA_PREPARED_KIND_REMOTE_URL;
        out_prepared->payload = strdup(asset->url);
        if (!out_prepared->payload) {
            *out_error_message = dup_printf("Out of memory copying media URL");
            return ESP_ERR_NO_MEM;
        }
        return ESP_OK;
    }

    if (asset->kind == CLAW_MEDIA_ASSET_KIND_INLINE_BYTES) {
        return prepare_inline_asset(asset, profile, image_max_bytes,
                                    out_prepared, out_error_message);
    }

    if (asset->kind != CLAW_MEDIA_ASSET_KIND_LOCAL_PATH) {
        *out_error_message = dup_printf("Unsupported media asset kind");
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (profile->image_remote_url_only) {
        *out_error_message = dup_printf("Selected profile only supports remote image URLs");
        return ESP_ERR_NOT_SUPPORTED;
    }

    return prepare_local_path_asset(asset, image_max_bytes, out_prepared, out_error_message);
}

void claw_media_prepared_free(claw_media_prepared_t *prepared)
{
    if (!prepared) {
        return;
    }

    free(prepared->payload);
    memset(prepared, 0, sizeof(*prepared));
}
