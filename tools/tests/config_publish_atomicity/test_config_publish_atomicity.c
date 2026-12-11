/* SPDX-License-Identifier: Apache-2.0 */
/* Host regression for the all-or-nothing publication of the 45-field
 * configuration snapshot (SEC-03). Compiles the production app_config.c
 * against an in-memory settings store with fault injection; no ESP-IDF,
 * NVS, network or device is involved. */
#include "app_config.h"

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "settings_store.h"

#define FAKE_KEY_LEN 40
#define FAKE_MAX_ENTRIES 80

typedef struct {
    bool used;
    char key[FAKE_KEY_LEN];
    char value[APP_CONFIG_STR_LEN];
} fake_entry_t;

static fake_entry_t s_entries[FAKE_MAX_ENTRIES];
static const char *s_fail_get_key;
static int s_fail_set_at = -1;
static bool s_fail_commit_once;
static bool s_corrupt_after_commit;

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

/* The validator only calls this for a non-empty mcp_policy value; these
 * fixtures never set one. */
bool app_capabilities_mcp_policy_valid(const char *policy)
{
    (void)policy;
    return true;
}

static fake_entry_t *find_entry(const char *key)
{
    for (size_t i = 0; i < FAKE_MAX_ENTRIES; i++) {
        if (s_entries[i].used && strcmp(s_entries[i].key, key) == 0) {
            return &s_entries[i];
        }
    }
    return NULL;
}

static void store_put(const char *key, const char *value)
{
    fake_entry_t *entry = find_entry(key);

    if (!entry) {
        for (size_t i = 0; i < FAKE_MAX_ENTRIES; i++) {
            if (!s_entries[i].used) {
                entry = &s_entries[i];
                entry->used = true;
                strlcpy(entry->key, key, sizeof(entry->key));
                break;
            }
        }
    }
    assert(entry != NULL);
    strlcpy(entry->value, value ? value : "", sizeof(entry->value));
}

esp_err_t settings_store_get_string(const char *key, char *buf, size_t buf_size,
                                    const char *default_value)
{
    if (!key || !buf || buf_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_fail_get_key && strcmp(s_fail_get_key, key) == 0) {
        return ESP_FAIL;
    }
    fake_entry_t *entry = find_entry(key);
    if (!entry) {
        if (default_value) {
            strlcpy(buf, default_value, buf_size);
        } else {
            buf[0] = '\0';
        }
        return ESP_OK;
    }
    strlcpy(buf, entry->value, buf_size);
    return ESP_OK;
}

esp_err_t settings_store_has_key(const char *key, bool *exists)
{
    if (!key || !exists) {
        return ESP_ERR_INVALID_ARG;
    }
    *exists = find_entry(key) != NULL;
    return ESP_OK;
}

esp_err_t settings_store_set_string(const char *key, const char *value)
{
    if (!key) {
        return ESP_ERR_INVALID_ARG;
    }
    store_put(key, value);
    return ESP_OK;
}

