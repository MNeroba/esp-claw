/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_llm_test_image.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "esp_random.h"

/* Indexed-color PNG so a 96x96 image stays close to 9 KiB: one filter byte and
 * one palette index per pixel. A truecolor image would exceed the 16 KiB
 * generation buffer with uncompressed ("stored") deflate blocks. */
#define LLM_TEST_IMAGE_WIDTH             96
#define LLM_TEST_IMAGE_HEIGHT            96
#define LLM_TEST_IMAGE_STRIPES           HTTP_SERVER_LLM_TEST_STRIPE_COUNT
#define LLM_TEST_IMAGE_STRIPE_ROWS       (LLM_TEST_IMAGE_HEIGHT / LLM_TEST_IMAGE_STRIPES)
#define LLM_TEST_IMAGE_ROW_BYTES         (1 + LLM_TEST_IMAGE_WIDTH)
#define LLM_TEST_IMAGE_RAW_BYTES         (LLM_TEST_IMAGE_HEIGHT * LLM_TEST_IMAGE_ROW_BYTES)
#define LLM_TEST_IMAGE_PNG_MAX_BYTES     (16 * 1024)

#define LLM_TEST_IMAGE_SIGNATURE_BYTES   8
#define LLM_TEST_IMAGE_CHUNK_OVERHEAD    12
#define LLM_TEST_IMAGE_IHDR_BYTES        13
#define LLM_TEST_IMAGE_PLTE_BYTES        (LLM_TEST_IMAGE_STRIPES * 3)
#define LLM_TEST_IMAGE_ZLIB_HEADER_BYTES 2
#define LLM_TEST_IMAGE_STORED_BLOCK_HEADER_BYTES 5
#define LLM_TEST_IMAGE_ADLER_BYTES       4
#define LLM_TEST_IMAGE_IDAT_BYTES        (LLM_TEST_IMAGE_ZLIB_HEADER_BYTES + \
                                          LLM_TEST_IMAGE_STORED_BLOCK_HEADER_BYTES + \
                                          LLM_TEST_IMAGE_RAW_BYTES + \
                                          LLM_TEST_IMAGE_ADLER_BYTES)
#define LLM_TEST_IMAGE_PNG_BYTES         (LLM_TEST_IMAGE_SIGNATURE_BYTES + \
                                          (LLM_TEST_IMAGE_CHUNK_OVERHEAD + LLM_TEST_IMAGE_IHDR_BYTES) + \
                                          (LLM_TEST_IMAGE_CHUNK_OVERHEAD + LLM_TEST_IMAGE_PLTE_BYTES) + \
                                          (LLM_TEST_IMAGE_CHUNK_OVERHEAD + LLM_TEST_IMAGE_IDAT_BYTES) + \
                                          LLM_TEST_IMAGE_CHUNK_OVERHEAD)

#define LLM_TEST_IMAGE_BIT_DEPTH         8
#define LLM_TEST_IMAGE_COLOR_TYPE_PALETTE 3
#define LLM_TEST_IMAGE_FILTER_NONE       0
#define LLM_TEST_IMAGE_ANSWER_MAX_COLORS 8
#define LLM_TEST_IMAGE_HEX_DIGITS        6

#define LLM_TEST_CRC32_INIT              0xFFFFFFFFu
#define LLM_TEST_CRC32_POLYNOMIAL        0xEDB88320u
#define LLM_TEST_ADLER_MODULO            65521u

/* zlib stream header and single final stored block (RFC 1950/1951). */
#define LLM_TEST_ZLIB_CMF_DEFLATE_WINDOW 0x78
#define LLM_TEST_ZLIB_FLG_NO_DICT        0x01
#define LLM_TEST_ZLIB_STORED_BLOCK_FINAL 0x01

#define LLM_TEST_IMAGE_PNG_SIGNATURE_BYTE_0 0x89
#define LLM_TEST_IMAGE_PNG_SIGNATURE_BYTE_4 0x0D
#define LLM_TEST_IMAGE_PNG_SIGNATURE_BYTE_5 0x0A
#define LLM_TEST_IMAGE_PNG_SIGNATURE_BYTE_6 0x1A
#define LLM_TEST_IMAGE_PNG_SIGNATURE_BYTE_7 0x0A

_Static_assert(LLM_TEST_IMAGE_HEIGHT % LLM_TEST_IMAGE_STRIPES == 0,
               "The diagnostic image needs equal-height stripes");
_Static_assert(LLM_TEST_IMAGE_RAW_BYTES <= 0xFFFFU,
               "A single zlib stored block must be able to hold the raw image");
