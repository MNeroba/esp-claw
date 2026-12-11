/* SPDX-License-Identifier: Apache-2.0 */
/* Host regression for the strict HTTP JSON request-body validator (SEC-01).
 * Uses the production helper and the bundled cJSON source; no ESP-IDF. */
#include "http_server_json_body.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define ARRAY_LEN(value) (sizeof(value) / sizeof((value)[0]))

static void expect_ok_n(const char *body, size_t length)
{
    cJSON *root = (cJSON *)0x1;

    assert(http_server_json_body_parse(body, length, &root) ==
           HTTP_SERVER_JSON_BODY_OK);
    assert(root != NULL);
    cJSON_Delete(root);
}

static void expect_ok(const char *body)
{
    expect_ok_n(body, strlen(body));
}

static void expect_invalid_n(const char *body, size_t length)
{
    cJSON *root = (cJSON *)0x1;

    assert(http_server_json_body_parse(body, length, &root) ==
           HTTP_SERVER_JSON_BODY_INVALID);
    assert(root == NULL);
}

static void expect_invalid(const char *body)
{
    expect_invalid_n(body, strlen(body));
}

static void test_valid_payloads(void)
{
    static const char no_terminator[] = {'{', '}', ' '};

    /* Ordinary mutation payloads keep their exact previous accept behavior. */
    expect_ok("{}");
    expect_ok("{\"path\":\"/notes.txt\",\"recursive\":true}");
    expect_ok("{\"enabled\":false}");
    expect_ok("{\"session\":\"0123456789abcdef0123456789abcdef\","
              "\"text\":\"hello\",\"files\":[\"a.png\",\"b.png\"]}");
    expect_ok("{\"outer\":{\"a\":1,\"b\":[true,null,\"s\"]},"
              "\"matrix\":[[1,2],[3,4]],\"objects\":[{\"a\":1},{\"b\":2}]}");
    expect_ok("{\"a\":[{\"b\":1},{\"b\":2}]}");
    expect_ok("{\"a\":1,\"b\":{\"a\":2}}");
    expect_ok("{\"empty_object\":{},\"empty_array\":[],\"empty_key\":{\"\":1}}");
    /* The validator preserves cJSON's ordinary root-value acceptance; each
     * mutation handler still enforces its own required root/field types. */
    expect_ok("[1,2,3,[4,5],{\"k\":\"v\"}]");
    expect_ok("[1,1,\"x\",\"x\",{\"a\":1,\"b\":2}]");
    expect_ok("true");
    expect_ok("false");
    expect_ok("null");
    expect_ok("42");
    expect_ok("-1.5e+2");
    expect_ok("\"text\"");

    /* Escaped strings and escaped keys are decoded before duplicate checks. */
    expect_ok("{\"quote\":\"a\\\"b\",\"backslash\":\"a\\\\b\","
              "\"slash\":\"a\\/b\",\"controls\":\"\\b\\f\\n\\r\\t\","
              "\"unicode\":\"\\u00e9\"}");
    expect_ok("{\"a\\u0062c\":1,\"x\":2}");
    expect_ok("{\"\\u0061\":1,\"b\":2}");
    expect_ok("{\"a\\\\b\":1,\"a\":2}");
    expect_ok("{\"a\\/b\":1,\"ab\":2,\"a\\tb\":3}");

    /* Literal UTF-8, escaped Unicode and emoji stay ordinary. */
    expect_ok("{\"\xd0\xba\xd0\xbb\xd1\x8e\xd1\x87\":"
              "\"\xd0\xb7\xd0\xbd\xd0\xb0\xd1\x87\"}");
    expect_ok("{\"caf\xc3\xa9\":\"\xf0\x9f\x98\x80\"}");

    /* JSON whitespace after the one document is still accepted. */
    expect_ok("{\"a\":1} \t\r\n");
    expect_ok_n("{} ", 3);
    expect_ok_n(no_terminator, sizeof(no_terminator));

    /* More object members than the inline sort threshold. */
    expect_ok("{\"k0\":0,\"k1\":1,\"k2\":2,\"k3\":3,\"k4\":4,\"k5\":5,"
              "\"k6\":6,\"k7\":7,\"k8\":8,\"k9\":9,\"k10\":10,\"k11\":11}");
}

static void test_duplicate_keys(void)
{
    expect_invalid("{\"a\":1,\"a\":2}");
    expect_invalid("{\"a\":1,\"b\":2,\"a\":3}");
    expect_invalid("{\"a\":1,\"a\":\"different type\"}");
    expect_invalid("{\"\":1,\"\":2}");

    /* Recursive objects, including objects nested in arrays. */
    expect_invalid("{\"outer\":{\"x\":1,\"x\":2}}");
    expect_invalid("{\"outer\":{\"inner\":{\"x\":1,\"x\":2}}}");
    expect_invalid("{\"files\":[{\"path\":\"a\"},{\"path\":\"b\",\"path\":\"c\"}]}");
    expect_invalid("{\"a\":[[{\"b\":1,\"b\":2}]]}");

    /* Escaped and Unicode spellings of the same decoded key collide. */
    expect_invalid("{\"a\":1,\"\\u0061\":2}");
    expect_invalid("{\"a\\\"b\":1,\"a\\\"b\":2}");
    expect_invalid("{\"a\\/b\":1,\"a/b\":2}");
    expect_invalid("{\"a\\tb\":1,\"a\\u0009b\":2}");
    expect_invalid("{\"caf\xc3\xa9\":1,\"caf\\u00e9\":2}");
    expect_invalid("{\"\xf0\x9f\x98\x80\":1,\"\\ud83d\\ude00\":2}");

    /* Duplicate appears after more than the inline threshold. */
    expect_invalid("{\"k0\":0,\"k1\":1,\"k2\":2,\"k3\":3,\"k4\":4,\"k5\":5,"
                   "\"k6\":6,\"k7\":7,\"k8\":8,\"k9\":9,\"k10\":10,"
                   "\"k5\":11}");
}

