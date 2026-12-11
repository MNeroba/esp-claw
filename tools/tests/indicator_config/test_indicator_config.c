/* SPDX-License-Identifier: Apache-2.0 */
/* Host regression for RGB-03: an optional indicator setting must never block
 * boot, must fall back to the documented Off default, and must not rewrite a
 * stored value merely because it could not be read. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "app_config.h"
#include "app_indicator.h"
#include "settings_store.h"

#define KEY_SIZE 32
#define VALUE_SIZE (APP_CONFIG_STR_LEN + 1)
#define MAX_ENTRIES 64
#define MAX_BATCH_ITEMS 128

#define VALID_OFF APP_INDICATOR_DEFAULT
#define VALID_AUTO \
    "1,auto,37,010203,111111,222222,333333,444444,555555,666666,777777"
#define VALID_MANUAL \
    "1,manual,0,abcdef,111111,222222,333333,444444,555555,666666,777777"

typedef enum {
    STORE_STRING = 0,
    STORE_MISSING,
    STORE_TYPE_MISMATCH,
    STORE_TOO_LONG,
    STORE_READ_ERROR,
} store_mode_t;

typedef struct {
    char key[KEY_SIZE];
    char value[VALUE_SIZE];
    store_mode_t mode;
} store_entry_t;

typedef struct {
    char key[KEY_SIZE];
    char value[VALUE_SIZE];
} batch_item_t;

static store_entry_t s_entries[MAX_ENTRIES];
static size_t s_entry_count;
static batch_item_t s_batch[MAX_BATCH_ITEMS];
static size_t s_batch_count;
static int s_set_many_calls;
static bool s_fail_next_set_many;
static int s_indicator_writes;
static char s_namespace[16];

/* The production field validator references the application MCP policy
 * check; this focused indicator test does not exercise it. */
bool app_capabilities_mcp_policy_valid(const char *policy)
{
    return policy != NULL;
}

/* ── Portable helpers and the fake settings store ────────────────────── */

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

static void copy_text(char *dst, size_t size, const char *src)
{
    if (size == 0) return;
    size_t length = strlen(src);
    if (length >= size) length = size - 1;
    memcpy(dst, src, length);
    dst[length] = '\0';
}

static store_entry_t *find_entry(const char *key)
{
    for (size_t i = 0; i < s_entry_count; ++i) {
        if (strcmp(s_entries[i].key, key) == 0) return &s_entries[i];
    }
    return NULL;
}

static void set_entry(const char *key, const char *value, store_mode_t mode)
{
    store_entry_t *entry = find_entry(key);
    if (!entry) {
        assert(s_entry_count < MAX_ENTRIES);
        entry = &s_entries[s_entry_count++];
        copy_text(entry->key, sizeof(entry->key), key);
    }
    copy_text(entry->value, sizeof(entry->value), value);
    entry->mode = mode;
}

static void remove_entry(const char *key)
{
    for (size_t i = 0; i < s_entry_count; ++i) {
        if (strcmp(s_entries[i].key, key) != 0) continue;
        s_entries[i] = s_entries[s_entry_count - 1];
        --s_entry_count;
        return;
    }
}

static void reset_store(void)
{
    s_entry_count = 0;
    s_batch_count = 0;
    s_set_many_calls = 0;
    s_fail_next_set_many = false;
    s_indicator_writes = 0;
}

static void seed_common(void)
{
    /* Valid unrelated settings must survive every indicator fallback. */
    set_entry("wifi_ssid", "home-net", STORE_STRING);
    set_entry("llm_model", "model-x", STORE_STRING);
    set_entry("http_allow_ls", "allowed.example", STORE_STRING);
    set_entry("search_provider", "tavily", STORE_STRING);
}

