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

    printf("markdown tests: %s\n", s_failures == 0 ? "PASS" : "FAIL");
    return s_failures == 0 ? 0 : 1;
}
