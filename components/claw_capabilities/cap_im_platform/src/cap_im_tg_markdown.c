/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Markdown -> Telegram HTML conversion used for agent answers.
 *
 * Kept free of ESP-IDF dependencies so the escaping and tag balance can be
 * unit-tested on the host: a malformed tag makes Telegram reject the whole
 * message, which is exactly the failure mode worth testing for.
 */
#include "cap_im_tg_markdown.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool failed;
} cap_im_tg_html_t;

static bool cap_im_tg_html_reserve(cap_im_tg_html_t *out, size_t extra)
{
    if (out->failed) {
        return false;
    }
    if (out->len + extra + 1 > out->cap) {
        size_t new_cap = out->cap ? out->cap * 2 : 512;

        while (new_cap < out->len + extra + 1) {
            new_cap *= 2;
        }
        char *tmp = realloc(out->buf, new_cap);
        if (!tmp) {
            out->failed = true;
            return false;
        }
        out->buf = tmp;
        out->cap = new_cap;
    }
    return true;
}

static void cap_im_tg_html_put(cap_im_tg_html_t *out, const char *text, size_t len)
{
    if (!cap_im_tg_html_reserve(out, len)) {
        return;
    }
    memcpy(out->buf + out->len, text, len);
    out->len += len;
    out->buf[out->len] = '\0';
}

static void cap_im_tg_html_puts(cap_im_tg_html_t *out, const char *text)
{
    cap_im_tg_html_put(out, text, strlen(text));
}

static void cap_im_tg_html_escape(cap_im_tg_html_t *out, const char *text, size_t len)
{
    size_t i;

    for (i = 0; i < len; i++) {
        switch (text[i]) {
        case '&':
            cap_im_tg_html_puts(out, "&amp;");
            break;
        case '<':
            cap_im_tg_html_puts(out, "&lt;");
            break;
        case '>':
            cap_im_tg_html_puts(out, "&gt;");
            break;
        default:
            cap_im_tg_html_put(out, &text[i], 1);
            break;
        }
    }
}

static bool cap_im_tg_is_url_start(const char *cursor)
{
    return cursor && (strncmp(cursor, "http://", 7) == 0 || strncmp(cursor, "https://", 8) == 0);
}

/**
 * Convert the small Markdown subset LLMs actually emit into Telegram HTML.
 * Fenced code blocks are copied verbatim (escaped) and never re-parsed.
 */
char *cap_im_tg_markdown_to_html(const char *markdown)
{
    cap_im_tg_html_t out = {0};
    const char *cursor;
    bool in_fence = false;

    if (!markdown) {
        return NULL;
    }
    if (!cap_im_tg_html_reserve(&out, 64)) {
        return NULL;
    }
    out.buf[0] = '\0';

    cursor = markdown;
    while (*cursor) {
        if (!in_fence && strncmp(cursor, "```", 3) == 0) {
            const char *line_end = strchr(cursor, '\n');
            size_t lang_len = line_end ? (size_t)(line_end - (cursor + 3)) : strlen(cursor + 3);

            cap_im_tg_html_puts(&out, "<pre><code>");
            in_fence = true;
            cursor += 3;
            while (lang_len > 0 && (*cursor == ' ' || *cursor == '\t')) {
                cursor++;
                lang_len--;
            }
            /* Skip the language tag: Telegram renders <pre><code> only. */
            cursor += lang_len;
            if (*cursor == '\n') {
                cursor++;
            }
            continue;
        }
        if (in_fence && strncmp(cursor, "```", 3) == 0) {
            cap_im_tg_html_puts(&out, "</code></pre>");
            in_fence = false;
            cursor += 3;
            if (*cursor == '\n') {
                cursor++;
            }
            continue;
        }
        if (in_fence) {
            const char *next = strstr(cursor, "```");
            size_t len = next ? (size_t)(next - cursor) : strlen(cursor);

            cap_im_tg_html_escape(&out, cursor, len);
            cursor += len;
            continue;
        }
        if (*cursor == '`') {
            const char *close = strchr(cursor + 1, '`');
            if (close && close > cursor + 1) {
                cap_im_tg_html_puts(&out, "<code>");
                cap_im_tg_html_escape(&out, cursor + 1, (size_t)(close - cursor - 1));
                cap_im_tg_html_puts(&out, "</code>");
                cursor = close + 1;
                continue;
            }
        }
        if (cursor[0] == '*' && cursor[1] == '*') {
            const char *close = strstr(cursor + 2, "**");
            if (close && close > cursor + 2) {
                cap_im_tg_html_puts(&out, "<b>");
                /* Nested emphasis inside bold is rare; keep it literal. */
                cap_im_tg_html_escape(&out, cursor + 2, (size_t)(close - cursor - 2));
                cap_im_tg_html_puts(&out, "</b>");
                cursor = close + 2;
                continue;
            }
        }
        if (*cursor == '[') {
            const char *close = strchr(cursor + 1, ']');
            const char *open = close && close[1] == '(' ? close + 2 : NULL;
            const char *end = open ? strchr(open, ')') : NULL;

            if (open && end && end > open && (size_t)(end - open) < 512) {
                cap_im_tg_html_puts(&out, "<a href=\"");
                cap_im_tg_html_escape(&out, open, (size_t)(end - open));
                cap_im_tg_html_puts(&out, "\">");
                cap_im_tg_html_escape(&out, cursor + 1, (size_t)(close - cursor - 1));
                cap_im_tg_html_puts(&out, "</a>");
                cursor = end + 1;
                continue;
            }
        }
        if (cap_im_tg_is_url_start(cursor)) {
            const char *end = cursor;

            while (*end && !isspace((unsigned char)*end) && *end != '<' && *end != '>') {
                end++;
            }
            if (end > cursor) {
                cap_im_tg_html_puts(&out, "<a href=\"");
                cap_im_tg_html_escape(&out, cursor, (size_t)(end - cursor));
                cap_im_tg_html_puts(&out, "\">");
                cap_im_tg_html_escape(&out, cursor, (size_t)(end - cursor));
                cap_im_tg_html_puts(&out, "</a>");
                cursor = end;
                continue;
            }
        }
        if (*cursor == '#' && (cursor == markdown || cursor[-1] == '\n')) {
            const char *end = strchr(cursor, '\n');
            size_t len = end ? (size_t)(end - cursor) : strlen(cursor);
            const char *text = cursor;

            while (*text == '#') {
                text++;
                len--;
            }
            while (len > 0 && *text == ' ') {
                text++;
                len--;
            }
            cap_im_tg_html_puts(&out, "<b>");
            cap_im_tg_html_escape(&out, text, len);
            cap_im_tg_html_puts(&out, "</b>");
            cursor += end ? (size_t)(end - cursor) : strlen(cursor);
            continue;
        }
        {
            char ch = *cursor++;

            if (ch == '&') {
                cap_im_tg_html_puts(&out, "&amp;");
            } else if (ch == '<') {
                cap_im_tg_html_puts(&out, "&lt;");
            } else if (ch == '>') {
                cap_im_tg_html_puts(&out, "&gt;");
            } else {
                cap_im_tg_html_put(&out, &ch, 1);
            }
        }
    }
    if (in_fence) {
        cap_im_tg_html_puts(&out, "</code></pre>");
    }
    if (out.failed) {
        free(out.buf);
        return NULL;
    }
    return out.buf;
}

