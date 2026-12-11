/* SPDX-License-Identifier: Apache-2.0 */
/* Host regression for the strict HTTP JSON request-body validator (SEC-01).
 * Uses the production helper and the bundled cJSON source; no ESP-IDF.
 *
 * Ordinary mutation bodies require an object root. Array/scalar roots remain
 * available only through the explicit ARRAY/ANY expectation, which no current
 * production mutation reader uses. */
#include "http_server_json_body.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define ARRAY_LEN(value) (sizeof(value) / sizeof((value)[0]))

static void expect_ok_n(const char *body, size_t length,
                        http_server_json_root_t expected_root)
{
    cJSON *root = (cJSON *)0x1;

    assert(http_server_json_body_parse(body, length, expected_root, &root) ==
           HTTP_SERVER_JSON_BODY_OK);
    assert(root != NULL);
    cJSON_Delete(root);
}

static void expect_ok(const char *body, http_server_json_root_t expected_root)
{
    expect_ok_n(body, strlen(body), expected_root);
}

static void expect_object_ok(const char *body)
{
    expect_ok(body, HTTP_SERVER_JSON_ROOT_OBJECT);
}

static void expect_invalid_n(const char *body, size_t length,
                             http_server_json_root_t expected_root)
{
    cJSON *root = (cJSON *)0x1;

    assert(http_server_json_body_parse(body, length, expected_root, &root) ==
           HTTP_SERVER_JSON_BODY_INVALID);
    /* A rejected root must never expose a tree for a mutation handler. */
    assert(root == NULL);
}

static void expect_invalid(const char *body,
                           http_server_json_root_t expected_root)
{
    expect_invalid_n(body, strlen(body), expected_root);
}

static void expect_object_invalid(const char *body)
{
    expect_invalid(body, HTTP_SERVER_JSON_ROOT_OBJECT);
}

static void expect_array_invalid(const char *body)
{
    expect_invalid(body, HTTP_SERVER_JSON_ROOT_ARRAY);
}

static void expect_any_invalid(const char *body)
{
    expect_invalid(body, HTTP_SERVER_JSON_ROOT_ANY);
}

static void test_object_root_accepts_objects(void)
{
    static const char no_terminator[] = {'{', '}', ' '};

    /* Ordinary mutation payloads keep their exact previous accept behavior. */
    expect_object_ok("{}");
    expect_object_ok("{\"path\":\"/notes.txt\",\"recursive\":true}");
    expect_object_ok("{\"enabled\":false}");
    expect_object_ok("{\"session\":\"0123456789abcdef0123456789abcdef\","
                     "\"text\":\"hello\",\"files\":[\"a.png\",\"b.png\"]}");
    expect_object_ok("{\"outer\":{\"a\":1,\"b\":[true,null,\"s\"]},"
                     "\"matrix\":[[1,2],[3,4]],\"objects\":[{\"a\":1},{\"b\":2}]}");
    expect_object_ok("{\"a\":[{\"b\":1},{\"b\":2}]}");
    expect_object_ok("{\"a\":1,\"b\":{\"a\":2}}");
    expect_object_ok("{\"empty_object\":{},\"empty_array\":[],\"empty_key\":{\"\":1}}");

    /* Escaped strings and escaped keys are decoded before duplicate checks. */
    expect_object_ok("{\"quote\":\"a\\\"b\",\"backslash\":\"a\\\\b\","
                     "\"slash\":\"a\\/b\",\"controls\":\"\\b\\f\\n\\r\\t\","
                     "\"unicode\":\"\\u00e9\"}");
    expect_object_ok("{\"a\\u0062c\":1,\"x\":2}");
    expect_object_ok("{\"\\u0061\":1,\"b\":2}");
    expect_object_ok("{\"a\\\\b\":1,\"a\":2}");
    expect_object_ok("{\"a\\/b\":1,\"ab\":2,\"a\\tb\":3}");

    /* Literal UTF-8, escaped Unicode and emoji stay ordinary. */
    expect_object_ok("{\"\xd0\xba\xd0\xbb\xd1\x8e\xd1\x87\":"
                     "\"\xd0\xb7\xd0\xbd\xd0\xb0\xd1\x87\"}");
    expect_object_ok("{\"caf\xc3\xa9\":\"\xf0\x9f\x98\x80\"}");

    /* JSON whitespace after the one document is still accepted. */
    expect_object_ok("{\"a\":1} \t\r\n");
    expect_ok_n("{} ", 3, HTTP_SERVER_JSON_ROOT_OBJECT);
    expect_ok_n(no_terminator, sizeof(no_terminator),
                HTTP_SERVER_JSON_ROOT_OBJECT);

    /* More object members than the inline sort threshold. */
    expect_object_ok("{\"k0\":0,\"k1\":1,\"k2\":2,\"k3\":3,\"k4\":4,"
                     "\"k5\":5,\"k6\":6,\"k7\":7,\"k8\":8,\"k9\":9,"
                     "\"k10\":10,\"k11\":11}");
}

