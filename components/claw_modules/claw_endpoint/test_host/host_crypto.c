/*
 * Host implementations of the small mbedtls surface the firmware uses.
 * SHA-256 follows FIPS 180-4; BASE64 follows RFC 4648 with padding.
 */
#include <stdint.h>
#include <string.h>

#include "mbedtls/base64.h"
#include "mbedtls/sha256.h"

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#define ROTR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
#define CH(x, y, z) (((x) & (y)) ^ (~(x) & (z)))
#define MAJ(x, y, z) (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define BSIG0(x) (ROTR(x, 2) ^ ROTR(x, 13) ^ ROTR(x, 22))
#define BSIG1(x) (ROTR(x, 6) ^ ROTR(x, 11) ^ ROTR(x, 25))
#define SSIG0(x) (ROTR(x, 7) ^ ROTR(x, 18) ^ ((x) >> 3))
#define SSIG1(x) (ROTR(x, 17) ^ ROTR(x, 19) ^ ((x) >> 10))

static void sha256_block(uint32_t state[8], const unsigned char block[64])
{
    uint32_t w[64];
    uint32_t a, b, c, d, e, f, g, h;

    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) | (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        w[i] = SSIG1(w[i - 2]) + w[i - 7] + SSIG0(w[i - 15]) + w[i - 16];
    }

    a = state[0]; b = state[1]; c = state[2]; d = state[3];
    e = state[4]; f = state[5]; g = state[6]; h = state[7];

    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + BSIG1(e) + CH(e, f, g) + K256[i] + w[i];
        uint32_t t2 = BSIG0(a) + MAJ(a, b, c);
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }

    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

int mbedtls_sha256(const unsigned char *input, size_t ilen,
                   unsigned char output[32], int is224)
{
    uint32_t state[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };
    unsigned char block[64];
    unsigned char padded[128];
    size_t full = ilen / 64;
    size_t rest = ilen - full * 64;
    size_t pad_len = rest < 56 ? 64 : 128;
    uint64_t bits = (uint64_t)ilen * 8;

    if (!input && ilen) {
        return MBEDTLS_ERR_SHA256_BAD_INPUT_DATA;
    }
    if (is224) {
        /* The firmware never asks for SHA-224; reject instead of lying. */
        return MBEDTLS_ERR_SHA256_BAD_INPUT_DATA;
    }

    for (size_t i = 0; i < full; i++) {
        sha256_block(state, input + i * 64);
    }

    memset(padded, 0, sizeof(padded));
    if (rest) {
        memcpy(padded, input + full * 64, rest);
    }
    padded[rest] = 0x80;
    for (int i = 0; i < 8; i++) {
        padded[pad_len - 1 - i] = (unsigned char)(bits >> (8 * i));
    }
    memcpy(block, padded, 64);
    sha256_block(state, block);
    if (pad_len > 64) {
        memcpy(block, padded + 64, 64);
        sha256_block(state, block);
    }

    for (int i = 0; i < 8; i++) {
        output[i * 4] = (unsigned char)(state[i] >> 24);
        output[i * 4 + 1] = (unsigned char)(state[i] >> 16);
        output[i * 4 + 2] = (unsigned char)(state[i] >> 8);
        output[i * 4 + 3] = (unsigned char)state[i];
    }
    return 0;
}

static void sha256_write_output(const uint32_t state[8], unsigned char output[32])
{
    for (int i = 0; i < 8; i++) {
        output[i * 4] = (unsigned char)(state[i] >> 24);
        output[i * 4 + 1] = (unsigned char)(state[i] >> 16);
        output[i * 4 + 2] = (unsigned char)(state[i] >> 8);
        output[i * 4 + 3] = (unsigned char)state[i];
    }
}

void mbedtls_sha256_init(mbedtls_sha256_context *ctx)
{
    if (ctx) {
        memset(ctx, 0, sizeof(*ctx));
    }
}

void mbedtls_sha256_free(mbedtls_sha256_context *ctx)
{
    if (ctx) {
        memset(ctx, 0, sizeof(*ctx));
    }
}

int mbedtls_sha256_starts(mbedtls_sha256_context *ctx, int is224)
{
    static const uint32_t iv[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };

    if (!ctx || is224) {
        return MBEDTLS_ERR_SHA256_BAD_INPUT_DATA;
    }
    memcpy(ctx->state, iv, sizeof(iv));
    ctx->total = 0;
    ctx->buffered = 0;
    return 0;
}

