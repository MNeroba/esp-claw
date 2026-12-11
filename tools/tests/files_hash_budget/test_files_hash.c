/* SPDX-License-Identifier: Apache-2.0 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include "mbedtls/sha256.h"

#include "hash_function.inc"

int main(int argc, char **argv)
{
    char hex[65];

    if (argc != 3) {
        fprintf(stderr, "usage: %s <file> <max_bytes>\n", argv[0]);
        return 2;
    }
    if (!files_sha256_file(argv[1], (size_t)strtoull(argv[2], NULL, 10), hex)) {
        puts("FAIL");
        return 1;
    }
    puts(hex);
    return 0;
}
