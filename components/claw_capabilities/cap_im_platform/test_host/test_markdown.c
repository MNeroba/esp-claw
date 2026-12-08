/*
 * Host test for the Telegram Markdown -> HTML renderer.
 *
 * Telegram rejects a message whose markup is unbalanced and the firmware then
 * falls back to plain text, so the checks below focus on escaping and tag
 * balance rather than cosmetic output.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/cap_im_tg_markdown.h"

static int s_failures;

static void expect_contains(const char *input, const char *needle)
{
    char *out = cap_im_tg_markdown_to_html(input);

    if (!out || !strstr(out, needle)) {
        printf("FAIL: %s\n  expected: %s\n  actual:   %s\n",
               input, needle, out ? out : "(null)");
        s_failures++;
    }
    free(out);
}

static void expect_absent(const char *input, const char *needle)
{
    char *out = cap_im_tg_markdown_to_html(input);

    if (out && strstr(out, needle)) {
        printf("FAIL: %s\n  must not contain: %s\n  actual: %s\n", input, needle, out);
        s_failures++;
    }
    free(out);
}

static int count_occurrences(const char *text, const char *needle)
{
    int count = 0;
    const char *cursor = text;

    while ((cursor = strstr(cursor, needle)) != NULL) {
        count++;
        cursor += strlen(needle);
    }
    return count;
}

static void expect_balanced(const char *input)
{
    static const char *const pairs[][2] = {
        { "<b>", "</b>" }, { "<i>", "</i>" }, { "<code>", "</code>" },
        { "<pre>", "</pre>" }, { "<a ", "</a>" },
    };
    char *out = cap_im_tg_markdown_to_html(input);

    if (!out) {
        printf("FAIL: %s produced no output\n", input);
        s_failures++;
        return;
    }
    for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
        int open = count_occurrences(out, pairs[i][0]);
        int close = count_occurrences(out, pairs[i][1]);

        if (open != close) {
            printf("FAIL: %s unbalanced %s (%d vs %d): %s\n",
                   input, pairs[i][0], open, close, out);
            s_failures++;
        }
    }
    free(out);
}


static size_t visible_units(const char *html)
{
    size_t units = 0;
    const char *p = html;
    while (*p) {
        if (*p == '<') {
            const char *end = strchr(p, '>');
            if (end) { p = end + 1; continue; }
        }
        if (*p == '&') {
            const char *end = strchr(p, ';');
            if (end && end - p < 12) { units++; p = end + 1; continue; }
        }
        unsigned char c = (unsigned char)*p;
        if (c < 0x80) { units++; p++; }
        else if (c < 0xE0) { units++; p += 2; }
        else if (c < 0xF0) { units++; p += 3; }
        else { units += 2; p += 4; }
    }
    return units;
}

static void expect_split(void)
{
    char md[20000];
    size_t used = 0;
    used += (size_t)snprintf(md + used, sizeof(md) - used, "## Заголовок\n\n**Жирный** и *курсив*.\n\n- пункт 😀\n- второй\n\n```c\nint x = 1;\n```\n\n");
    while (used + 80 < sizeof(md)) {
        used += (size_t)snprintf(md + used, sizeof(md) - used,
                                 "Длинный абзац с кириллицей, латышским (āēīū) и emoji 😀. ");
    }
    char *html = cap_im_tg_markdown_to_html(md);
    assert(html != NULL);
    cap_im_tg_html_stream_t stream;
    assert(cap_im_tg_html_stream_init(&stream, html, 120) == 0);

    size_t chunks = 0;
    const char *chunk;
    size_t len;
    int n;
    while ((n = cap_im_tg_html_stream_next(&stream, &chunk, &len)) == 1) {
        assert(len > 0);
        assert(visible_units(chunk) <= 120);
        int b = count_occurrences(chunk, "<b>");
        int cb = count_occurrences(chunk, "</b>");
        int pre = count_occurrences(chunk, "<pre>");
        int cpre = count_occurrences(chunk, "</pre>");
        assert(b == cb);
        assert(pre == cpre);
        chunks++;
    }
    assert(n == 0);
    assert(chunks > 1);
    cap_im_tg_html_stream_free(&stream);
    free(html);
}

static void expect_unicode_limits(void)
{
    const char *md = "😀😀😀 **āēīū** <&>";
    char *html = cap_im_tg_markdown_to_html(md);
    assert(html != NULL);
    cap_im_tg_html_stream_t stream;
    assert(cap_im_tg_html_stream_init(&stream, html, 20) == 0);
    const char *chunk;
    size_t len;
    while (cap_im_tg_html_stream_next(&stream, &chunk, &len) == 1) {
        assert(visible_units(chunk) <= 20);
    }
    cap_im_tg_html_stream_free(&stream);
    free(html);
}

static void expect_html_attrs(void)
{
    char *out = cap_im_tg_markdown_to_html("[q](https://e.com/?a=\"b\"&c=<d>)");
    assert(out != NULL);
    assert(strstr(out, "&quot;") != NULL);
    assert(strstr(out, "&amp;") != NULL);
    free(out);
}
int main(void)
{
    expect_contains("a < b & c > d", "a &lt; b &amp; c &gt; d");
    expect_contains("**bold** text", "<b>bold</b>");
    expect_contains("`a<b>`", "<code>a&lt;b&gt;</code>");
    expect_contains("[label](https://example.com)", "<a href=\"https://example.com\">label</a>");
    expect_contains("see https://example.com now", "<a href=\"https://example.com\">https://example.com</a>");
    expect_contains("# Title\nbody", "<b>Title</b>");
    expect_contains("```\n<script>&\n```", "&lt;script&gt;&amp;");
    expect_absent("```\n**not bold**\n```", "<b>");
    expect_absent("2 * 3 * 4", "<i>");

    /* Unterminated constructs must stay literal instead of producing a tag. */
    expect_absent("**unterminated", "<b>");
    expect_absent("[label](unterminated", "<a href");
    expect_absent("`unterminated", "<code>");

    expect_balanced("**bold** and `code` and [x](https://e.com)");
    expect_balanced("```\nfenced\n```\nafter **bold**");
    expect_balanced("a < b **c** [d](https://e.com)");
    expect_balanced("**unterminated *nested** tail");
    expect_split();
    expect_unicode_limits();
    expect_html_attrs();
    expect_contains("Привет, **мир**!", "<b>мир</b>");
    expect_contains("Короткий *курсив* и [ссылка](https://example.com/ā)", "<i>курсив</i>");
    expect_contains("```python\nprint('Привет')\n```", "<pre><code>print('Привет')");
    {
        char digest[12000];
        size_t used = 0;
        while (used + 160 < sizeof(digest)) {
            used += (size_t)snprintf(digest + used, sizeof(digest) - used,
                "## Дайджест\nНовость с **акцентом**, ссылкой [источник](https://example.com/1) и 😀.\n\n");
        }
        char *html = cap_im_tg_markdown_to_html(digest);
        assert(html != NULL);
        cap_im_tg_html_stream_t stream;
        assert(cap_im_tg_html_stream_init(&stream, html, 4000) == 0);
        const char *chunk;
        size_t len;
        int chunks = 0;
        while (cap_im_tg_html_stream_next(&stream, &chunk, &len) == 1) {
            assert(visible_units(chunk) <= 4000);
            chunks++;
        }
        assert(chunks > 1);
        cap_im_tg_html_stream_free(&stream);
        free(html);
    }

    printf("markdown tests: %s\n", s_failures == 0 ? "PASS" : "FAIL");
    return s_failures == 0 ? 0 : 1;
}