int mbedtls_sha256_update(mbedtls_sha256_context *ctx,
                          const unsigned char *input, size_t size)
{
    const unsigned char *cursor = input;

    if (!ctx || (!input && size)) {
        return MBEDTLS_ERR_SHA256_BAD_INPUT_DATA;
    }
    if (size == 0) {
        return 0;
    }
    ctx->total += size;
    if (ctx->buffered) {
        size_t take = sizeof(ctx->buffer) - ctx->buffered;

        if (take > size) {
            take = size;
        }
        memcpy(ctx->buffer + ctx->buffered, cursor, take);
        ctx->buffered += take;
        cursor += take;
        size -= take;
        if (ctx->buffered == sizeof(ctx->buffer)) {
            sha256_block(ctx->state, ctx->buffer);
            ctx->buffered = 0;
        }
    }
    while (size >= sizeof(ctx->buffer)) {
        sha256_block(ctx->state, cursor);
        cursor += sizeof(ctx->buffer);
        size -= sizeof(ctx->buffer);
    }
    if (size) {
        memcpy(ctx->buffer, cursor, size);
        ctx->buffered = size;
    }
    return 0;
}

int mbedtls_sha256_finish(mbedtls_sha256_context *ctx, unsigned char output[32])
{
    unsigned char padded[128];
    size_t rest;
    size_t pad_len;
    uint64_t bits;

    if (!ctx || !output) {
        return MBEDTLS_ERR_SHA256_BAD_INPUT_DATA;
    }
    rest = ctx->buffered;
    pad_len = rest < 56 ? 64 : 128;
    bits = ctx->total * 8;
    memset(padded, 0, sizeof(padded));
    if (rest) {
        memcpy(padded, ctx->buffer, rest);
    }
    padded[rest] = 0x80;
    for (int i = 0; i < 8; i++) {
        padded[pad_len - 1 - i] = (unsigned char)(bits >> (8 * i));
    }
    sha256_block(ctx->state, padded);
    if (pad_len > 64) {
        sha256_block(ctx->state, padded + 64);
    }
    sha256_write_output(ctx->state, output);
    return 0;
}

static const char B64_ALPHABET[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int mbedtls_base64_encode(unsigned char *dst, size_t dlen, size_t *olen,
                          const unsigned char *src, size_t slen)
{
    size_t needed = ((slen + 2) / 3) * 4;

    if (olen) {
        *olen = needed;
    }
    if (dlen < needed + 1) {
        return MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL;
    }
    if (!dst || (!src && slen)) {
        return MBEDTLS_ERR_BASE64_INVALID_CHARACTER;
    }

    size_t out = 0;
    for (size_t i = 0; i < slen; i += 3) {
        size_t remain = slen - i;
        uint32_t value = (uint32_t)src[i] << 16;
        if (remain > 1) value |= (uint32_t)src[i + 1] << 8;
        if (remain > 2) value |= (uint32_t)src[i + 2];

        dst[out++] = (unsigned char)B64_ALPHABET[(value >> 18) & 0x3F];
        dst[out++] = (unsigned char)B64_ALPHABET[(value >> 12) & 0x3F];
        dst[out++] = remain > 1 ? (unsigned char)B64_ALPHABET[(value >> 6) & 0x3F] : '=';
        dst[out++] = remain > 2 ? (unsigned char)B64_ALPHABET[value & 0x3F] : '=';
    }
    dst[out] = '\0';
    if (olen) {
        *olen = out;
    }
    return 0;
}

static int b64_value(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

int mbedtls_base64_decode(unsigned char *dst, size_t dlen, size_t *olen,
                          const unsigned char *src, size_t slen)
{
    size_t out = 0;
    uint32_t value = 0;
    int bits = 0;
    size_t padding = 0;

    for (size_t i = 0; i < slen; i++) {
        unsigned char c = src[i];
        int v;
        if (c == '\r' || c == '\n' || c == ' ' || c == '\t') {
            continue;
        }
        if (c == '=') {
            padding++;
            continue;
        }
        v = b64_value(c);
        if (v < 0) {
            return MBEDTLS_ERR_BASE64_INVALID_CHARACTER;
        }
        value = (value << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (out >= dlen) {
                if (olen) *olen = out + 1;
                return MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL;
            }
            dst[out++] = (unsigned char)((value >> bits) & 0xFF);
        }
        if (padding) {
            return MBEDTLS_ERR_BASE64_INVALID_CHARACTER;
        }
    }
    if (olen) {
        *olen = out;
    }
    return 0;
}