static void test_object_root_rejects_other_roots(void)
{
    static const char *const non_objects[] = {
        "[]",
        "[1,2,3]",
        "[{\"k\":\"v\"}]",
        "[[1]]",
        "true",
        "false",
        "null",
        "42",
        "-1.5e+2",
        "\"text\"",
        "\"\"",
    };

    for (size_t i = 0; i < ARRAY_LEN(non_objects); i++) {
        expect_object_invalid(non_objects[i]);
    }

    /* Whitespace and trailing-document checks still run before acceptance. */
    expect_object_invalid(" \t[]\r\n");
    expect_object_invalid("[{}] []");
}

static void test_array_and_any_modes(void)
{
    /* ARRAY is explicit: it accepts only an array root. */
    expect_ok("[]", HTTP_SERVER_JSON_ROOT_ARRAY);
    expect_ok("[1,2,3,[4,5],{\"k\":\"v\"}]", HTTP_SERVER_JSON_ROOT_ARRAY);
    expect_ok("[{\"a\":1},{\"b\":2}]", HTTP_SERVER_JSON_ROOT_ARRAY);
    expect_array_invalid("{}");
    expect_array_invalid("true");
    expect_array_invalid("null");
    expect_array_invalid("\"text\"");
    expect_array_invalid("42");

    /* ANY preserves the old permissive root contract for non-mutation use.
     * It is never used by an HTTP mutation reader. */
    expect_ok("{}", HTTP_SERVER_JSON_ROOT_ANY);
    expect_ok("[1,2,3,[4,5],{\"k\":\"v\"}]", HTTP_SERVER_JSON_ROOT_ANY);
    expect_ok("[1,1,\"x\",\"x\",{\"a\":1,\"b\":2}]",
              HTTP_SERVER_JSON_ROOT_ANY);
    expect_ok("true", HTTP_SERVER_JSON_ROOT_ANY);
    expect_ok("false", HTTP_SERVER_JSON_ROOT_ANY);
    expect_ok("null", HTTP_SERVER_JSON_ROOT_ANY);
    expect_ok("42", HTTP_SERVER_JSON_ROOT_ANY);
    expect_ok("-1.5e+2", HTTP_SERVER_JSON_ROOT_ANY);
    expect_ok("\"text\"", HTTP_SERVER_JSON_ROOT_ANY);
}

