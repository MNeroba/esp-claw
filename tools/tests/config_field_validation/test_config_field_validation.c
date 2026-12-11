/* SPDX-License-Identifier: Apache-2.0 */
/* Host regression for SEC-02: one field table/validator shared by the HTTP
 * config POST, the setup wizard (same endpoint) and the runtime save paths.
 * Compiles the production validator and POST patch helper; no ESP-IDF. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "app_config.h"
#include "cap_mcp_policy.h"
#include "http_server_config_patch.h"
#include "http_server_json_body.h"

#define ARRAY_LEN(value) (sizeof(value) / sizeof((value)[0]))

/* The runner compiles this project with -Dstrlcpy=host_strlcpy. */
size_t host_strlcpy(char *dst, const char *src, size_t size)
{
    size_t length = strlen(src);

    if (size != 0) {
        size_t copied = length < size - 1 ? length : size - 1;
        memcpy(dst, src, copied);
        dst[copied] = '\0';
    }
    return length;
}

/* The firmware resolves this symbol in app_claw; the host test binds it to
 * the real policy parser so the domain stays identical. */
bool app_capabilities_mcp_policy_valid(const char *policy)
{
    return cap_mcp_policy_valid(policy);
}

/* ── Test fixtures ──────────────────────────────────────────────────── */

static void load_defaults(app_config_t *config)
{
    memset(config, 0, sizeof(*config));
    for (size_t i = 0; i < app_config_field_count(); i++) {
        const app_config_field_t *field = app_config_field_at(i);
        host_strlcpy(app_config_field_value_mut(config, field),
                     app_config_field_default(field),
                     app_config_field_size(field));
        app_config_field_set_available(config, field, true);
    }
}

static const app_config_field_t *find_field(const char *name)
{
    const app_config_field_t *field = app_config_field_find_by_name(name);

    assert(field != NULL);
    return field;
}

static void expect_field_ok(const char *name, const char *value)
{
    app_config_validation_error_t error = {0};
    const app_config_field_t *field = find_field(name);
    esp_err_t err = app_config_field_validate(field, value, &error);

    if (err != ESP_OK) {
        fprintf(stderr, "expected %s to accept value, got %s (%s)\n",
                name, error.message ? error.message : "?", value);
    }
    assert(err == ESP_OK);
    assert(error.field == NULL);
    assert(error.message == NULL);
}

static void expect_field_rejected(const char *name, const char *value)
{
    app_config_validation_error_t error = {0};
    const app_config_field_t *field = find_field(name);
    esp_err_t err = app_config_field_validate(field, value, &error);

    if (err == ESP_OK) {
        fprintf(stderr, "expected %s to reject value\n", name);
    }
    assert(err == ESP_ERR_INVALID_ARG);
    assert(error.field != NULL);
    assert(strcmp(error.field, name) == 0);
    assert(error.message != NULL && error.message[0] != '\0');
}

/* ── Table completeness ─────────────────────────────────────────────── */

static void test_table_integrity(void)
{
    static const char *const groups[] = {
        "wifi", "llm", "im", "memory", "search", "mcp",
        "capabilities", "skills", "time", "indicator",
    };
    app_config_t config;

    assert(app_config_field_count() == 45);

    for (size_t i = 0; i < app_config_field_count(); i++) {
        const app_config_field_t *field = app_config_field_at(i);
        assert(field != NULL);
        assert(app_config_field_name(field) != NULL && app_config_field_name(field)[0]);
        assert(app_config_field_nvs_key(field) != NULL && app_config_field_nvs_key(field)[0]);
        assert(app_config_field_default(field) != NULL);
        assert(app_config_field_size(field) > 1);
        assert(strlen(app_config_field_default(field)) < app_config_field_size(field));

        bool group_known = false;
        for (size_t g = 0; g < ARRAY_LEN(groups); g++) {
            if (strcmp(app_config_field_group(field), groups[g]) == 0) {
                group_known = true;
                break;
            }
        }
        assert(group_known);

        for (size_t j = i + 1; j < app_config_field_count(); j++) {
            const app_config_field_t *other = app_config_field_at(j);
            assert(strcmp(app_config_field_name(field), app_config_field_name(other)) != 0);
            assert(strcmp(app_config_field_nvs_key(field), app_config_field_nvs_key(other)) != 0);
        }

        /* No default may be rejected by its own rule or by the buffer limit. */
        expect_field_ok(app_config_field_name(field), app_config_field_default(field));
    }

    assert(app_config_field_at(app_config_field_count()) == NULL);
    assert(app_config_field_find_by_name("no_such_field") == NULL);
    assert(app_config_field_find_by_name(NULL) == NULL);
    assert(app_config_field_find_by_nvs_key("no_such_key") == NULL);
    assert(app_config_field_find_by_nvs_key(NULL) == NULL);
    assert(app_config_field_find_by_nvs_key("llm_backend") != NULL);

    load_defaults(&config);
    app_config_validation_error_t error = {0};
    assert(app_config_validate(&config, &error) == ESP_OK);
    assert(error.field == NULL && error.message == NULL);
    assert(app_config_validate(NULL, &error) == ESP_ERR_INVALID_ARG);
}