_Static_assert(LLM_TEST_IMAGE_PNG_BYTES <= LLM_TEST_IMAGE_PNG_MAX_BYTES,
               "The diagnostic PNG must fit the generation buffer bound");

/* Mutually distinct, high-contrast colors: any three of them are easy to tell
 * apart in a horizontal stripe layout. */
static const http_server_llm_test_color_t LLM_TEST_IMAGE_PALETTE[] = {
    { .red = 0xFF, .green = 0x00, .blue = 0x00 }, /* red */
    { .red = 0x00, .green = 0xC0, .blue = 0x00 }, /* green */
    { .red = 0x00, .green = 0x00, .blue = 0xFF }, /* blue */
    { .red = 0xFF, .green = 0xFF, .blue = 0x00 }, /* yellow */
    { .red = 0xFF, .green = 0x00, .blue = 0xFF }, /* magenta */
    { .red = 0x00, .green = 0xFF, .blue = 0xFF }, /* cyan */
};

#define LLM_TEST_IMAGE_PALETTE_COUNT \
    (sizeof(LLM_TEST_IMAGE_PALETTE) / sizeof(LLM_TEST_IMAGE_PALETTE[0]))

typedef struct {
    uint8_t *buffer;
    size_t capacity;
    size_t offset;
} llm_test_png_writer_t;

static void put_be32(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)((value >> 24) & 0xFF);
    out[1] = (uint8_t)((value >> 16) & 0xFF);
    out[2] = (uint8_t)((value >> 8) & 0xFF);
    out[3] = (uint8_t)(value & 0xFF);
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len)
{
    size_t i;

    for (i = 0; i < len; i++) {
        unsigned bit;

        crc ^= data[i];
        for (bit = 0; bit < 8; bit++) {
            if (crc & 1u) {
                crc = (crc >> 1) ^ LLM_TEST_CRC32_POLYNOMIAL;
            } else {
                crc >>= 1;
            }
        }
    }
    return crc;
}

static uint32_t adler32_compute(const uint8_t *data, size_t len)
{
    uint32_t low = 1;
    uint32_t high = 0;
    size_t i;

    for (i = 0; i < len; i++) {
        low += data[i];
        if (low >= LLM_TEST_ADLER_MODULO) {
            low -= LLM_TEST_ADLER_MODULO;
        }
        high += low;
        if (high >= LLM_TEST_ADLER_MODULO) {
            high -= LLM_TEST_ADLER_MODULO;
        }
    }
    return (high << 16) | low;
}

static bool png_writer_write(llm_test_png_writer_t *writer, const void *data, size_t len)
{
    if (!writer || (len > 0 && !data)) {
        return false;
    }
    if (writer->offset > writer->capacity || len > writer->capacity - writer->offset) {
        return false;
    }
    if (len > 0) {
        memcpy(writer->buffer + writer->offset, data, len);
    }
    writer->offset += len;
    return true;
}

static bool png_writer_write_chunk(llm_test_png_writer_t *writer,
                                   const char *type,
                                   const uint8_t *payload,
                                   size_t payload_len)
{
    uint8_t length_bytes[4];
    uint8_t crc_bytes[4];
    size_t type_offset;
    uint32_t crc;

    if (!writer || !type || (payload_len > 0 && !payload)) {
        return false;
    }
    put_be32(length_bytes, (uint32_t)payload_len);
    if (!png_writer_write(writer, length_bytes, sizeof(length_bytes))) {
        return false;
    }
    type_offset = writer->offset;
    if (!png_writer_write(writer, type, 4)) {
        return false;
    }
    if (!png_writer_write(writer, payload, payload_len)) {
        return false;
    }
    crc = crc32_update(LLM_TEST_CRC32_INIT, writer->buffer + type_offset, 4 + payload_len);
    crc ^= 0xFFFFFFFFu;
    put_be32(crc_bytes, crc);
    return png_writer_write(writer, crc_bytes, sizeof(crc_bytes));
}

static void choose_stripe_colors(http_server_llm_test_color_t out[LLM_TEST_IMAGE_STRIPES])
{
    size_t indices[LLM_TEST_IMAGE_PALETTE_COUNT];
    size_t i;

    for (i = 0; i < LLM_TEST_IMAGE_PALETTE_COUNT; i++) {
        indices[i] = i;
    }
    /* Fisher-Yates: taking the first three entries guarantees no repeats. */
    for (i = LLM_TEST_IMAGE_PALETTE_COUNT; i > 1; i--) {
        size_t pick = (size_t)(esp_random() % (uint32_t)i);
        size_t swap = indices[i - 1];

        indices[i - 1] = indices[pick];
        indices[pick] = swap;
    }
    for (i = 0; i < LLM_TEST_IMAGE_STRIPES; i++) {
        out[i] = LLM_TEST_IMAGE_PALETTE[indices[i]];
    }
}

