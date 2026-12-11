/* Host-only mbedTLS SHA-256 shim backed by OpenSSL EVP for the files-API
 * streaming-hash regression. Not part of the firmware build. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <openssl/evp.h>

typedef struct {
    EVP_MD_CTX *ctx;
} mbedtls_sha256_context;

static inline void mbedtls_sha256_init(mbedtls_sha256_context *ctx)
{
    if (ctx) ctx->ctx = EVP_MD_CTX_new();
}

static inline int mbedtls_sha256_starts(mbedtls_sha256_context *ctx, int is224)
{
    (void)is224;
    return ctx && ctx->ctx && EVP_DigestInit_ex(ctx->ctx, EVP_sha256(), NULL) == 1 ? 0 : -1;
}

static inline int mbedtls_sha256_update(mbedtls_sha256_context *ctx,
                                        const unsigned char *input, size_t ilen)
{
    return ctx && ctx->ctx && EVP_DigestUpdate(ctx->ctx, input, ilen) == 1 ? 0 : -1;
}

static inline int mbedtls_sha256_finish(mbedtls_sha256_context *ctx,
                                        unsigned char output[32])
{
    unsigned int length = 0;

    return ctx && ctx->ctx &&
           EVP_DigestFinal_ex(ctx->ctx, output, &length) == 1 && length == 32 ? 0 : -1;
}

static inline void mbedtls_sha256_free(mbedtls_sha256_context *ctx)
{
    if (ctx) {
        EVP_MD_CTX_free(ctx->ctx);
        ctx->ctx = NULL;
    }
}