/* One invalid value per field. Must stay in sync with the field count. */
static void test_every_field_rejects_invalid(void)
{
    static const struct {
        const char *name;
        const char *invalid;
    } cases[] = {
        { "wifi_ssid", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" },      /* 32 bytes */
        { "wifi_password", "short" },
        { "ap_ssid", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" },       /* 33 bytes */
        { "ap_password", "short" },
        { "ap_behavior", "sometimes" },
        { "llm_api_key", "key\nvalue" },
        { "llm_backend_type", "bad backend" },
        { "llm_endpoint_provider", "bad/provider" },
        { "llm_model", "bad\nmodel" },
        { "llm_base_url", "ftp://example.com" },
        { "llm_auth_type", "basic" },
        { "llm_timeout_ms", "0" },
        { "llm_max_tokens", "abc" },
        { "llm_default_image_max_bytes", "524289" },
        { "llm_max_tokens_field", "max tokens" },
        { "llm_reasoning_effort", "ultra" },
        { "llm_supports_tools", "maybe" },
        { "llm_supports_vision", "2" },
        { "llm_image_remote_url_only", "yes" },
        { "image_quality", "ultra" },
        { "image_auto_optimize", "on" },
        { "tg_bot_token", "not-a-token" },
        { "tg_admin_user_id", "123abc" },
        { "tg_send_reasoning", "maybe" },
        { "tg_language", "de" },
        { "tg_live_progress", "on" },
        { "tg_notifications", "off" },
        { "tg_quick_actions", "2" },
        { "tg_auto_register", "yes" },
        { "session_retention_days", "1" },
        { "memory_mode", "full" },
        { "auto_compaction", "maybe" },
        { "context_target_tokens", "4095" },
        { "recent_messages", "0" },
        { "summary_budget", "1025" },
        { "search_brave_key", "key\tvalue" },
        { "search_provider", "google" },
        { "search_tavily_key", "key\rvalue" },
        { "search_http_allowlist", "api.example.com,,bad" },
        { "mcp_policy", "not a policy" },
        { "enabled_cap_groups", "cap_files,,cap_lua" },
        { "llm_visible_cap_groups", "cap files" },
        { "enabled_lua_modules", "json/bad" },
        { "time_timezone", "Europe/Riga!" },
        { "led_indicator", "garbage" },
    };

    assert(ARRAY_LEN(cases) == app_config_field_count());

    for (size_t i = 0; i < ARRAY_LEN(cases); i++) {
        expect_field_rejected(cases[i].name, cases[i].invalid);

        /* The same value must also fail whole-snapshot validation with the
         * offending field named, which is what the runtime save path uses. */
        app_config_t config;
        app_config_validation_error_t error = {0};
        const app_config_field_t *field = find_field(cases[i].name);
        load_defaults(&config);
        host_strlcpy(app_config_field_value_mut(&config, field),
                     cases[i].invalid,
                     app_config_field_size(field));
        assert(app_config_validate(&config, &error) == ESP_ERR_INVALID_ARG);
        assert(error.field != NULL);
        assert(strcmp(error.field, cases[i].name) == 0);
        assert(error.message != NULL && error.message[0] != '\0');
    }
}

/* ── Per-field boundaries and domains ───────────────────────────────── */

static void test_text_boundaries(void)
{
    char value[APP_CONFIG_STR_LEN + 2];

    /* Wi-Fi SSID: 0-31 bytes; a 2-byte UTF-8 character must not be split. */
    memset(value, 'a', 31);
    value[31] = '\0';
    expect_field_ok("wifi_ssid", value);
    expect_field_ok("wifi_ssid", "");
    expect_field_ok("wifi_ssid", "caf\xc3\xa9");
    value[31] = 'a';
    value[32] = '\0';
    expect_field_rejected("wifi_ssid", value);

    memset(value, 'a', 29);
    memcpy(value + 29, "\xc3\xa9", 2);
    value[31] = '\0';
    expect_field_ok("wifi_ssid", value);      /* 31 bytes */
    memset(value, 'a', 30);
    memcpy(value + 30, "\xc3\xa9", 2);
    value[32] = '\0';
    expect_field_rejected("wifi_ssid", value); /* 32 bytes: would split at 31 */

    /* Invalid and overlong UTF-8 at a character boundary. */
    expect_field_rejected("wifi_ssid", "\xc0\x80");             /* overlong NUL */
    expect_field_rejected("wifi_ssid", "\xc1\xbf");             /* overlong */
    expect_field_rejected("wifi_ssid", "\xe0\x80\xaf");         /* overlong */
    expect_field_rejected("wifi_ssid", "\xed\xa0\x80");         /* surrogate */
    expect_field_rejected("wifi_ssid", "\xf4\x90\x80\x80");     /* > U+10FFFF */
    expect_field_rejected("wifi_ssid", "\x80");                 /* lone continuation */
    expect_field_rejected("wifi_ssid", "\xe2\x82");             /* truncated */
    expect_field_rejected("wifi_ssid", "a\x01" "b");            /* control */

    /* WPA passphrase: empty or 8-63 UTF-8 bytes. */
    expect_field_ok("wifi_password", "");
    expect_field_ok("wifi_password", "12345678");
    memset(value, 'p', 63);
    value[63] = '\0';
    expect_field_ok("wifi_password", value);
    value[63] = 'p';
    value[64] = '\0';
    expect_field_rejected("wifi_password", value);
    expect_field_rejected("wifi_password", "1234567");

    /* AP SSID allows the full 32-byte IEEE limit. */
    memset(value, 'b', 32);
    value[32] = '\0';
    expect_field_ok("ap_ssid", value);

    /* Secrets are printable ASCII and must fit the 320-byte buffer. */
    memset(value, 'k', 319);
    value[319] = '\0';
    expect_field_ok("llm_api_key", value);
    memset(value, 'k', 320);
    value[320] = '\0';
    expect_field_rejected("llm_api_key", value);
    expect_field_rejected("llm_api_key", " key");
    expect_field_rejected("llm_api_key", "key ");

    /* Model identifiers are visible ASCII and fit 63 bytes. */
    memset(value, 'm', 63);
    value[63] = '\0';
    expect_field_ok("llm_model", value);
    value[63] = 'm';
    value[64] = '\0';
    expect_field_rejected("llm_model", value);
    expect_field_ok("llm_model", "model name");
    expect_field_rejected("llm_model", "bad\nmodel");

    /* Identifiers for backend/provider/max-tokens field. */
    expect_field_ok("llm_backend_type", "");
    expect_field_ok("llm_backend_type", "openai_compatible");
    expect_field_ok("llm_backend_type", "custom.backend-1");
    expect_field_rejected("llm_backend_type", "-leading");
    expect_field_rejected("llm_endpoint_provider", "bad provider");
    expect_field_ok("llm_max_tokens_field", "max_completion_tokens");
    expect_field_rejected("llm_max_tokens_field", "max tokens");

    /* Timezone: POSIX TZ and IANA forms, bounded to 31 bytes. */
    expect_field_ok("time_timezone", "UTC");
    expect_field_ok("time_timezone", "UTC-2");
    expect_field_ok("time_timezone", "UTC+3:30");
    expect_field_ok("time_timezone", "EET-2EEST,M3.5.0/3,M10.5.0/4");
    expect_field_ok("time_timezone", "Europe/Riga");
    expect_field_ok("time_timezone", "Etc/GMT+2");
    expect_field_ok("time_timezone", "UTC-2EEST,M3.5.0/3,M10.5.0/4:30");
    expect_field_rejected("time_timezone", "");
    expect_field_rejected("time_timezone", "UTC-2EEST,M3.5.0/3,M10.5.0/04:30");
    expect_field_rejected("time_timezone", "Europe/Riga\n");
    expect_field_rejected("time_timezone", "UTC;rm -rf /");
    expect_field_rejected("time_timezone", "Not A Zone");

    /* Telegram admin id matches the runtime identity contract exactly. */
    expect_field_ok("tg_admin_user_id", "");
    expect_field_ok("tg_admin_user_id", "1");
    expect_field_ok("tg_admin_user_id", "12345678901234567890");
    expect_field_rejected("tg_admin_user_id", "0");
    expect_field_rejected("tg_admin_user_id", "0123");
    expect_field_rejected("tg_admin_user_id", "-42");
    expect_field_rejected("tg_admin_user_id", "123456789012345678901");
    expect_field_rejected("tg_admin_user_id", "123 456");

    /* Telegram bot token shape. */
    expect_field_ok("tg_bot_token", "");
    expect_field_ok("tg_bot_token", "123456789:AAbbCCddEEffGGhhIIjjKKll");
    expect_field_rejected("tg_bot_token", "123456789");
    expect_field_rejected("tg_bot_token", "0:AAbbCCddEEffGGhhIIjjKKll");
    expect_field_rejected("tg_bot_token", "123:token with spaces");

    /* Indicator payload is the same parser the runtime uses. */
    expect_field_ok("led_indicator", APP_INDICATOR_DEFAULT);
    expect_field_ok("led_indicator", "");
    expect_field_rejected("led_indicator", "garbage");
    expect_field_rejected("led_indicator", "2,off,10,22c55e");
}

static void test_wifi_wrapper_uses_the_same_table(void)
{
    app_config_t config;
    const char *message = NULL;

    load_defaults(&config);
    assert(app_config_validate_wifi(&config, &message) == ESP_OK);
    assert(message == NULL);

    /* Keep the legacy field-specific messages used by cmd_wifi. */
    host_strlcpy(config.wifi_ssid, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
                 sizeof(config.wifi_ssid));
    assert(app_config_validate_wifi(&config, &message) == ESP_ERR_INVALID_ARG);
    assert(message != NULL && strstr(message, "wifi_ssid") != NULL);

    load_defaults(&config);
    host_strlcpy(config.wifi_password, "short", sizeof(config.wifi_password));
    assert(app_config_validate_wifi(&config, &message) == ESP_ERR_INVALID_ARG);
    assert(message != NULL && strstr(message, "wifi_password") != NULL);

    load_defaults(&config);
    host_strlcpy(config.ap_behavior, "close", sizeof(config.ap_behavior));
    assert(app_config_validate_wifi(&config, &message) == ESP_ERR_INVALID_ARG);
    assert(message != NULL && strstr(message, "ap_behavior") != NULL);

    message = NULL;
    assert(app_config_validate_wifi(NULL, &message) == ESP_ERR_INVALID_ARG);
    assert(message != NULL);
}

static void test_boolean_and_enums(void)
{
    static const char *const booleans[] = {
        "llm_supports_tools", "llm_supports_vision", "llm_image_remote_url_only",
        "tg_send_reasoning", "tg_live_progress", "tg_notifications",
        "tg_quick_actions", "tg_auto_register", "image_auto_optimize",
        "auto_compaction",
    };
    static const char *const valid_bools[] = { "true", "false", "1", "0" };
    static const char *const invalid_bools[] = {
        "", "TRUE", "False", "yes", "no", "on", "off", "2", " true", "true ",
    };

    for (size_t i = 0; i < ARRAY_LEN(booleans); i++) {
        for (size_t j = 0; j < ARRAY_LEN(valid_bools); j++) {
            expect_field_ok(booleans[i], valid_bools[j]);
        }
        for (size_t j = 0; j < ARRAY_LEN(invalid_bools); j++) {
            expect_field_rejected(booleans[i], invalid_bools[j]);
        }
    }

    expect_field_ok("ap_behavior", "");
    expect_field_ok("ap_behavior", "keep");
    expect_field_ok("ap_behavior", "close_on_sta");
    expect_field_rejected("ap_behavior", "close");

    expect_field_ok("llm_auth_type", "");
    expect_field_ok("llm_auth_type", "bearer");
    expect_field_ok("llm_auth_type", "api-key");
    expect_field_ok("llm_auth_type", "none");
    expect_field_rejected("llm_auth_type", "basic");

    expect_field_ok("llm_reasoning_effort", "");
    static const char *const efforts[] = {
        "none", "minimal", "low", "medium", "high", "xhigh", "max",
    };
    for (size_t i = 0; i < ARRAY_LEN(efforts); i++) {
        expect_field_ok("llm_reasoning_effort", efforts[i]);
    }
    expect_field_rejected("llm_reasoning_effort", "ultra");

    expect_field_ok("tg_language", "");
    expect_field_ok("tg_language", "auto");
    expect_field_ok("tg_language", "en");
    expect_field_ok("tg_language", "ru");
    expect_field_rejected("tg_language", "de");

    expect_field_ok("image_quality", "fast");
    expect_field_ok("image_quality", "balanced");
    expect_field_ok("image_quality", "high");
    expect_field_rejected("image_quality", "");

    expect_field_ok("memory_mode", "off");
    expect_field_ok("memory_mode", "manual");
    expect_field_ok("memory_mode", "smart");
    expect_field_rejected("memory_mode", "");

    static const char *const retention[] = { "0", "7", "14", "30", "90" };
    for (size_t i = 0; i < ARRAY_LEN(retention); i++) {
        expect_field_ok("session_retention_days", retention[i]);
    }
    expect_field_rejected("session_retention_days", "");
    expect_field_rejected("session_retention_days", "1");
    expect_field_rejected("session_retention_days", "07");

    expect_field_ok("search_provider", "tavily");
    expect_field_ok("search_provider", "brave");
    expect_field_rejected("search_provider", "");
    expect_field_rejected("search_provider", "bocha");
}

static void test_numeric_ranges(void)
{
    static const struct {
        const char *name;
        const char *valid[4];
        const char *invalid[6];
    } cases[] = {
        {
            "llm_timeout_ms",
            { "1", "120000", "3600000", NULL },
            { "0", "3600001", "01", "-1", "1.5", "999999999999999999999" },
        },
        {
            "llm_max_tokens",
            { "1", "8192", "1048576", NULL },
            { "0", "1048577", "001", "+1", "1e3", "" },
        },
        {
            "llm_default_image_max_bytes",
            { "1", "524288", NULL, NULL },
            { "0", "524289", "0524288", "1k", "", "5.0" },
        },
        {
            "context_target_tokens",
            { "0", "4096", "131072", NULL },
            { "1", "4095", "131073", "00", "-4096", "4k" },
        },
        {
            "recent_messages",
            { "1", "12", "50", NULL },
            { "0", "51", "01", "", "1.0", "100" },
        },
        {
            "summary_budget",
            { "128", "512", "1024", NULL },
            { "0", "127", "1025", "0128", "", "1k" },
        },
    };

    for (size_t i = 0; i < ARRAY_LEN(cases); i++) {
        for (size_t j = 0; j < ARRAY_LEN(cases[i].valid); j++) {
            if (cases[i].valid[j]) {
                expect_field_ok(cases[i].name, cases[i].valid[j]);
            }
        }
        for (size_t j = 0; j < ARRAY_LEN(cases[i].invalid); j++) {
            expect_field_rejected(cases[i].name, cases[i].invalid[j]);
        }
    }
}

static void test_urls_and_allowlists(void)
{
    expect_field_ok("llm_base_url", "");
    expect_field_ok("llm_base_url", "https://example.com");
    expect_field_ok("llm_base_url", "http://localhost:8080/v1");
    expect_field_ok("llm_base_url", "https://user:pass@example.com/v1?x=1#frag");
    expect_field_ok("llm_base_url", "http://[::1]:8080/v1");
    expect_field_ok("llm_base_url", "HTTPS://EXAMPLE.COM/v1");
    expect_field_rejected("llm_base_url", "https://");
    expect_field_rejected("llm_base_url", "http:///v1");
    expect_field_rejected("llm_base_url", "ftp://example.com");
    expect_field_rejected("llm_base_url", "https://exa mple.com");
    expect_field_rejected("llm_base_url", "https://example.com\\@evil");
    expect_field_rejected("llm_base_url", "https://example.com:0");
    expect_field_rejected("llm_base_url", "https://example.com:65536");
    expect_field_rejected("llm_base_url", "https://.example.com");
    expect_field_rejected("llm_base_url", "https://example..com");

    static const char *const valid_allowlists[] = {
        "", "*", "api.example.com", "*.example.org", ".example.org",
        "203.0.113.10", "[::1]", " api.example.com , *.example.org ",
        "api.example.com,203.0.113.10",
    };
    static const char *const invalid_allowlists[] = {
        "*.", "[]", "a,,b", "api.example.com,", "bad host",
        "https://x", "api.example.com;evil", "*.example.org/path",
    };
    for (size_t i = 0; i < ARRAY_LEN(valid_allowlists); i++) {
        expect_field_ok("search_http_allowlist", valid_allowlists[i]);
    }
    for (size_t i = 0; i < ARRAY_LEN(invalid_allowlists); i++) {
        expect_field_rejected("search_http_allowlist", invalid_allowlists[i]);
    }

    static const char *const valid_csv[] = {
        "", "cap_files", "cap_files,cap_lua", " cap_files , cap_lua ",
        "none", "__none__", "custom.group-1",
    };
    static const char *const invalid_csv[] = {
        ",", "cap_files,", "cap_files,,cap_lua", "cap files", "-bad",
        "cap_files;cap_lua", "cap_files\ncap_lua",
    };
    static const char *const csv_fields[] = {
        "enabled_cap_groups", "llm_visible_cap_groups", "enabled_lua_modules",
    };
    for (size_t f = 0; f < ARRAY_LEN(csv_fields); f++) {
        for (size_t i = 0; i < ARRAY_LEN(valid_csv); i++) {
            expect_field_ok(csv_fields[f], valid_csv[i]);
        }
        for (size_t i = 0; i < ARRAY_LEN(invalid_csv); i++) {
            expect_field_rejected(csv_fields[f], invalid_csv[i]);
        }
    }

    expect_field_ok("mcp_policy", "");
    expect_field_ok("mcp_policy", "https://example.com|tools|search");
    expect_field_ok("mcp_policy",
                    "https://example.com|tools|search,fetch\n"
                    "http://192.0.2.10:8080|resources|-");
    expect_field_rejected("mcp_policy", "not a policy");
    expect_field_rejected("mcp_policy", "https://example.com|tools");
    expect_field_rejected("mcp_policy", "ftp://example.com|tools|search");
}

/* ── HTTP POST helper and atomicity ─────────────────────────────────── */

static int s_save_calls;
static esp_err_t s_save_result;
static app_config_t s_saved;

static esp_err_t fake_save(const app_config_t *config, void *user_ctx)
{
    (void)user_ctx;
    s_save_calls++;
    memcpy(&s_saved, config, sizeof(s_saved));
    return s_save_result;
}

static void reset_save(void)
{
    s_save_calls = 0;
    s_save_result = ESP_OK;
    memset(&s_saved, 0, sizeof(s_saved));
}

static esp_err_t apply_body(app_config_t *config, const char *body,
                            http_server_config_patch_result_t *result)
{
    cJSON *root = NULL;
    assert(http_server_json_body_parse(body, strlen(body),
                                       HTTP_SERVER_JSON_ROOT_OBJECT,
                                       &root) ==
           HTTP_SERVER_JSON_BODY_OK);
    assert(root != NULL);
    esp_err_t err = http_server_config_apply_patch_and_save(config, root, fake_save,
                                                            NULL, result);
    cJSON_Delete(root);
    return err;
}

static void test_setup_wizard_full_payload(void)
{
    app_config_t config;
    http_server_config_patch_result_t result = {0};
    char body[8192];
    size_t used = 0;

    /* The setup wizard posts a JSON object containing every field it edits.
     * A full table-derived payload must be accepted without an unknown-key
     * false positive and must apply exactly one field per table entry. */
    used += (size_t)snprintf(body + used, sizeof(body) - used, "{");
    for (size_t i = 0; i < app_config_field_count(); i++) {
        const app_config_field_t *field = app_config_field_at(i);
        used += (size_t)snprintf(body + used, sizeof(body) - used,
                                 "%s\"%s\":\"%s\"",
                                 i == 0 ? "" : ",",
                                 app_config_field_name(field),
                                 app_config_field_default(field));
        assert(used < sizeof(body));
    }
    used += (size_t)snprintf(body + used, sizeof(body) - used, "}");
    assert(used < sizeof(body));

    load_defaults(&config);
    reset_save();
    assert(apply_body(&config, body, &result) == ESP_OK);
    assert(s_save_calls == 1);
    assert(result.applied == app_config_field_count());
    assert(memcmp(&config, &s_saved, sizeof(config)) == 0);
    for (size_t i = 0; i < app_config_field_count(); i++) {
        const app_config_field_t *field = app_config_field_at(i);
        assert(strcmp(app_config_field_value(&config, field),
                      app_config_field_default(field)) == 0);
    }
}

static void test_patch_accepts_valid_partial_update(void)
{
    app_config_t config;
    app_config_t before;
    http_server_config_patch_result_t result;

    load_defaults(&config);
    before = config;
    reset_save();

    const char *body =
        "{\"wifi_ssid\":\"home-net\",\"llm_timeout_ms\":\"300000\","
        "\"tg_live_progress\":\"false\",\"enabled_cap_groups\":\"cap_files,cap_lua\"}";
    assert(apply_body(&config, body, &result) == ESP_OK);
    assert(s_save_calls == 1);
    assert(result.applied == 4);
    assert(result.wifi_changed);
    assert(result.field[0] == '\0');
    assert(result.message == NULL);
    assert(strcmp(config.wifi_ssid, "home-net") == 0);
    assert(strcmp(config.llm_timeout_ms, "300000") == 0);
    assert(strcmp(config.tg_live_progress, "false") == 0);
    assert(strcmp(config.enabled_cap_groups, "cap_files,cap_lua") == 0);
    /* Unrelated fields keep their previous values. */
    assert(strcmp(config.llm_model, before.llm_model) == 0);
    assert(strcmp(config.search_provider, before.search_provider) == 0);
    /* The saved snapshot is the candidate, not a partially merged one. */
    assert(strcmp(s_saved.wifi_ssid, "home-net") == 0);
    assert(strcmp(s_saved.enabled_cap_groups, "cap_files,cap_lua") == 0);
}

static void test_patch_rejects_mixed_body_atomically(void)
{
    static const char *const bodies[] = {
        /* valid field before the invalid one */
        "{\"wifi_ssid\":\"home-net\",\"llm_timeout_ms\":\"0\"}",
        /* invalid field before the valid one */
        "{\"llm_timeout_ms\":\"0\",\"wifi_ssid\":\"home-net\"}",
        /* unknown key after a valid field */
        "{\"wifi_ssid\":\"home-net\",\"not_a_config_field\":\"x\"}",
        /* non-string value after a valid field */
        "{\"wifi_ssid\":\"home-net\",\"llm_timeout_ms\":300000}",
        /* overlong value after a valid field */
        "{\"wifi_ssid\":\"home-net\",\"llm_model\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}",
    };

    for (size_t i = 0; i < ARRAY_LEN(bodies); i++) {
        app_config_t config;
        app_config_t before;
        http_server_config_patch_result_t result = {0};

        load_defaults(&config);
        before = config;
        reset_save();

        assert(apply_body(&config, bodies[i], &result) == ESP_ERR_INVALID_ARG);
        assert(s_save_calls == 0);
        assert(result.applied == 0);
        assert(result.message != NULL && result.message[0] != '\0');
        assert(memcmp(&config, &before, sizeof(config)) == 0);
    }
}

static void test_patch_body_contract(void)
{
    static const char *const non_objects[] = {
        "[]", "[{\"wifi_ssid\":\"home-net\"}]", "\"text\"", "42", "null",
        "true",
    };
    static const char *const empty_bodies[] = { "{}" };
    static const char *const duplicate_bodies[] = {
        "{\"wifi_ssid\":\"a\",\"wifi_ssid\":\"b\"}",
    };
    static const char *const nul_bodies[] = {
        "{\"wifi_ssid\":\"ab\\u0000cd\"}",
        "{\"wifi_ssid\\u0000x\":\"ab\"}",
    };

    /* The shared HTTP reader enforces the object root before the config patch
     * helper runs, so no non-object body can reach a save callback. Keep the
     * patch helper's own guard covered as defense in depth for any other
     * caller. */
    for (size_t i = 0; i < ARRAY_LEN(non_objects); i++) {
        cJSON *root = NULL;
        assert(http_server_json_body_parse(non_objects[i],
                                           strlen(non_objects[i]),
                                           HTTP_SERVER_JSON_ROOT_OBJECT,
                                           &root) ==
               HTTP_SERVER_JSON_BODY_INVALID);
        assert(root == NULL);

        app_config_t config;
        app_config_t before;
        http_server_config_patch_result_t result = {0};
        cJSON *patch_root = cJSON_Parse(non_objects[i]);
        assert(patch_root != NULL);
        load_defaults(&config);
        before = config;
        reset_save();
        assert(http_server_config_apply_patch_and_save(&config, patch_root,
                                                       fake_save, NULL,
                                                       &result) ==
               ESP_ERR_INVALID_ARG);
        assert(s_save_calls == 0);
        assert(result.applied == 0);
        assert(memcmp(&config, &before, sizeof(config)) == 0);
        cJSON_Delete(patch_root);
    }

    for (size_t i = 0; i < ARRAY_LEN(empty_bodies); i++) {
        app_config_t config;
        http_server_config_patch_result_t result = {0};
        load_defaults(&config);
        reset_save();
        assert(apply_body(&config, empty_bodies[i], &result) == ESP_ERR_INVALID_ARG);
        assert(s_save_calls == 0);
        assert(strstr(result.message, "recognized") != NULL ||
               strstr(result.message, "recognised") != NULL);
    }

    for (size_t i = 0; i < ARRAY_LEN(duplicate_bodies); i++) {
        cJSON *root = NULL;
        assert(http_server_json_body_parse(duplicate_bodies[i],
                                           strlen(duplicate_bodies[i]),
                                           HTTP_SERVER_JSON_ROOT_OBJECT,
                                           &root) == HTTP_SERVER_JSON_BODY_INVALID);
        assert(root == NULL);
    }

    for (size_t i = 0; i < ARRAY_LEN(nul_bodies); i++) {
        cJSON *root = NULL;
        assert(http_server_json_body_parse(nul_bodies[i],
                                           strlen(nul_bodies[i]),
                                           HTTP_SERVER_JSON_ROOT_OBJECT,
                                           &root) == HTTP_SERVER_JSON_BODY_INVALID);
        assert(root == NULL);
    }
}

static void test_patch_rejects_invalid_utf8_and_boundaries(void)
{
    app_config_t config;
    app_config_t before;
    http_server_config_patch_result_t result = {0};

    /* Invalid UTF-8 is valid JSON bytes but not a valid field value. */
    load_defaults(&config);
    before = config;
    reset_save();
    assert(apply_body(&config, "{\"wifi_ssid\":\"\xc0\x80\"}", &result) ==
           ESP_ERR_INVALID_ARG);
    assert(s_save_calls == 0);
    assert(strcmp(result.field, "wifi_ssid") == 0);
    assert(memcmp(&config, &before, sizeof(config)) == 0);

    /* 319 bytes are accepted for a 320-byte buffer; 320 are rejected without
     * truncating the final character. */
    char valid[APP_CONFIG_STR_LEN + 2];
    char invalid[APP_CONFIG_STR_LEN + 2];
    char body[APP_CONFIG_STR_LEN + 64];
    memset(valid, 'k', 319);
    valid[319] = '\0';
    snprintf(body, sizeof(body), "{\"llm_api_key\":\"%s\"}", valid);
    load_defaults(&config);
    reset_save();
    assert(apply_body(&config, body, &result) == ESP_OK);
    assert(s_save_calls == 1);
    assert(strcmp(config.llm_api_key, valid) == 0);

    memset(invalid, 'k', 320);
    invalid[320] = '\0';
    snprintf(body, sizeof(body), "{\"llm_api_key\":\"%s\"}", invalid);
    load_defaults(&config);
    before = config;
    reset_save();
    assert(apply_body(&config, body, &result) == ESP_ERR_INVALID_ARG);
    assert(s_save_calls == 0);
    assert(strcmp(result.field, "llm_api_key") == 0);
    assert(memcmp(&config, &before, sizeof(config)) == 0);
}

static void test_patch_secret_placeholder_and_clear(void)
{
    app_config_t config;
    http_server_config_patch_result_t result = {0};

    load_defaults(&config);
    assert(app_config_field_set(&config, find_field("llm_api_key"), "real-secret") == ESP_OK);
    reset_save();
    assert(apply_body(&config, "{\"llm_api_key\":\"********\"}", &result) == ESP_OK);
    assert(s_save_calls == 1);
    assert(result.applied == 1);
    assert(strcmp(config.llm_api_key, "real-secret") == 0);

    reset_save();
    assert(apply_body(&config, "{\"llm_api_key\":\"\"}", &result) == ESP_OK);
    assert(s_save_calls == 1);
    assert(config.llm_api_key[0] == '\0');
}

static void test_patch_save_failure_is_not_published(void)
{
    app_config_t config;
    app_config_t before;
    http_server_config_patch_result_t result = {0};

    load_defaults(&config);
    before = config;
    reset_save();
    s_save_result = ESP_FAIL;

    assert(apply_body(&config, "{\"wifi_ssid\":\"home-net\"}", &result) == ESP_FAIL);
    assert(s_save_calls == 1);
    /* The caller's snapshot is only replaced after a successful save. */
    assert(memcmp(&config, &before, sizeof(config)) == 0);
}

static void test_patch_rejects_legacy_invalid_snapshot(void)
{
    app_config_t config;
    http_server_config_patch_result_t result = {0};

    load_defaults(&config);
    host_strlcpy(config.llm_backend_type, "bad backend", sizeof(config.llm_backend_type));
    reset_save();

    /* A valid partial update must not publish a snapshot whose unrelated
     * legacy field is invalid. */
    assert(apply_body(&config, "{\"wifi_ssid\":\"home-net\"}", &result) ==
           ESP_ERR_INVALID_ARG);
    assert(s_save_calls == 0);
    assert(strcmp(result.field, "llm_backend_type") == 0);
    assert(strcmp(config.wifi_ssid, "wifi-default") == 0);
}

static void test_field_set_never_truncates(void)
{
    app_config_t config;
    app_config_t before;

    load_defaults(&config);
    assert(app_config_field_set(&config, find_field("wifi_ssid"),
                                "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa") == ESP_OK);
    before = config;

    assert(app_config_field_set(&config, find_field("wifi_ssid"),
                                "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa") ==
           ESP_ERR_INVALID_ARG);
    assert(memcmp(&config, &before, sizeof(config)) == 0);
    assert(strcmp(config.wifi_ssid, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa") == 0);

    assert(app_config_field_set(&config, find_field("wifi_ssid"), NULL) ==
           ESP_ERR_INVALID_ARG);
    assert(app_config_field_set(NULL, find_field("wifi_ssid"), "x") ==
           ESP_ERR_INVALID_ARG);
}

int main(void)
{
    test_table_integrity();
    test_every_field_rejects_invalid();
    test_text_boundaries();
    test_wifi_wrapper_uses_the_same_table();
    test_boolean_and_enums();
    test_numeric_ranges();
    test_urls_and_allowlists();
    test_setup_wizard_full_payload();
    test_patch_accepts_valid_partial_update();
    test_patch_rejects_mixed_body_atomically();
    test_patch_body_contract();
    test_patch_rejects_invalid_utf8_and_boundaries();
    test_patch_secret_placeholder_and_clear();
    test_patch_save_failure_is_not_published();
    test_patch_rejects_legacy_invalid_snapshot();
    test_field_set_never_truncates();
    printf("PASS: 45-field catalogue, boundaries and atomic POST regression\n");
    return 0;
}