static void test_duplicate_keys(void)
{
    /* Preserved for every root mode, including arrays of objects. */
    expect_any_invalid("{\"a\":1,\"a\":2}");
    expect_any_invalid("{\"a\":1,\"b\":2,\"a\":3}");
    expect_any_invalid("{\"a\":1,\"a\":\"different type\"}");
    expect_any_invalid("{\"\":1,\"\":2}");

    /* Recursive objects, including objects nested in arrays. */
    expect_any_invalid("{\"outer\":{\"x\":1,\"x\":2}}");
    expect_any_invalid("{\"outer\":{\"inner\":{\"x\":1,\"x\":2}}}");
    expect_any_invalid("{\"files\":[{\"path\":\"a\"},{\"path\":\"b\",\"path\":\"c\"}]}");
    expect_any_invalid("{\"a\":[[{\"b\":1,\"b\":2}]]}");
    expect_array_invalid("[{\"a\":1,\"a\":2}]");
    expect_array_invalid("[[{\"a\":1,\"a\":2}]]");

    /* Escaped and Unicode spellings of the same decoded key collide. */
    expect_any_invalid("{\"a\":1,\"\\u0061\":2}");
    expect_any_invalid("{\"a\\\"b\":1,\"a\\\"b\":2}");
    expect_any_invalid("{\"a\\/b\":1,\"a/b\":2}");
    expect_any_invalid("{\"a\\tb\":1,\"a\\u0009b\":2}");
    expect_any_invalid("{\"caf\xc3\xa9\":1,\"caf\\u00e9\":2}");
    expect_any_invalid("{\"\xf0\x9f\x98\x80\":1,\"\\ud83d\\ude00\":2}");

    /* The object-root mutation contract still rejects ambiguous objects. */
    expect_object_invalid("{\"a\":1,\"a\":2}");
    expect_object_invalid("{\"files\":[{\"path\":\"a\"},{\"path\":\"b\",\"path\":\"c\"}]}");

    /* Duplicate appears after more than the inline threshold. */
    expect_any_invalid("{\"k0\":0,\"k1\":1,\"k2\":2,\"k3\":3,\"k4\":4,"
                       "\"k5\":5,\"k6\":6,\"k7\":7,\"k8\":8,\"k9\":9,"
                       "\"k10\":10,\"k5\":11}");
}

static void test_trailing_documents(void)
{
    /* Object-root mutation readers reject a second document. */
    expect_object_invalid("{\"a\":1}{\"b\":2}");
    expect_object_invalid("{\"a\":1} {\"b\":2}");
    expect_object_invalid("{\"a\":1}\n{\"b\":2}");
    expect_object_invalid("{\"a\":1}true");
    expect_object_invalid("{\"a\":1}garbage");
    expect_object_invalid("{}[]");
    expect_object_invalid("{\"a\":1}\v");
    expect_object_invalid("{\"a\":1} trailing");

    /* Root-type checks do not weaken trailing-byte rejection elsewhere. */
    expect_any_invalid("42 43");
    expect_any_invalid("\"a\" \"b\"");
    expect_array_invalid("[1] [2]");
}

static void test_embedded_nul(void)
{
    static const char nul_after_document[] = {'{', '"', 'a', '"', ':', '1', '}',
                                              '\0', 'x'};
    static const char nul_inside_string[] = {'{', '"', 'a', '"', ':', '"',
                                             'x', '\0', 'y', '"', '}'};
    static const char nul_at_end[] = {'{', '"', 'a', '"', ':', '1', '}', '\0'};
    static const char nul_only[] = {'\0'};

    expect_invalid_n(nul_after_document, sizeof(nul_after_document),
                     HTTP_SERVER_JSON_ROOT_OBJECT);
    expect_invalid_n(nul_inside_string, sizeof(nul_inside_string),
                     HTTP_SERVER_JSON_ROOT_OBJECT);
    expect_invalid_n(nul_at_end, sizeof(nul_at_end),
                     HTTP_SERVER_JSON_ROOT_OBJECT);
    expect_invalid_n(nul_only, sizeof(nul_only),
                     HTTP_SERVER_JSON_ROOT_OBJECT);
    expect_invalid_n("{\"a\":1}\0   ", 10, HTTP_SERVER_JSON_ROOT_OBJECT);

    /* cJSON decodes \u0000 to a NUL byte inside the string and continues
     * writing after it, so the parsed tree no longer exposes the full value.
     * Reject the escape in values and keys at the raw-body boundary. */
    expect_object_invalid("{\"a\":\"x\\u0000y\"}");
    expect_object_invalid("{\"a\":\"\\u0000\"}");
    expect_object_invalid("{\"a\\u0000b\":1}");
    expect_object_invalid("{\"a\":\"x\\u0000y\",\"b\":1}");

    /* An escaped backslash makes "u0000" ordinary text, not a NUL escape. */
    expect_object_ok("{\"a\":\"x\\\\u0000y\"}");
    expect_object_ok("{\"a\\\\u0000b\":1}");
    expect_object_ok("{\"a\":\"\\u00e9\"}");
}