static void record_batch(const settings_store_kv_t *items, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(items[i].key, "led_indicator") == 0) ++s_indicator_writes;
        if (s_batch_count >= MAX_BATCH_ITEMS) return;
        batch_item_t *item = &s_batch[s_batch_count++];
        copy_text(item->key, sizeof(item->key), items[i].key);
        copy_text(item->value, sizeof(item->value), items[i].value ? items[i].value : "");
    }
}

static const char *batch_value(const char *key)
{
    for (size_t i = s_batch_count; i > 0; --i) {
        if (strcmp(s_batch[i - 1].key, key) == 0) return s_batch[i - 1].value;
    }
    return NULL;
}

esp_err_t settings_store_init(const settings_store_config_t *config)
{
    assert(config && config->namespace_name);
    copy_text(s_namespace, sizeof(s_namespace), config->namespace_name);
    return ESP_OK;
}

esp_err_t settings_store_get_string(const char *key, char *buf, size_t buf_size,
                                    const char *default_value)
{
    if (!key || !buf || buf_size == 0) return ESP_ERR_INVALID_ARG;
    buf[0] = '\0';
    store_entry_t *entry = find_entry(key);
    if (!entry || entry->mode == STORE_MISSING) {
        copy_text(buf, buf_size, default_value ? default_value : "");
        return ESP_OK;
    }
    switch (entry->mode) {
    case STORE_STRING:
        copy_text(buf, buf_size, entry->value);
        return ESP_OK;
    case STORE_TYPE_MISMATCH:
        return ESP_ERR_NVS_TYPE_MISMATCH;
    case STORE_TOO_LONG:
        return ESP_ERR_NVS_INVALID_LENGTH;
    case STORE_READ_ERROR:
        return ESP_FAIL;
    default:
        return ESP_FAIL;
    }
}

esp_err_t settings_store_has_key(const char *key, bool *exists)
{
    if (!key || !exists) return ESP_ERR_INVALID_ARG;
    store_entry_t *entry = find_entry(key);
    *exists = entry && entry->mode != STORE_MISSING;
    return ESP_OK;
}

esp_err_t settings_store_set_string(const char *key, const char *value)
{
    if (!key) return ESP_ERR_INVALID_ARG;
    if (strcmp(key, "led_indicator") == 0) ++s_indicator_writes;
    set_entry(key, value ? value : "", STORE_STRING);
    return ESP_OK;
}

esp_err_t settings_store_set_many(const settings_store_kv_t *items, size_t count)
{
    if (!items || count == 0) return ESP_ERR_INVALID_ARG;
    ++s_set_many_calls;
    if (s_fail_next_set_many) {
        s_fail_next_set_many = false;
        return ESP_FAIL;
    }
    for (size_t i = 0; i < count; ++i) {
        set_entry(items[i].key, items[i].value ? items[i].value : "", STORE_STRING);
    }
    record_batch(items, count);
    return ESP_OK;
}

esp_err_t settings_store_erase_key(const char *key)
{
    if (!key) return ESP_ERR_INVALID_ARG;
    remove_entry(key);
    return ESP_OK;
}

esp_err_t settings_store_erase_all(void)
{
    s_entry_count = 0;
    return ESP_OK;
}

esp_err_t settings_store_commit(void)
{
    return ESP_OK;
}

const char *esp_err_to_name(esp_err_t code)
{
    switch (code) {
    case ESP_OK: return "ESP_OK";
    case ESP_FAIL: return "ESP_FAIL";
    case ESP_ERR_INVALID_ARG: return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_NVS_TYPE_MISMATCH: return "ESP_ERR_NVS_TYPE_MISMATCH";
    case ESP_ERR_NVS_INVALID_LENGTH: return "ESP_ERR_NVS_INVALID_LENGTH";
    default: return "ESP_ERR_UNKNOWN";
    }
}

/* ── Parser contract ─────────────────────────────────────────────────── */

