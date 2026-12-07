#pragma once
/* Minimal mbedtls SHA-256 surface used by the LLM backends. */
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MBEDTLS_ERR_SHA256_BAD_INPUT_DATA (-0x0074)

int mbedtls_sha256(const unsigned char *input, size_t ilen,
                   unsigned char output[32], int is224);

#ifdef __cplusplus
}
#endif