static void test_malformed_documents(void)
{
    expect_object_invalid("");
    expect_object_invalid("{");
    expect_object_invalid("{\"a\":}");
    expect_object_invalid("{\"a\":1");
    expect_object_invalid("{\"a\" 1}");
    expect_object_invalid("{\"a\":1,}");
    expect_array_invalid("[1,2");
    expect_object_invalid("tru");
    expect_object_invalid("'single quoted'");
    expect_object_invalid("{\"a\":1} trailing");
}

static void test_structural_bounds(void)
{
    /* The raw-body scan must reject stack/memory bombs before cJSON sees
     * them. These fixtures are small enough to arrive past the 32 KiB body
     * limit, and the deeply nested one is the exact shape that would recurse
     * roughly a thousand levels through cJSON and the duplicate-key walk on a
     * 12 KiB HTTP task stack. */
    char body[HTTP_SERVER_JSON_MAX_BODY + 2];
    size_t used = 0;

    /* Depth exactly at the documented limit is accepted: one root object plus
     * fifteen nested arrays. */
    used = 0;
    memcpy(body + used, "{\"a\":", 5);
    used += 5;
    for (size_t i = 0; i < HTTP_SERVER_JSON_MAX_DEPTH - 1; i++) {
        body[used++] = '[';
    }
    body[used++] = '0';
    for (size_t i = 0; i < HTTP_SERVER_JSON_MAX_DEPTH - 1; i++) {
        body[used++] = ']';
    }
    body[used++] = '}';
    expect_ok_n(body, used, HTTP_SERVER_JSON_ROOT_OBJECT);

    /* One level deeper is rejected without exposing a tree. */
    used = 0;
    memcpy(body + used, "{\"a\":", 5);
    used += 5;
    for (size_t i = 0; i < HTTP_SERVER_JSON_MAX_DEPTH; i++) {
        body[used++] = '[';
    }
    body[used++] = '0';
    for (size_t i = 0; i < HTTP_SERVER_JSON_MAX_DEPTH; i++) {
        body[used++] = ']';
    }
    body[used++] = '}';
    expect_invalid_n(body, used, HTTP_SERVER_JSON_ROOT_OBJECT);

    /* A ~1000-deep document would otherwise reach the cJSON nesting limit
     * (1000) and a recursive duplicate-key walk on the HTTP task stack. */
    used = 0;
    memcpy(body + used, "{\"a\":", 5);
    used += 5;
    for (size_t i = 0; i < 1000; i++) {
        body[used++] = '[';
    }
    body[used++] = '0';
    for (size_t i = 0; i < 1000; i++) {
        body[used++] = ']';
    }
    body[used++] = '}';
    expect_invalid_n(body, used, HTTP_SERVER_JSON_ROOT_OBJECT);

    /* Dense small values are bounded by the token proxy: 3000 array elements
     * stay under the byte limit but would allocate thousands of cJSON nodes. */
    used = 0;
    memcpy(body + used, "{\"a\":[", 7);
    used += 7;
    for (size_t i = 0; i < 3000; i++) {
        if (i) {
            body[used++] = ',';
        }
        body[used++] = '0';
    }
    body[used++] = ']';
    body[used++] = '}';
    assert(used < HTTP_SERVER_JSON_MAX_BODY);
    expect_invalid_n(body, used, HTTP_SERVER_JSON_ROOT_OBJECT);

    /* Structural bytes inside strings are text, not nesting or density. */
    used = 0;
    memcpy(body + used, "{\"a\":\"", 6);
    used += 6;
    for (size_t i = 0; i < 1000; i++) {
        body[used++] = '[';
        body[used++] = ',';
        body[used++] = ':';
    }
    memcpy(body + used, "\"}", 2);
    used += 2;
    expect_ok_n(body, used, HTTP_SERVER_JSON_ROOT_OBJECT);

    /* An escaped quote does not end the string, so the brackets after it stay
     * inert too. */
    static const char escaped_quote[] =
        "{\"a\":\"x\\\"[[[[[[[[[[[[[[[[[[[[,::::::::::::::::::::\",\"b\":1}";
    expect_object_ok(escaped_quote);
}