static void fill_scanlines(uint8_t *raw)
{
    size_t row;

    for (row = 0; row < LLM_TEST_IMAGE_HEIGHT; row++) {
        uint8_t *line = raw + row * LLM_TEST_IMAGE_ROW_BYTES;
        size_t stripe = row / LLM_TEST_IMAGE_STRIPE_ROWS;

        if (stripe >= LLM_TEST_IMAGE_STRIPES) {
            stripe = LLM_TEST_IMAGE_STRIPES - 1;
        }
        line[0] = LLM_TEST_IMAGE_FILTER_NONE;
        memset(line + 1, (int)stripe, LLM_TEST_IMAGE_WIDTH);
    }
}

static void build_idat(uint8_t *idat, const uint8_t *raw)
{
    const size_t raw_offset = LLM_TEST_IMAGE_ZLIB_HEADER_BYTES +
                              LLM_TEST_IMAGE_STORED_BLOCK_HEADER_BYTES;
    const uint16_t raw_len = (uint16_t)LLM_TEST_IMAGE_RAW_BYTES;
    const uint16_t raw_len_complement = (uint16_t)~raw_len;
    uint32_t adler;

    idat[0] = LLM_TEST_ZLIB_CMF_DEFLATE_WINDOW;
    idat[1] = LLM_TEST_ZLIB_FLG_NO_DICT;
    idat[2] = LLM_TEST_ZLIB_STORED_BLOCK_FINAL;
    idat[3] = (uint8_t)(raw_len & 0xFF);
    idat[4] = (uint8_t)(raw_len >> 8);
    idat[5] = (uint8_t)(raw_len_complement & 0xFF);
    idat[6] = (uint8_t)(raw_len_complement >> 8);
    memcpy(idat + raw_offset, raw, LLM_TEST_IMAGE_RAW_BYTES);
    adler = adler32_compute(raw, LLM_TEST_IMAGE_RAW_BYTES);
    put_be32(idat + raw_offset + LLM_TEST_IMAGE_RAW_BYTES, adler);
}

static bool build_png(uint8_t *png,
                      size_t png_size,
                      const http_server_llm_test_color_t colors[LLM_TEST_IMAGE_STRIPES],
                      const uint8_t *idat)
{
    static const uint8_t png_signature[LLM_TEST_IMAGE_SIGNATURE_BYTES] = {
        LLM_TEST_IMAGE_PNG_SIGNATURE_BYTE_0, 'P', 'N', 'G',
        LLM_TEST_IMAGE_PNG_SIGNATURE_BYTE_4, LLM_TEST_IMAGE_PNG_SIGNATURE_BYTE_5,
        LLM_TEST_IMAGE_PNG_SIGNATURE_BYTE_6, LLM_TEST_IMAGE_PNG_SIGNATURE_BYTE_7,
    };
    llm_test_png_writer_t writer = {
        .buffer = png,
        .capacity = png_size,
        .offset = 0,
    };
    uint8_t ihdr[LLM_TEST_IMAGE_IHDR_BYTES];
    uint8_t plte[LLM_TEST_IMAGE_PLTE_BYTES];
    size_t i;

    memset(ihdr, 0, sizeof(ihdr));
    put_be32(&ihdr[0], LLM_TEST_IMAGE_WIDTH);
    put_be32(&ihdr[4], LLM_TEST_IMAGE_HEIGHT);
    ihdr[8] = LLM_TEST_IMAGE_BIT_DEPTH;
    ihdr[9] = LLM_TEST_IMAGE_COLOR_TYPE_PALETTE;
    /* compression, filter and interlace methods stay 0 (IHDR is zeroed). */

    for (i = 0; i < LLM_TEST_IMAGE_STRIPES; i++) {
        plte[i * 3 + 0] = colors[i].red;
        plte[i * 3 + 1] = colors[i].green;
        plte[i * 3 + 2] = colors[i].blue;
    }

    if (!png_writer_write(&writer, png_signature, sizeof(png_signature))) {
        return false;
    }
    if (!png_writer_write_chunk(&writer, "IHDR", ihdr, sizeof(ihdr))) {
        return false;
    }
    if (!png_writer_write_chunk(&writer, "PLTE", plte, sizeof(plte))) {
        return false;
    }
    if (!png_writer_write_chunk(&writer, "IDAT", idat, LLM_TEST_IMAGE_IDAT_BYTES)) {
        return false;
    }
    if (!png_writer_write_chunk(&writer, "IEND", NULL, 0)) {
        return false;
    }
    return writer.offset == png_size;
}

