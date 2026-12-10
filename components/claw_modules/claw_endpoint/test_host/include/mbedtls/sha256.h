#pragma once
/* Minimal mbedtls SHA-256 surface used by the LLM backends and the attachment
 * pin registry. */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MBEDTLS_ERR_SHA256_BAD_INPUT_DATA (-0x0074)

/* Streaming context: the firmware hashes attachment files without buffering
 * them, so the host harness must provide the same incremental API. */
typedef struct {
    uint32_t state[8];
    uint64_t total;
    unsigned char buffer[64];
    size_t buffered;
} mbedtls_sha256_context;

void mbedtls_sha256_init(mbedtls_sha256_context *ctx);
void mbedtls_sha256_free(mbedtls_sha256_context *ctx);
int mbedtls_sha256_starts(mbedtls_sha256_context *ctx, int is224);
int mbedtls_sha256_update(mbedtls_sha256_context *ctx,
                          const unsigned char *input, size_t size);
int mbedtls_sha256_finish(mbedtls_sha256_context *ctx, unsigned char output[32]);
int mbedtls_sha256(const unsigned char *input, size_t ilen,
                   unsigned char output[32], int is224);

#ifdef __cplusplus
}
#endif