static void test_parser(void)
{
    app_indicator_config_t parsed = {0};

    assert(app_indicator_parse(APP_INDICATOR_DEFAULT, &parsed));
    assert(parsed.mode == APP_INDICATOR_OFF);
    assert(parsed.brightness == 10);
    assert(parsed.manual_rgb == 0x22c55e);
    assert(parsed.palette[APP_INDICATOR_BOOT] == 0xffffff);
    assert(parsed.palette[APP_INDICATOR_ERROR] == 0xf59e0b);

    assert(app_indicator_parse(VALID_AUTO, &parsed));
    assert(parsed.mode == APP_INDICATOR_AUTO);
    assert(parsed.brightness == 37);
    assert(parsed.palette[APP_INDICATOR_BOOT] == 0x111111);
    assert(parsed.palette[APP_INDICATOR_ERROR] == 0x777777);

    assert(app_indicator_parse(VALID_MANUAL, &parsed));
    assert(parsed.mode == APP_INDICATOR_MANUAL);
    assert(parsed.brightness == 0);
    assert(parsed.manual_rgb == 0xabcdef);

    const char *invalid[] = {
        NULL,
        "",
        "1",
        "1,",
        "1,auto",
        "1,auto,",
        "1,auto,101,010203,111111,222222,333333,444444,555555,666666,777777",
        "1,auto,1000,010203,111111,222222,333333,444444,555555,666666,777777",
        "2,off,10,22c55e,ffffff,ef4444,22c55e,38bdf8,2563eb,a855f7,f59e0b",
        "1,off,10,22c55e",
        "1,off,10,22c55e,ffffff,ef4444,22c55e,38bdf8,2563eb,a855f7,f59e0b,",
        "1,off,10,22c55e,ffffff,ef4444,22c55e,38bdf8,2563eb,a855f7,f59e0z",
        "garbage",
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        assert(!app_indicator_parse(invalid[i], &parsed));
    }

    /* Invalid input must leave the caller's previous value untouched. */
    parsed.mode = APP_INDICATOR_MANUAL;
    parsed.brightness = 42;
    parsed.manual_rgb = 0x123456;
    assert(!app_indicator_parse("not-a-setting", &parsed));
    assert(parsed.mode == APP_INDICATOR_MANUAL);
    assert(parsed.brightness == 42);
    assert(parsed.manual_rgb == 0x123456);

    char overlong[APP_INDICATOR_CONFIG_LEN + 1];
    memset(overlong, 'a', APP_INDICATOR_CONFIG_LEN);
    overlong[APP_INDICATOR_CONFIG_LEN] = '\0';
    assert(!app_indicator_parse(overlong, &parsed));
}

/* ── Config load contract ────────────────────────────────────────────── */

/* app_main wraps app_config_load() in ESP_ERROR_CHECK, so returning ESP_OK
 * here is what keeps the boot path moving for every optional-setting case. */
static void load_or_fail(app_config_t *config)
{
    memset(config, 0xa5, sizeof(*config));
    assert(app_config_load(config) == ESP_OK);
}

static void assert_default_off(const app_config_t *config)
{
    app_indicator_config_t parsed = {0};
    assert(strcmp(config->led_indicator, APP_INDICATOR_DEFAULT) == 0);
    assert(app_indicator_parse(config->led_indicator, &parsed));
    assert(parsed.mode == APP_INDICATOR_OFF);
}

static void assert_valid_off(app_config_t *config)
{
    app_indicator_config_t parsed = {0};
    assert(config->led_indicator_available);
    assert(strcmp(config->led_indicator, APP_INDICATOR_DEFAULT) == 0);
    assert(app_indicator_parse(config->led_indicator, &parsed));
    assert(parsed.mode == APP_INDICATOR_OFF);
}

static void test_load_missing_key(void)
{
    reset_store();
    seed_common();
    app_config_t config;
    load_or_fail(&config);

    assert(config.led_indicator_available);
    assert_default_off(&config);
    assert(strcmp(config.wifi_ssid, "home-net") == 0);
    assert(strcmp(config.llm_model, "model-x") == 0);
    assert(s_indicator_writes == 0);
}

