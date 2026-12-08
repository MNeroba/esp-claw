/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#define CAP_IM_TG_HTML_MAX_OPEN_TAGS 16
#define CAP_IM_TG_HTML_TAG_NAME_MAX 16

/** Convert the supported Markdown subset to Telegram HTML (heap string). */
char *cap_im_tg_markdown_to_html(const char *markdown);

/** Telegram measures the visible/entity-decoded text, not the HTML markup.
 *  This stream splits rendered HTML into chunks of at most `limit` visible
 *  UTF-16 code units, closing and reopening tags at boundaries. It reuses one
 *  bounded chunk buffer; the source HTML remains owned by the caller. */
typedef struct {
    const char *start;
    size_t len;
    char name[CAP_IM_TG_HTML_TAG_NAME_MAX];
} cap_im_tg_open_tag_t;

typedef struct {
    const char *source;
    size_t cursor;
    size_t limit;
    cap_im_tg_open_tag_t open[CAP_IM_TG_HTML_MAX_OPEN_TAGS];
    size_t open_count;
    char *chunk;
    size_t chunk_cap;
    size_t chunk_len;
    bool done;
} cap_im_tg_html_stream_t;

#define CAP_IM_TG_HTML_ERR_INVALID (-1)
#define CAP_IM_TG_HTML_ERR_NOMEM   (-2)
int cap_im_tg_html_stream_init(cap_im_tg_html_stream_t *stream,
                               const char *html,
                               size_t max_visible_units);
/** @return 1 for a chunk, 0 when finished, negative esp_err_t on error. */
int cap_im_tg_html_stream_next(cap_im_tg_html_stream_t *stream,
                               const char **out_chunk,
                               size_t *out_len);
void cap_im_tg_html_stream_free(cap_im_tg_html_stream_t *stream);

/** Strip Telegram HTML to plain visible text (heap string). */
char *cap_im_tg_html_to_plain(const char *html);
