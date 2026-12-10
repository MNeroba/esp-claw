/* SPDX-License-Identifier: Apache-2.0 */
#include "http_server_secrets.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define ARRAY_LEN(value) (sizeof(value) / sizeof((value)[0]))

static void expect_placeholder(const char *value)
{
    char out[HTTP_SERVER_SECRET_PLACEHOLDER_LEN + 1];

    memset(out, 'Z', sizeof(out));
    http_server_secret_present(value, out, sizeof(out));
    assert(strcmp(out, HTTP_SERVER_SECRET_PLACEHOLDER) == 0);
    for (size_t i = 0; i < HTTP_SERVER_SECRET_PLACEHOLDER_LEN; i++) {
        assert(out[i] == '*');
    }
    assert(out[HTTP_SERVER_SECRET_PLACEHOLDER_LEN] == '\0');
}

static void expect_unconfigured(const char *value)
{
    char out[HTTP_SERVER_SECRET_PLACEHOLDER_LEN + 1];

    memset(out, 'Z', sizeof(out));
    http_server_secret_present(value, out, sizeof(out));
    assert(out[0] == '\0');
}

static void test_field_list(void)
{
    static const char *const secrets[] = {
        "wifi_password",
        "ap_password",
        "llm_api_key",
        "tg_bot_token",
        "search_brave_key",
        "search_tavily_key",
    };
    static const char *const not_secrets[] = {
        "wifi_ssid",
        "ap_ssid",
        "ap_behavior",
        "tg_admin_user_id",
        "llm_base_url",
        "search_provider",
        "search_http_allowlist",
        "mcp_policy",
        "enabled_cap_groups",
        "",
        "unknown",
        "WIFI_PASSWORD",
    };

    for (size_t i = 0; i < ARRAY_LEN(secrets); i++) {
        assert(http_server_config_field_is_secret(secrets[i]));
    }
    for (size_t i = 0; i < ARRAY_LEN(not_secrets); i++) {
        assert(!http_server_config_field_is_secret(not_secrets[i]));
    }
    assert(!http_server_config_field_is_secret(NULL));
}

static void test_presentation(void)
{
    char long_value[1025];
    char boundary_value[320];

    memset(long_value, 'L', sizeof(long_value) - 1);
    long_value[sizeof(long_value) - 1] = '\0';
    memset(boundary_value, 'B', sizeof(boundary_value) - 1);
    boundary_value[sizeof(boundary_value) - 1] = '\0';

    expect_unconfigured(NULL);
    expect_unconfigured("");

    /* No input length or content may survive: short values used to be copied
     * verbatim and longer values exposed a prefix/suffix. */
    expect_placeholder("a");
    expect_placeholder("ab");
    expect_placeholder("abc");
    expect_placeholder("short");
    expect_placeholder("0123456789");
    expect_placeholder("01234567890123456789");
    expect_placeholder("sk-abcdefghijklmnopqrstuvwxyz");
    expect_placeholder("PREFIX-middle-SUFFIX");
    expect_placeholder(boundary_value);
    expect_placeholder(long_value);
    expect_placeholder(HTTP_SERVER_SECRET_PLACEHOLDER);

    char out[HTTP_SERVER_SECRET_PLACEHOLDER_LEN + 1];
    http_server_secret_present("PREFIX-middle-SUFFIX", out, sizeof(out));
    assert(strstr(out, "PREFIX") == NULL);
    assert(strstr(out, "middle") == NULL);
    assert(strstr(out, "SUFFIX") == NULL);
    assert(strlen(out) == HTTP_SERVER_SECRET_PLACEHOLDER_LEN);
}

static void test_capacity(void)
{
    char out[32];

    /* A zero capacity is a no-op: no write and therefore no leak. */
    memset(out, 'Z', sizeof(out));
    http_server_secret_present("secret", out, 0);
    assert(out[0] == 'Z');

    /* Small buffers receive a truncated placeholder, never input bytes. */
    for (size_t capacity = 1; capacity <= HTTP_SERVER_SECRET_PLACEHOLDER_LEN; capacity++) {
        memset(out, 'Z', sizeof(out));
        http_server_secret_present("PREFIX-secret-SUFFIX", out, capacity);
        assert(strlen(out) == capacity - 1);
        assert(out[capacity - 1] == '\0');
        for (size_t i = 0; i + 1 < capacity; i++) {
            assert(out[i] == '*');
        }
        assert(out[capacity] == 'Z');
    }

    memset(out, 'Z', sizeof(out));
    http_server_secret_present("PREFIX-secret-SUFFIX", out,
                               HTTP_SERVER_SECRET_PLACEHOLDER_LEN + 1);
    assert(strcmp(out, HTTP_SERVER_SECRET_PLACEHOLDER) == 0);
    assert(out[HTTP_SERVER_SECRET_PLACEHOLDER_LEN + 1] == 'Z');

    /* NULL destination is rejected without dereferencing it. */
    http_server_secret_present("secret", NULL, sizeof(out));
    http_server_secret_present("secret", out, 0);
}

static void test_placeholder_detection(void)
{
    assert(!http_server_secret_is_placeholder(NULL));
    assert(!http_server_secret_is_placeholder(""));
    assert(!http_server_secret_is_placeholder(" "));
    assert(!http_server_secret_is_placeholder("abc"));
    assert(!http_server_secret_is_placeholder("abc*"));
    assert(!http_server_secret_is_placeholder("*abc"));
    assert(!http_server_secret_is_placeholder("**a**"));
    assert(http_server_secret_is_placeholder("*"));
    assert(http_server_secret_is_placeholder("**"));
    assert(http_server_secret_is_placeholder("***"));
    assert(http_server_secret_is_placeholder(HTTP_SERVER_SECRET_PLACEHOLDER));
    assert(http_server_secret_is_placeholder("************"));
}

static const char *select_post_value(const char *posted, const char *stored)
{
    /* Mirrors config_post_handler: placeholder keeps, empty clears, any other
     * value replaces. */
    return http_server_secret_is_placeholder(posted) ? stored : posted;
}

static void test_post_keep_replace_clear_semantics(void)
{
    const char *stored = "real-secret-value";

    /* A truncated placeholder also keeps; it must never be stored as '*'. */
    assert(strcmp(select_post_value("********", stored), stored) == 0);
    assert(strcmp(select_post_value("*", stored), stored) == 0);
    assert(strcmp(select_post_value("", stored), "") == 0);
    assert(strcmp(select_post_value("new-secret", stored), "new-secret") == 0);

    /* A value that merely contains '*' is a real candidate secret and must not
     * be silently treated as the presentation placeholder. */
    assert(strcmp(select_post_value("new*secret", stored), "new*secret") == 0);
}

int main(void)
{
    test_field_list();
    test_presentation();
    test_capacity();
    test_placeholder_detection();
    test_post_keep_replace_clear_semantics();
    puts("PASS: secret field registry, fail-closed presentation, capacity handling "
         "and keep/replace/clear semantics");
    return 0;
}
