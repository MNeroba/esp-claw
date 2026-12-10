#pragma once

/* Host adapter for the ESP-IDF mbedtls SHA-256 surface. The test-only build
 * links OpenSSL so the production streaming digest is exercised by a real
 * FIPS 180-4 implementation rather than a mock hash. */
#include <openssl/sha.h>
#include <stddef.h>

typedef SHA256_CTX mbedtls_sha256_context;

static inline void mbedtls_sha256_init(mbedtls_sha256_context *ctx)
{
    (void)ctx;
}

static inline void mbedtls_sha256_free(mbedtls_sha256_context *ctx)
{
    (void)ctx;
}

static inline int mbedtls_sha256_starts(mbedtls_sha256_context *ctx, int is224)
{
    return !is224 && SHA256_Init(ctx) ? 0 : -1;
}

static inline int mbedtls_sha256_update(mbedtls_sha256_context *ctx,
                                        const unsigned char *input,
                                        size_t size)
{
    return SHA256_Update(ctx, input, size) ? 0 : -1;
}

static inline int mbedtls_sha256_finish(mbedtls_sha256_context *ctx,
                                        unsigned char output[32])
{
    return SHA256_Final(output, ctx) ? 0 : -1;
}

static inline int mbedtls_sha256(const unsigned char *input, size_t size,
                                 unsigned char output[32], int is224)
{
    return !is224 && SHA256(input, size, output) ? 0 : -1;
}
