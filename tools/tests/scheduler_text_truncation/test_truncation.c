/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "truncate_function.inc"

static bool valid_utf8_tail(const char *text)
{
    const unsigned char *p = (const unsigned char *)text;

    while (*p) {
        size_t need;
        if ((*p & 0x80U) == 0) { p++; continue; }
        if ((*p & 0xE0U) == 0xC0U) need = 2;
        else if ((*p & 0xF0U) == 0xE0U) need = 3;
        else if ((*p & 0xF8U) == 0xF0U) need = 4;
        else return false;
        for (size_t i = 1; i < need; i++) {
            if ((p[i] & 0xC0U) != 0x80U) return false;
        }
        p += need;
    }
    return true;
}

int main(void)
{
    char out[8];
    copy_utf8_bounded(out, sizeof(out), "abcdef");
    assert(strcmp(out, "abcdef") == 0);
    copy_utf8_bounded(out, 5, "abcdef");
    assert(strcmp(out, "abcd") == 0);

    /* "Привет" is 12 UTF-8 bytes; a 6-byte buffer must end on a full glyph. */
    copy_utf8_bounded(out, 6, "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82");
    assert(valid_utf8_tail(out));
    assert(strcmp(out, "\xD0\x9F\xD1\x80") == 0);

    copy_utf8_bounded(out, 5, "\xD0\x9F\xD1\x80\xD0\xB8");
    assert(valid_utf8_tail(out));
    assert(strcmp(out, "\xD0\x9F\xD1\x80") == 0);

    copy_utf8_bounded(out, sizeof(out), "");
    assert(out[0] == '\0');
    copy_utf8_bounded(out, sizeof(out), NULL);
    assert(out[0] == '\0');

    /* A pre-existing truncated/invalid source must not be copied through. */
    copy_utf8_bounded(out, sizeof(out), "a\xD0");
    assert(strcmp(out, "a") == 0);
    copy_utf8_bounded(out, sizeof(out), "a\xFF" "b");
    assert(strcmp(out, "a") == 0);
    copy_utf8_bounded(out, sizeof(out), "\xD0\x9F\xD1");
    assert(strcmp(out, "\xD0\x9F") == 0);
    puts("PASS: scheduler text truncation preserves complete UTF-8 sequences");
    return 0;
}