static void test_trailing_documents(void)
{
    expect_invalid("{\"a\":1}{\"b\":2}");
    expect_invalid("{\"a\":1} {\"b\":2}");
    expect_invalid("{\"a\":1}\n{\"b\":2}");
    expect_invalid("{\"a\":1}true");
    expect_invalid("{\"a\":1}garbage");
    expect_invalid("{}[]");
    expect_invalid("{\"a\":1}\v");
    expect_invalid("42 43");
    expect_invalid("\"a\" \"b\"");
}

static void test_embedded_nul(void)
{
    static const char nul_after_document[] = {'{', '"', 'a', '"', ':', '1', '}',
                                              '\0', 'x'};
    static const char nul_inside_string[] = {'{', '"', 'a', '"', ':', '"',
                                             'x', '\0', 'y', '"', '}'};
    static const char nul_at_end[] = {'{', '"', 'a', '"', ':', '1', '}', '\0'};
    static const char nul_only[] = {'\0'};

    expect_invalid_n(nul_after_document, sizeof(nul_after_document));
    expect_invalid_n(nul_inside_string, sizeof(nul_inside_string));
    expect_invalid_n(nul_at_end, sizeof(nul_at_end));
    expect_invalid_n(nul_only, sizeof(nul_only));
    expect_invalid_n("{\"a\":1}\0   ", 10);

    /* cJSON decodes \u0000 to a NUL byte inside the string and continues
     * writing after it, so the parsed tree no longer exposes the full value.
     * Reject the escape in values and keys at the raw-body boundary. */
    expect_invalid("{\"a\":\"x\\u0000y\"}");
    expect_invalid("{\"a\":\"\\u0000\"}");
    expect_invalid("{\"a\\u0000b\":1}");
    expect_invalid("{\"a\":\"x\\u0000y\",\"b\":1}");

    /* An escaped backslash makes "u0000" ordinary text, not a NUL escape. */
    expect_ok("{\"a\":\"x\\\\u0000y\"}");
    expect_ok("{\"a\\\\u0000b\":1}");
    expect_ok("{\"a\":\"\\u00e9\"}");
}

static void test_malformed_documents(void)
{
    expect_invalid("");
    expect_invalid("{");
    expect_invalid("{\"a\":}");
    expect_invalid("{\"a\":1");
    expect_invalid("{\"a\" 1}");
    expect_invalid("{\"a\":1,}");
    expect_invalid("[1,2");
    expect_invalid("tru");
    expect_invalid("'single quoted'");
    expect_invalid("{\"a\":1} trailing");
}

static void test_limits(void)
{
    static char body[HTTP_SERVER_JSON_MAX_BODY + 2];
    static const char prefix[] = "{\"k\":\"";
    static const char suffix[] = "\"}";
    const size_t prefix_len = sizeof(prefix) - 1;
    const size_t suffix_len = sizeof(suffix) - 1;

    cJSON *root = (cJSON *)0x1;
    assert(http_server_json_body_parse(NULL, 0, &root) ==
           HTTP_SERVER_JSON_BODY_INVALID);
    assert(root == NULL);

    root = (cJSON *)0x1;
    assert(http_server_json_body_parse("", 0, &root) ==
           HTTP_SERVER_JSON_BODY_INVALID);
    assert(root == NULL);

    assert(http_server_json_body_parse("{}", 2, NULL) ==
           HTTP_SERVER_JSON_BODY_INVALID);

    /* Exactly the maximum body is accepted; one byte more is rejected before
     * parsing and leaves no tree for a mutation handler to consume. */
    memcpy(body, prefix, prefix_len);
    memset(body + prefix_len, 'x', HTTP_SERVER_JSON_MAX_BODY - prefix_len - suffix_len);
    memcpy(body + HTTP_SERVER_JSON_MAX_BODY - suffix_len, suffix, suffix_len);
    expect_ok_n(body, HTTP_SERVER_JSON_MAX_BODY);

    body[HTTP_SERVER_JSON_MAX_BODY] = 'x';
    root = (cJSON *)0x1;
    assert(http_server_json_body_parse(body, HTTP_SERVER_JSON_MAX_BODY + 1, &root) ==
           HTTP_SERVER_JSON_BODY_TOO_LARGE);
    assert(root == NULL);
}

int main(void)
{
    test_valid_payloads();
    test_duplicate_keys();
    test_trailing_documents();
    test_embedded_nul();
    test_malformed_documents();
    test_limits();
    puts("PASS: HTTP JSON request-body strictness");
    return 0;
}
