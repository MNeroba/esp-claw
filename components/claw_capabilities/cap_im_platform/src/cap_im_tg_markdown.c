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
#include <stdio.h>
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

static void cap_im_tg_html_escape_attr(cap_im_tg_html_t *out, const char *text, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        switch (text[i]) {
        case '&': cap_im_tg_html_puts(out, "&amp;"); break;
        case '<': cap_im_tg_html_puts(out, "&lt;"); break;
        case '>': cap_im_tg_html_puts(out, "&gt;"); break;
        case '"': cap_im_tg_html_puts(out, "&quot;"); break;
        default: cap_im_tg_html_put(out, &text[i], 1); break;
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
        if ((cursor == markdown || cursor[-1] == '\n') &&
                (cursor[0] == '-' || cursor[0] == '+' || cursor[0] == '*') &&
                cursor[1] == ' ') {
            cap_im_tg_html_puts(&out, "• ");
            cursor += 2;
            continue;
        }
        if (cursor[0] == '*' && cursor[1] != '*') {
            const char *close = strchr(cursor + 1, '*');
            if (close && close > cursor + 2 && close[-1] != ' ' &&
                    cursor[1] != ' ' && !memchr(cursor + 1, '\n', (size_t)(close - cursor - 1))) {
                cap_im_tg_html_puts(&out, "<i>");
                cap_im_tg_html_escape(&out, cursor + 1, (size_t)(close - cursor - 1));
                cap_im_tg_html_puts(&out, "</i>");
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
                cap_im_tg_html_escape_attr(&out, open, (size_t)(end - open));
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
                cap_im_tg_html_escape_attr(&out, cursor, (size_t)(end - cursor));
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


/* ------------------------------------------------------------------------ */
/* HTML chunking for Telegram's visible-text limit                          */
/* ------------------------------------------------------------------------ */

static bool cap_im_tg_tag_at(const char *s, size_t *out_len, bool *out_closing,
                             bool *out_self_closing, char *name, size_t name_size)
{
    const char *end;
    const char *p;
    size_t n = 0;

    if (!s || s[0] != '<' || !name || name_size == 0) return false;
    end = strchr(s, '>');
    if (!end) return false;
    *out_len = (size_t)(end - s) + 1;
    *out_closing = s[1] == '/';
    *out_self_closing = end > s && end[-1] == '/';
    p = s + (*out_closing ? 2 : 1);
    while (*p && *p != '>' && *p != ' ' && *p != '/' && *p != '\n') {
        if (n + 1 < name_size) name[n++] = *p;
        p++;
    }
    name[n] = '\0';
    if (n == 0) return false;
    for (size_t i = 0; i < n; i++) name[i] = (char)tolower((unsigned char)name[i]);
    return true;
}

static size_t cap_im_tg_utf8_width(const char *s, size_t *out_len)
{
    unsigned char c = (unsigned char)s[0];

    if (c < 0x80) {
        *out_len = 1;
        return 1;
    }
    if (c >= 0xC2 && c <= 0xDF && ((unsigned char)s[1] & 0xC0) == 0x80) {
        *out_len = 2;
        return 1;
    }
    if (c >= 0xE0 && c <= 0xEF && ((unsigned char)s[1] & 0xC0) == 0x80 &&
            ((unsigned char)s[2] & 0xC0) == 0x80) {
        *out_len = 3;
        return 1;
    }
    if (c >= 0xF0 && c <= 0xF4 && ((unsigned char)s[1] & 0xC0) == 0x80 &&
            ((unsigned char)s[2] & 0xC0) == 0x80 && ((unsigned char)s[3] & 0xC0) == 0x80) {
        *out_len = 4;
        return 2; /* non-BMP: two UTF-16 code units */
    }
    *out_len = 1;
    return 1;
}

static bool cap_im_tg_entity_at(const char *s, size_t *out_len)
{
    const char *end;

    if (!s || s[0] != '&') return false;
    end = s + 1;
    while (*end && *end != ';' && (size_t)(end - s) < 12) end++;
    if (*end != ';' || end == s + 1) return false;
    *out_len = (size_t)(end - s) + 1;
    return true;
}

static bool cap_im_tg_chunk_reserve(cap_im_tg_html_stream_t *stream, size_t extra)
{
    if (!stream) return false;
    if (stream->chunk_cap < extra + 1) {
        size_t cap = stream->chunk_cap ? stream->chunk_cap : 512;
        while (cap < extra + 1) cap *= 2;
        char *next = realloc(stream->chunk, cap);
        if (!next) return false;
        stream->chunk = next;
        stream->chunk_cap = cap;
    }
    return true;
}

static bool cap_im_tg_chunk_append(cap_im_tg_html_stream_t *stream,
                                   const char *text, size_t len)
{
    size_t used = stream->chunk_len;
    if (!cap_im_tg_chunk_reserve(stream, used + len)) return false;
    if (used == 0 && stream->chunk) stream->chunk[0] = '\0';
    memcpy(stream->chunk + used, text, len);
    stream->chunk[used + len] = '\0';
    stream->chunk_len = used + len;
    return true;
}

int cap_im_tg_html_stream_init(cap_im_tg_html_stream_t *stream,
                               const char *html,
                               size_t max_visible_units)
{
    if (!stream || !html || max_visible_units == 0) return CAP_IM_TG_HTML_ERR_INVALID;
    memset(stream, 0, sizeof(*stream));
    stream->source = html;
    stream->limit = max_visible_units;
    return 0;
}

int cap_im_tg_html_stream_next(cap_im_tg_html_stream_t *stream,
                               const char **out_chunk,
                               size_t *out_len)
{
    if (!stream || !out_chunk || !out_len) return CAP_IM_TG_HTML_ERR_INVALID;
    if (stream->done) return 0;

    const char *source = stream->source;
    size_t cursor = stream->cursor;
    size_t pos = cursor;
    size_t visible = 0;
    size_t last_para = 0, last_nl = 0, last_space = 0;
    bool previous_was_newline = false;

    if (!source[cursor]) {
        stream->done = true;
        return 0;
    }

    while (source[pos]) {
        size_t consumed = 0;
        size_t units = 1;
        bool is_tag = false;
        bool closing = false;
        bool self_closing = false;
        char name[CAP_IM_TG_HTML_TAG_NAME_MAX];

        if (source[pos] == '<' &&
                cap_im_tg_tag_at(source + pos, &consumed, &closing, &self_closing, name, sizeof(name))) {
            is_tag = true;
            units = 0;
        } else if (cap_im_tg_entity_at(source + pos, &consumed)) {
            units = 1;
        } else {
            units = cap_im_tg_utf8_width(source + pos, &consumed);
        }
        if (consumed == 0) break;
        if (visible + units > stream->limit && visible > 0) break;
        visible += units;
        pos += consumed;
        if (!is_tag) {
            if (source[pos - 1] == '\n') {
                last_nl = pos;
                if (previous_was_newline) last_para = pos;
                previous_was_newline = true;
            } else {
                previous_was_newline = false;
                if (source[pos - 1] == ' ') last_space = pos;
            }
        }
    }

    size_t cut = pos;
    if (source[pos]) {
        size_t minimum = stream->limit / 4;
        if (last_para >= cursor + minimum) cut = last_para;
        else if (last_nl >= cursor + minimum) cut = last_nl;
        else if (last_space >= cursor + minimum) cut = last_space;
        if (cut <= cursor) cut = pos;
    }

    stream->chunk_len = 0;
    if (stream->chunk) stream->chunk[0] = '\0';
    for (size_t i = 0; i < stream->open_count; i++) {
        if (!cap_im_tg_chunk_append(stream, stream->open[i].start, stream->open[i].len)) {
            cap_im_tg_html_stream_free(stream);
            return CAP_IM_TG_HTML_ERR_NOMEM;
        }
    }

    size_t scan = cursor;
    while (scan < cut) {
        size_t consumed = 0;
        bool closing = false;
        bool self_closing = false;
        char name[CAP_IM_TG_HTML_TAG_NAME_MAX];
        if (source[scan] == '<' &&
                cap_im_tg_tag_at(source + scan, &consumed, &closing, &self_closing, name, sizeof(name))) {
            if (!cap_im_tg_chunk_append(stream, source + scan, consumed)) {
                cap_im_tg_html_stream_free(stream);
                return CAP_IM_TG_HTML_ERR_NOMEM;
            }
            if (closing) {
                if (stream->open_count > 0 &&
                        strcmp(stream->open[stream->open_count - 1].name, name) == 0) {
                    stream->open_count--;
                }
            } else if (!self_closing && strcmp(name, "br") != 0 &&
                       stream->open_count < CAP_IM_TG_HTML_MAX_OPEN_TAGS) {
                strlcpy(stream->open[stream->open_count].name, name,
                        sizeof(stream->open[0].name));
                stream->open[stream->open_count].start = source + scan;
                stream->open[stream->open_count].len = consumed;
                stream->open_count++;
            }
            scan += consumed;
        } else if (cap_im_tg_entity_at(source + scan, &consumed)) {
            if (!cap_im_tg_chunk_append(stream, source + scan, consumed)) {
                cap_im_tg_html_stream_free(stream);
                return CAP_IM_TG_HTML_ERR_NOMEM;
            }
            scan += consumed;
        } else {
            consumed = 1;
            (void)cap_im_tg_utf8_width(source + scan, &consumed);
            if (!cap_im_tg_chunk_append(stream, source + scan, consumed)) {
                cap_im_tg_html_stream_free(stream);
                return CAP_IM_TG_HTML_ERR_NOMEM;
            }
            scan += consumed;
        }
    }

    for (size_t i = stream->open_count; i > 0; i--) {
        char close_tag[CAP_IM_TG_HTML_TAG_NAME_MAX + 4];
        int n = snprintf(close_tag, sizeof(close_tag), "</%s>", stream->open[i - 1].name);
        if (n > 0 && (size_t)n < sizeof(close_tag) &&
                !cap_im_tg_chunk_append(stream, close_tag, (size_t)n)) {
            cap_im_tg_html_stream_free(stream);
            return CAP_IM_TG_HTML_ERR_NOMEM;
        }
    }

    stream->cursor = cut;
    if (!source[stream->cursor]) stream->done = true;
    *out_chunk = stream->chunk;
    *out_len = stream->chunk_len;
    return 1;
}

void cap_im_tg_html_stream_free(cap_im_tg_html_stream_t *stream)
{
    if (!stream) return;
    free(stream->chunk);
    memset(stream, 0, sizeof(*stream));
}

char *cap_im_tg_html_to_plain(const char *html)
{
    cap_im_tg_html_t out = {0};
    const char *cursor;

    if (!html) return NULL;
    if (!cap_im_tg_html_reserve(&out, 64)) return NULL;
    out.buf[0] = '\0';
    cursor = html;
    while (*cursor) {
        size_t consumed = 0;
        if (*cursor == '<') {
            const char *end = strchr(cursor, '>');
            if (end) {
                cursor = end + 1;
                continue;
            }
        }
        if (cap_im_tg_entity_at(cursor, &consumed)) {
            if (strncmp(cursor, "&amp;", 5) == 0) cap_im_tg_html_puts(&out, "&");
            else if (strncmp(cursor, "&lt;", 4) == 0) cap_im_tg_html_puts(&out, "<");
            else if (strncmp(cursor, "&gt;", 4) == 0) cap_im_tg_html_puts(&out, ">");
            else if (strncmp(cursor, "&quot;", 6) == 0) cap_im_tg_html_puts(&out, "\"");
            else cap_im_tg_html_put(&out, cursor, consumed);
            cursor += consumed;
            continue;
        }
        cap_im_tg_html_put(&out, cursor, 1);
        cursor++;
    }
    if (out.failed) {
        free(out.buf);
        return NULL;
    }
    return out.buf;
}