static void test_load_empty_value(void)
{
    reset_store();
    seed_common();
    set_entry("led_indicator", "", STORE_STRING);
    app_config_t config;
    load_or_fail(&config);

    app_indicator_config_t parsed = {0};
    assert(config.led_indicator_available);
    assert(config.led_indicator[0] == '\0');
    assert(!app_indicator_parse(config.led_indicator, &parsed));
    /* The controller therefore applies the documented Off default. */
    assert(app_indicator_parse(APP_INDICATOR_DEFAULT, &parsed));
    assert(parsed.mode == APP_INDICATOR_OFF);
    assert(strcmp(config.wifi_ssid, "home-net") == 0);
    assert(s_indicator_writes == 0);
}

static void test_load_invalid_text(void)
{
    static const char invalid[] = "1,auto,10,not-a-colour";
    reset_store();
    seed_common();
    set_entry("led_indicator", invalid, STORE_STRING);
    app_config_t config;
    load_or_fail(&config);

    app_indicator_config_t parsed = {0};
    assert(config.led_indicator_available);
    assert(strcmp(config.led_indicator, invalid) == 0);
    assert(!app_indicator_parse(config.led_indicator, &parsed));
    assert(app_indicator_parse(APP_INDICATOR_DEFAULT, &parsed));
    assert(parsed.mode == APP_INDICATOR_OFF);
    assert(strcmp(config.wifi_ssid, "home-net") == 0);
    assert(strcmp(config.llm_model, "model-x") == 0);
    assert(s_indicator_writes == 0);
    /* The invalid stored text is evidence; loading did not rewrite it. */
    assert(strcmp(find_entry("led_indicator")->value, invalid) == 0);
}

static void test_load_corrupt_key(store_mode_t mode)
{
    char stored_text[VALUE_SIZE];
    copy_text(stored_text, sizeof(stored_text), VALID_AUTO);
    if (mode == STORE_TOO_LONG) {
        /* The production loader reports ESP_ERR_NVS_INVALID_LENGTH for a value
         * that does not fit the 80-byte field, including its terminator. */
        memset(stored_text, 'f', APP_INDICATOR_CONFIG_LEN + 16);
        stored_text[APP_INDICATOR_CONFIG_LEN + 16] = '\0';
    }

    reset_store();
    seed_common();
    set_entry("led_indicator", stored_text, mode);

    app_config_t config;
    load_or_fail(&config);
    assert(!config.led_indicator_available);
    assert_default_off(&config);
    assert(strcmp(config.wifi_ssid, "home-net") == 0);
    assert(strcmp(config.llm_model, "model-x") == 0);
    assert(s_indicator_writes == 0);
    /* Boot must not erase or rewrite the unreadable stored value. */
    store_entry_t *stored = find_entry("led_indicator");
    assert(stored && stored->mode == mode);
    assert(strcmp(stored->value, stored_text) == 0);

    /* Recovery: a later successful read applies the valid stored setting. */
    set_entry("led_indicator", VALID_AUTO, STORE_STRING);
    load_or_fail(&config);
    app_indicator_config_t parsed = {0};
    assert(config.led_indicator_available);
    assert(strcmp(config.led_indicator, VALID_AUTO) == 0);
    assert(app_indicator_parse(config.led_indicator, &parsed));
    assert(parsed.mode == APP_INDICATOR_AUTO);

    /* And a valid Off is applied once the key is readable again. */
    set_entry("led_indicator", VALID_OFF, STORE_STRING);
    load_or_fail(&config);
    assert_valid_off(&config);
}

static void test_required_field_still_fails(void)
{
    reset_store();
    seed_common();
    set_entry("wifi_ssid", "home-net", STORE_TYPE_MISMATCH);
    set_entry("led_indicator", VALID_AUTO, STORE_STRING);

    app_config_t config;
    memset(&config, 0xa5, sizeof(config));
    /* Only the optional setting is recovered; a required read error still
     * propagates so genuinely inaccessible configuration is not hidden. */
    assert(app_config_load(&config) == ESP_ERR_NVS_TYPE_MISMATCH);
}