static void test_root_argument(void)
{
    cJSON *root = (cJSON *)0x1;

    /* An unknown expectation must fail closed, not act like ANY. */
    assert(http_server_json_body_parse("{}", 2,
                                       (http_server_json_root_t)99,
                                       &root) ==
           HTTP_SERVER_JSON_BODY_INVALID);
    assert(root == NULL);
}

static void test_limits(void)
{
    static char body[HTTP_SERVER_JSON_MAX_BODY + 2];
    static const char prefix[] = "{\"k\":\"";
    static const char suffix[] = "\"}";
    const size_t prefix_len = sizeof(prefix) - 1;
    const size_t suffix_len = sizeof(suffix) - 1;

    cJSON *root = (cJSON *)0x1;
    assert(http_server_json_body_parse(NULL, 0, HTTP_SERVER_JSON_ROOT_OBJECT,
                                       &root) ==
           HTTP_SERVER_JSON_BODY_INVALID);
    assert(root == NULL);

    root = (cJSON *)0x1;
    assert(http_server_json_body_parse("", 0, HTTP_SERVER_JSON_ROOT_OBJECT,
                                       &root) ==
           HTTP_SERVER_JSON_BODY_INVALID);
    assert(root == NULL);

    assert(http_server_json_body_parse("{}", 2, HTTP_SERVER_JSON_ROOT_OBJECT,
                                       NULL) ==
           HTTP_SERVER_JSON_BODY_INVALID);

    /* Exactly the maximum body is accepted; one byte more is rejected before
     * parsing and leaves no tree for a mutation handler to consume. */
    memcpy(body, prefix, prefix_len);
    memset(body + prefix_len, 'x', HTTP_SERVER_JSON_MAX_BODY - prefix_len - suffix_len);
    memcpy(body + HTTP_SERVER_JSON_MAX_BODY - suffix_len, suffix, suffix_len);
    expect_ok_n(body, HTTP_SERVER_JSON_MAX_BODY,
                HTTP_SERVER_JSON_ROOT_OBJECT);

    body[HTTP_SERVER_JSON_MAX_BODY] = 'x';
    root = (cJSON *)0x1;
    assert(http_server_json_body_parse(body, HTTP_SERVER_JSON_MAX_BODY + 1,
                                       HTTP_SERVER_JSON_ROOT_OBJECT,
                                       &root) ==
           HTTP_SERVER_JSON_BODY_TOO_LARGE);
    assert(root == NULL);
}

int main(void)
{
    test_object_root_accepts_objects();
    test_object_root_rejects_other_roots();
    test_array_and_any_modes();
    test_duplicate_keys();
    test_trailing_documents();
    test_embedded_nul();
    test_malformed_documents();
    test_root_argument();
    test_structural_bounds();
    test_limits();
    puts("PASS: HTTP JSON request-body strictness and root-type contract");
    return 0;
}