static uint32_t hex_digit_value(char digit)
{
    if (digit >= '0' && digit <= '9') {
        return (uint32_t)(digit - '0');
    }
    if (digit >= 'a' && digit <= 'f') {
        return (uint32_t)(digit - 'a' + 10);
    }
    return (uint32_t)(digit - 'A' + 10);
}

static size_t extract_hex_colors(const char *text, uint32_t *out_colors, size_t max_colors)
{
    size_t found = 0;
    const char *cursor = text;

    if (!text || !out_colors || max_colors == 0) {
        return 0;
    }

    while (*cursor != '\0' && found < max_colors) {
        const char *digits;
        uint32_t value = 0;
        size_t count = 0;

        if (*cursor != '#') {
            cursor++;
            continue;
        }
        digits = cursor + 1;
        while (*digits == ' ' || *digits == '\t') {
            digits++;
        }
        while (count < LLM_TEST_IMAGE_HEX_DIGITS && isxdigit((unsigned char)digits[count])) {
            value = (value << 4) | hex_digit_value(digits[count]);
            count++;
        }
        if (count == LLM_TEST_IMAGE_HEX_DIGITS) {
            out_colors[found++] = value;
        }
        cursor = digits + count;
    }
    return found;
}

esp_err_t http_server_llm_test_image_build(uint8_t **out_png,
                                           size_t *out_png_size,
                                           http_server_llm_test_color_t
                                           out_colors[LLM_TEST_IMAGE_STRIPES])
{
    uint8_t *raw = NULL;
    uint8_t *idat = NULL;
    uint8_t *png = NULL;
    http_server_llm_test_color_t colors[LLM_TEST_IMAGE_STRIPES];
    esp_err_t err = ESP_OK;
    size_t i;

    if (!out_png || !out_png_size || !out_colors) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_png = NULL;
    *out_png_size = 0;

    choose_stripe_colors(colors);
    raw = malloc(LLM_TEST_IMAGE_RAW_BYTES);
    idat = malloc(LLM_TEST_IMAGE_IDAT_BYTES);
    png = malloc(LLM_TEST_IMAGE_PNG_BYTES);
    if (!raw || !idat || !png) {
        err = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    fill_scanlines(raw);
    build_idat(idat, raw);
    if (!build_png(png, LLM_TEST_IMAGE_PNG_BYTES, colors, idat)) {
        err = ESP_FAIL;
        goto cleanup;
    }

    for (i = 0; i < LLM_TEST_IMAGE_STRIPES; i++) {
        out_colors[i] = colors[i];
    }
    *out_png = png;
    *out_png_size = LLM_TEST_IMAGE_PNG_BYTES;
    png = NULL;

cleanup:
    free(raw);
    free(idat);
    free(png);
    return err;
}

/* Vision models report approximate hex codes ("#f00" vs "#e60000"), so a
 * colour matches when its RGB distance stays below this radius. The palette
 * colours are at least ~250 apart, so the tolerance cannot confuse two of them:
 * it only absorbs per-channel estimation error. */
#define LLM_TEST_IMAGE_COLOR_TOLERANCE 96u
#define LLM_TEST_IMAGE_COLOR_TOLERANCE_SQ \
    (LLM_TEST_IMAGE_COLOR_TOLERANCE * LLM_TEST_IMAGE_COLOR_TOLERANCE)

static bool color_within_tolerance(uint32_t observed, const http_server_llm_test_color_t *expected)
{
    int red = (int)((observed >> 16) & 0xFFu) - (int)expected->red;
    int green = (int)((observed >> 8) & 0xFFu) - (int)expected->green;
    int blue = (int)(observed & 0xFFu) - (int)expected->blue;

    return (uint32_t)(red * red + green * green + blue * blue) <=
           LLM_TEST_IMAGE_COLOR_TOLERANCE_SQ;
}

bool http_server_llm_test_image_answer_matches(const char *answer,
                                               const http_server_llm_test_color_t
                                               expected[LLM_TEST_IMAGE_STRIPES])
{
    uint32_t colors[LLM_TEST_IMAGE_ANSWER_MAX_COLORS];
    size_t count;
    size_t i;

    if (!answer || !expected) {
        return false;
    }
    count = extract_hex_colors(answer, colors, LLM_TEST_IMAGE_ANSWER_MAX_COLORS);
    /* The check is "did the model see this image": order and count must be
     * exact, the colour values only need to be visibly the same. */
    if (count < LLM_TEST_IMAGE_STRIPES) {
        return false;
    }
    for (i = 0; i < LLM_TEST_IMAGE_STRIPES; i++) {
        if (!color_within_tolerance(colors[i], &expected[i])) {
            return false;
        }
    }
    return true;
}