esp_err_t settings_store_set_many(const settings_store_kv_t *items, size_t count)
{
    if (!items || count == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    int index = 0;

    for (size_t i = 0; i < count; i++) {
        if (s_fail_set_at == index) {
            s_fail_set_at = -1;
            return ESP_ERR_NO_MEM;
        }
        if (!items[i].key) {
            return ESP_ERR_INVALID_ARG;
        }
        store_put(items[i].key, items[i].value);
        index++;
    }
    if (s_fail_commit_once) {
        s_fail_commit_once = false;
        return ESP_ERR_INVALID_STATE; /* Writes applied, commit reported failed. */
    }
    if (s_corrupt_after_commit) {
        s_corrupt_after_commit = false;
        store_put("wifi_ssid", "readback-mismatch");
    }
    return ESP_OK;
}

esp_err_t settings_store_init(const settings_store_config_t *config)
{
    (void)config;
    return ESP_OK;
}

esp_err_t settings_store_erase_key(const char *key)
{
    fake_entry_t *entry = find_entry(key);
    if (entry) {
        memset(entry, 0, sizeof(*entry));
    }
    return ESP_OK;
}

esp_err_t settings_store_erase_all(void)
{
    memset(s_entries, 0, sizeof(s_entries));
    return ESP_OK;
}

esp_err_t settings_store_commit(void)
{
    return ESP_OK;
}

static void reset_store(void)
{
    memset(s_entries, 0, sizeof(s_entries));
    s_fail_get_key = NULL;
    s_fail_set_at = -1;
    s_fail_commit_once = false;
    s_corrupt_after_commit = false;
}

static void snapshot(char out[][APP_CONFIG_STR_LEN])
{
    for (size_t i = 0; i < app_config_field_count(); i++) {
        const app_config_field_t *field = app_config_field_at(i);
        fake_entry_t *entry = find_entry(app_config_field_nvs_key(field));
        assert(entry != NULL);
        strlcpy(out[i], entry->value, APP_CONFIG_STR_LEN);
    }
}

static void expect_snapshot_matches(const char expected[][APP_CONFIG_STR_LEN])
{
    for (size_t i = 0; i < app_config_field_count(); i++) {
        const app_config_field_t *field = app_config_field_at(i);
        fake_entry_t *entry = find_entry(app_config_field_nvs_key(field));
        assert(entry != NULL);
        if (strcmp(entry->value, expected[i]) != 0) {
            fprintf(stderr, "field %s changed after failed save\n",
                    app_config_field_name(field));
            assert(false);
        }
    }
}

int main(void)
{
    static char baseline[64][APP_CONFIG_STR_LEN];
    app_config_t saved;
    app_config_t desired;

    assert(app_config_field_count() == 45);
    reset_store();
    app_config_load_defaults(&saved);
    assert(app_config_save(&saved) == ESP_OK);
    snapshot(baseline);

    /* Healthy publication commits all 45 keys. */
    desired = saved;
    strlcpy(desired.wifi_ssid, "atomic-ok", sizeof(desired.wifi_ssid));
    assert(app_config_save(&desired) == ESP_OK);
    fake_entry_t *entry = find_entry("wifi_ssid");
    assert(entry && strcmp(entry->value, "atomic-ok") == 0);
    assert(app_config_save(&saved) == ESP_OK);
    snapshot(baseline);

    /* A commit failure after writes must restore the previous complete
     * snapshot instead of leaving a mixed image. */
    desired = saved;
    strlcpy(desired.wifi_ssid, "atomic-fail", sizeof(desired.wifi_ssid));
    s_fail_commit_once = true;
    assert(app_config_save(&desired) != ESP_OK);
    expect_snapshot_matches((const char (*)[APP_CONFIG_STR_LEN])baseline);

    /* A post-commit readback mismatch is also rolled back. */
    s_corrupt_after_commit = true;
    assert(app_config_save(&desired) == ESP_ERR_INVALID_STATE);
    expect_snapshot_matches((const char (*)[APP_CONFIG_STR_LEN])baseline);

    /* A write failure before commit rolls back because prior values are
     * readable. */
    desired = saved;
    strlcpy(desired.wifi_ssid, "atomic-write-fail", sizeof(desired.wifi_ssid));
    s_fail_set_at = 5;
    assert(app_config_save(&desired) != ESP_OK);
    expect_snapshot_matches((const char (*)[APP_CONFIG_STR_LEN])baseline);

    /* If the prior snapshot is unreadable, the save must fail closed before
     * publishing any key: there is no rollback source. */
    desired = saved;
    strlcpy(desired.wifi_ssid, "no-rollback-source", sizeof(desired.wifi_ssid));
    s_fail_get_key = "llm_model";
    s_fail_commit_once = true;
    assert(app_config_save(&desired) == ESP_ERR_INVALID_STATE);
    assert(s_fail_commit_once); /* No commit was attempted. */
    expect_snapshot_matches((const char (*)[APP_CONFIG_STR_LEN])baseline);
    s_fail_get_key = NULL;
    s_fail_commit_once = false;

    puts("PASS: 45-field configuration save is all-or-nothing with bounded rollback");
    return 0;
}