static void test_load_valid_values(void)
{
    static const struct {
        const char *text;
        app_indicator_mode_t mode;
        unsigned brightness;
    } cases[] = {
        {VALID_OFF, APP_INDICATOR_OFF, 10},
        {VALID_AUTO, APP_INDICATOR_AUTO, 37},
        {VALID_MANUAL, APP_INDICATOR_MANUAL, 0},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        reset_store();
        seed_common();
        set_entry("led_indicator", cases[i].text, STORE_STRING);
        app_config_t config;
        load_or_fail(&config);

        app_indicator_config_t parsed = {0};
        assert(config.led_indicator_available);
        assert(strcmp(config.led_indicator, cases[i].text) == 0);
        assert(app_indicator_parse(config.led_indicator, &parsed));
        assert(parsed.mode == cases[i].mode);
        assert(parsed.brightness == cases[i].brightness);
        assert(strcmp(config.wifi_ssid, "home-net") == 0);
        assert(s_indicator_writes == 0);
    }
}

/* ── SEC-03 save contract with the optional field ────────────────────── */

static void test_save_after_corrupt_indicator(void)
{
    reset_store();
    seed_common();
    set_entry("led_indicator", VALID_AUTO, STORE_TYPE_MISMATCH);

    app_config_t config;
    load_or_fail(&config);
    assert(!config.led_indicator_available);
    copy_text(config.llm_model, sizeof(config.llm_model), "model-y");

    assert(app_config_save(&config) == ESP_OK);
    /* One complete batch, no rollback. */
    assert(s_set_many_calls == 1);
    assert(strcmp(find_entry("wifi_ssid")->value, "home-net") == 0);
    assert(strcmp(find_entry("llm_model")->value, "model-y") == 0);
    /* An explicit full save writes the validated snapshot, repairing the
     * unreadable optional value from the safe default. */
    store_entry_t *stored = find_entry("led_indicator");
    assert(stored && stored->mode == STORE_STRING);
    assert(strcmp(stored->value, APP_INDICATOR_DEFAULT) == 0);

    load_or_fail(&config);
    assert(config.led_indicator_available);
    assert_default_off(&config);
}

static void test_failed_save_rolls_back_previous_settings(void)
{
    reset_store();
    seed_common();
    set_entry("led_indicator", VALID_AUTO, STORE_TYPE_MISMATCH);

    app_config_t config;
    load_or_fail(&config);
    assert(!config.led_indicator_available);
    copy_text(config.llm_model, sizeof(config.llm_model), "model-y");

    s_fail_next_set_many = true;
    assert(app_config_save(&config) != ESP_OK);
    /* The loader now provides a previous snapshot even with an unreadable
     * optional key, so the batch failure is rolled back to prior values. */
    assert(s_set_many_calls == 2);
    assert(strcmp(find_entry("wifi_ssid")->value, "home-net") == 0);
    assert(strcmp(find_entry("llm_model")->value, "model-x") == 0);
    assert(batch_value("wifi_ssid") != NULL);
    assert(strcmp(batch_value("wifi_ssid"), "home-net") == 0);
    assert(batch_value("llm_model") != NULL);
    assert(strcmp(batch_value("llm_model"), "model-x") == 0);
}

int main(void)
{
    test_parser();
    test_load_missing_key();
    test_load_empty_value();
    test_load_invalid_text();
    test_load_corrupt_key(STORE_TYPE_MISMATCH);
    test_load_corrupt_key(STORE_TOO_LONG);
    test_load_corrupt_key(STORE_READ_ERROR);
    test_required_field_still_fails();
    test_load_valid_values();
    test_save_after_corrupt_indicator();
    test_failed_save_rolls_back_previous_settings();
    puts("PASS: indicator parser plus optional-setting load fallback and SEC-03 save rollback");
    return 0;
}
