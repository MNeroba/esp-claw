/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_config.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "nvs.h"
#include "settings_store.h"

// Increment only when stored settings become incompatible.
#define APP_CONFIG_SCHEMA_KEY      "cfg_ver"
#define APP_CONFIG_SCHEMA_VERSION  "1"

static const char *TAG = "app_config";

typedef struct {
    const char *key;
    const char *default_value;
    size_t offset;
    size_t size;
    /* SIZE_MAX for required settings. Optional settings point at the bool that
     * records whether the stored value could be read. */
    size_t available_offset;
} app_config_field_t;

#define APP_CONFIG_FIELD(member, nvs_key, default_literal) \
    { nvs_key, default_literal, offsetof(app_config_t, member), \
      sizeof(((app_config_t *)0)->member), SIZE_MAX }

#define APP_CONFIG_OPTIONAL_FIELD(member, nvs_key, default_literal, available_member) \
    { nvs_key, default_literal, offsetof(app_config_t, member), \
      sizeof(((app_config_t *)0)->member), offsetof(app_config_t, available_member) }

#define APP_DEFAULT_LLM_API_KEY              ""
#define APP_DEFAULT_LLM_BACKEND_TYPE         ""
#define APP_DEFAULT_LLM_ENDPOINT_PROVIDER    "static"
#define APP_DEFAULT_LLM_MODEL                ""
#define APP_DEFAULT_LLM_BASE_URL             ""
#define APP_DEFAULT_LLM_AUTH_TYPE            ""
#define APP_DEFAULT_LLM_TIMEOUT_MS           "120000"
#define APP_DEFAULT_LLM_MAX_TOKENS           "8192"
#define APP_DEFAULT_LLM_DEFAULT_IMAGE_MAX_BYTES "524288"
#define APP_DEFAULT_LLM_MAX_TOKENS_FIELD     ""
#define APP_DEFAULT_LLM_REASONING_EFFORT     "medium"
#define APP_DEFAULT_LLM_SUPPORTS_TOOLS       "false"
#define APP_DEFAULT_LLM_SUPPORTS_VISION      "false"
#define APP_DEFAULT_LLM_IMAGE_REMOTE_URL_ONLY "false"
#define APP_DEFAULT_TG_BOT_TOKEN             ""
#define APP_DEFAULT_TG_ADMIN_USER_ID         ""
#define APP_DEFAULT_TG_SEND_REASONING        "false"
#define APP_DEFAULT_TG_LANGUAGE              "auto"
#define APP_DEFAULT_TG_LIVE_PROGRESS         "true"
#define APP_DEFAULT_TG_NOTIFICATIONS         "true"
#define APP_DEFAULT_TG_QUICK_ACTIONS         "false"
#define APP_DEFAULT_IMAGE_QUALITY             "balanced"
#define APP_DEFAULT_IMAGE_AUTO_OPTIMIZE       "true"
#define APP_DEFAULT_SESSION_RETENTION_DAYS    "0"
#define APP_DEFAULT_MEMORY_MODE               "smart"
#define APP_DEFAULT_AUTO_COMPACTION          "true"
#define APP_DEFAULT_CONTEXT_TARGET           "16384"
#define APP_DEFAULT_RECENT_MESSAGES          "12"
#define APP_DEFAULT_SUMMARY_BUDGET           "1024"
#define APP_DEFAULT_TG_AUTO_REGISTER         "true"
#define APP_DEFAULT_SEARCH_BRAVE_KEY         ""
#define APP_DEFAULT_SEARCH_PROVIDER          "tavily"
#define APP_DEFAULT_SEARCH_TAVILY_KEY        ""
#define APP_DEFAULT_ENABLED_CAP_GROUPS       ""
#define APP_DEFAULT_LLM_VISIBLE_CAP_GROUPS   ""
#define APP_DEFAULT_ENABLED_LUA_MODULES      ""
#define APP_DEFAULT_TIME_TIMEZONE            "EET-2EEST,M3.5.0/3,M10.5.0/4"

static const app_config_field_t s_fields[] = {
    APP_CONFIG_FIELD(wifi_ssid, "wifi_ssid", APP_WIFI_SSID),
    APP_CONFIG_FIELD(wifi_password, "wifi_password", APP_WIFI_PASSWORD),
    APP_CONFIG_FIELD(ap_ssid, "ap_ssid", ""),
    APP_CONFIG_FIELD(ap_password, "ap_password", ""),
    APP_CONFIG_FIELD(ap_behavior, "ap_behavior", "keep"),
    APP_CONFIG_FIELD(llm_api_key, "llm_api_key", APP_DEFAULT_LLM_API_KEY),
    APP_CONFIG_FIELD(llm_backend_type, "llm_backend", APP_DEFAULT_LLM_BACKEND_TYPE),
    APP_CONFIG_FIELD(llm_endpoint_provider, "llm_endpoint", APP_DEFAULT_LLM_ENDPOINT_PROVIDER),
    APP_CONFIG_FIELD(llm_model, "llm_model", APP_DEFAULT_LLM_MODEL),
    APP_CONFIG_FIELD(llm_base_url, "llm_base_url", APP_DEFAULT_LLM_BASE_URL),
    APP_CONFIG_FIELD(llm_auth_type, "llm_auth_type", APP_DEFAULT_LLM_AUTH_TYPE),
    APP_CONFIG_FIELD(llm_timeout_ms, "llm_timeout_ms", APP_DEFAULT_LLM_TIMEOUT_MS),
    APP_CONFIG_FIELD(llm_max_tokens, "llm_max_tokens", APP_DEFAULT_LLM_MAX_TOKENS),
    APP_CONFIG_FIELD(llm_default_image_max_bytes, "llm_img_max_b", APP_DEFAULT_LLM_DEFAULT_IMAGE_MAX_BYTES),
    APP_CONFIG_FIELD(llm_max_tokens_field, "llm_max_toks_f", APP_DEFAULT_LLM_MAX_TOKENS_FIELD),
    APP_CONFIG_FIELD(llm_reasoning_effort, "llm_reason_eff", APP_DEFAULT_LLM_REASONING_EFFORT),
    APP_CONFIG_FIELD(llm_supports_tools, "llm_sup_tools", APP_DEFAULT_LLM_SUPPORTS_TOOLS),
    APP_CONFIG_FIELD(llm_supports_vision, "llm_sup_vis", APP_DEFAULT_LLM_SUPPORTS_VISION),
    APP_CONFIG_FIELD(llm_image_remote_url_only, "llm_img_url_o", APP_DEFAULT_LLM_IMAGE_REMOTE_URL_ONLY),
    APP_CONFIG_FIELD(tg_bot_token, "tg_bot_token", APP_DEFAULT_TG_BOT_TOKEN),
    APP_CONFIG_FIELD(tg_admin_user_id, "tg_admin_id", APP_DEFAULT_TG_ADMIN_USER_ID),
    APP_CONFIG_FIELD(tg_send_reasoning, "tg_send_reason", APP_DEFAULT_TG_SEND_REASONING),
    APP_CONFIG_FIELD(tg_language, "tg_language", APP_DEFAULT_TG_LANGUAGE),
    APP_CONFIG_FIELD(tg_live_progress, "tg_live_prog", APP_DEFAULT_TG_LIVE_PROGRESS),
    APP_CONFIG_FIELD(tg_notifications, "tg_notify", APP_DEFAULT_TG_NOTIFICATIONS),
    APP_CONFIG_FIELD(tg_quick_actions, "tg_quick_act", APP_DEFAULT_TG_QUICK_ACTIONS),
    APP_CONFIG_FIELD(image_quality, "img_quality", APP_DEFAULT_IMAGE_QUALITY),
    APP_CONFIG_FIELD(image_auto_optimize, "img_auto_opt", APP_DEFAULT_IMAGE_AUTO_OPTIMIZE),
    APP_CONFIG_FIELD(session_retention_days, "sess_ret", APP_DEFAULT_SESSION_RETENTION_DAYS),
    APP_CONFIG_FIELD(memory_mode, "mem_mode", APP_DEFAULT_MEMORY_MODE),
    APP_CONFIG_FIELD(auto_compaction, "auto_comp", APP_DEFAULT_AUTO_COMPACTION),
    APP_CONFIG_FIELD(context_target_tokens, "ctx_target", APP_DEFAULT_CONTEXT_TARGET),
    APP_CONFIG_FIELD(recent_messages, "recent_msg", APP_DEFAULT_RECENT_MESSAGES),
    APP_CONFIG_FIELD(summary_budget, "sum_budget", APP_DEFAULT_SUMMARY_BUDGET),
    APP_CONFIG_FIELD(tg_auto_register, "tg_auto_reg", APP_DEFAULT_TG_AUTO_REGISTER),
    APP_CONFIG_FIELD(search_brave_key, "brave_key", APP_DEFAULT_SEARCH_BRAVE_KEY),
    APP_CONFIG_FIELD(search_provider, "search_provider", APP_DEFAULT_SEARCH_PROVIDER),
    APP_CONFIG_FIELD(search_tavily_key, "tavily_key", APP_DEFAULT_SEARCH_TAVILY_KEY),
    APP_CONFIG_FIELD(search_http_allowlist, "http_allow_ls", APP_SEARCH_HTTP_ALLOWLIST),
    APP_CONFIG_FIELD(mcp_policy, "mcp_policy", ""),
    APP_CONFIG_FIELD(enabled_cap_groups, "en_cap_groups", APP_DEFAULT_ENABLED_CAP_GROUPS),
    APP_CONFIG_FIELD(llm_visible_cap_groups, "vis_cap_groups", APP_DEFAULT_LLM_VISIBLE_CAP_GROUPS),
    APP_CONFIG_FIELD(enabled_lua_modules, "en_lua_mods", APP_DEFAULT_ENABLED_LUA_MODULES),
    APP_CONFIG_FIELD(time_timezone, "time_timezone", APP_DEFAULT_TIME_TIMEZONE),
    APP_CONFIG_OPTIONAL_FIELD(led_indicator, "led_indicator", APP_INDICATOR_DEFAULT,
                              led_indicator_available),
};

static inline char *app_config_field_ptr(app_config_t *config, const app_config_field_t *field)
{
    return (char *)config + field->offset;
}

static inline const char *app_config_field_cptr(const app_config_t *config, const app_config_field_t *field)
{
    return (const char *)config + field->offset;
}

/* Availability flags belong to the in-RAM snapshot only and are never stored. */
static inline bool *app_config_field_available(app_config_t *config, const app_config_field_t *field)
{
    if (field->available_offset == SIZE_MAX) {
        return NULL;
    }
    return (bool *)((char *)config + field->available_offset);
}

static bool app_config_ap_behavior_is_valid(const char *ap_behavior)
{
    return !ap_behavior || ap_behavior[0] == '\0' ||
           strcmp(ap_behavior, "keep") == 0 ||
           strcmp(ap_behavior, "close_on_sta") == 0;
}

static esp_err_t app_config_upgrade_endpoint_settings(void)
{
    bool migrated = false;
    esp_err_t err = settings_store_has_key("llm_endpoint", &migrated);
    if (err != ESP_OK) return err;
    if (!migrated) {
        char backend[32];
        char auth[32];
        const char *provider = "static";
        err = settings_store_get_string("llm_backend", backend, sizeof(backend), APP_DEFAULT_LLM_BACKEND_TYPE);
        if (err != ESP_OK) return err;
        err = settings_store_get_string("llm_auth_type", auth, sizeof(auth), "");
        if (err != ESP_OK) return err;

        if (strcmp(backend, "anthropic_compatible") == 0 &&
                (!auth[0] || strcmp(auth, "none") == 0)) {
            err = settings_store_set_string("llm_auth_type", "api-key");
            if (err != ESP_OK) return err;
        }
        err = settings_store_set_string("llm_endpoint", provider);
        if (err != ESP_OK) return err;
    }

    return settings_store_commit();
}

esp_err_t app_config_init(void)
{
    char stored_version[8];

    ESP_RETURN_ON_ERROR(settings_store_init(&(settings_store_config_t) {
        .namespace_name = "app",
    }), TAG, "Failed to initialize app settings");

    esp_err_t err = settings_store_get_string(APP_CONFIG_SCHEMA_KEY, stored_version, sizeof(stored_version), "");
    if (err != ESP_OK && err != ESP_ERR_NVS_TYPE_MISMATCH && err != ESP_ERR_NVS_INVALID_LENGTH) {
        ESP_LOGE(TAG, "Failed to read config schema version: %s", esp_err_to_name(err));
        return err;
    }
    if (err == ESP_OK && strcmp(stored_version, APP_CONFIG_SCHEMA_VERSION) == 0) {
        ESP_LOGI(TAG, "Using config schema version %s", stored_version);
        return app_config_upgrade_endpoint_settings();
    }

    if (err == ESP_ERR_NVS_TYPE_MISMATCH || err == ESP_ERR_NVS_INVALID_LENGTH) {
        ESP_LOGW(TAG, "Resetting app config: invalid schema version");
    } else if (stored_version[0] == '\0') {
        ESP_LOGW(TAG, "Resetting app config: schema version is missing");
    } else {
        ESP_LOGW(TAG, "Resetting app config: stored schema=%s current=%s",
                 stored_version, APP_CONFIG_SCHEMA_VERSION);
    }

    ESP_RETURN_ON_ERROR(settings_store_erase_all(), TAG, "Failed to reset app config");
    ESP_RETURN_ON_ERROR(settings_store_set_string(APP_CONFIG_SCHEMA_KEY, APP_CONFIG_SCHEMA_VERSION),
                        TAG, "Failed to save config schema version");
    return app_config_upgrade_endpoint_settings();
}

void app_config_load_defaults(app_config_t *config)
{
    if (!config) {
        return;
    }

    memset(config, 0, sizeof(*config));

    for (size_t i = 0; i < sizeof(s_fields) / sizeof(s_fields[0]); ++i) {
        strlcpy(app_config_field_ptr(config, &s_fields[i]),
                s_fields[i].default_value ? s_fields[i].default_value : "",
                s_fields[i].size);
        bool *available = app_config_field_available(config, &s_fields[i]);
        if (available) {
            *available = true;
        }
    }
}

esp_err_t app_config_load(app_config_t *config)
{
    if (!config) {
        return ESP_ERR_INVALID_ARG;
    }

    app_config_load_defaults(config);

    for (size_t i = 0; i < sizeof(s_fields) / sizeof(s_fields[0]); ++i) {
        esp_err_t err = settings_store_get_string(s_fields[i].key,
                                                  app_config_field_ptr(config, &s_fields[i]),
                                                  s_fields[i].size,
                                                  s_fields[i].default_value);
        if (err == ESP_OK) {
            continue;
        }

        bool *available = app_config_field_available(config, &s_fields[i]);
        if (!available) {
            return err;
        }

        /* An optional setting must not block startup. Keep the documented
         * default in RAM, leave the stored value untouched for evidence and a
         * later recovery, and let callers see that this snapshot is fallback. */
        *available = false;
        strlcpy(app_config_field_ptr(config, &s_fields[i]),
                s_fields[i].default_value ? s_fields[i].default_value : "",
                s_fields[i].size);
        ESP_LOGW(TAG, "Optional setting %s is unavailable (%s); using default",
                 s_fields[i].key, esp_err_to_name(err));
    }

    // Preserve the legacy provider when upgrading settings without a selection.
    bool has_provider = false;
    esp_err_t provider_err = settings_store_has_key("search_provider", &has_provider);
    if (provider_err != ESP_OK) {
        return provider_err;
    }
    if (!has_provider && !config->search_tavily_key[0] && config->search_brave_key[0]) {
        strlcpy(config->search_provider, "brave", sizeof(config->search_provider));
    }

    // Replace the removed China-hosted search provider in existing settings.
    if (strcmp(config->search_provider, "bocha") == 0) {
        strlcpy(config->search_provider, "tavily", sizeof(config->search_provider));
        esp_err_t migration_err = settings_store_set_string("search_provider", config->search_provider);
        if (migration_err != ESP_OK) {
            return migration_err;
        }
    }
    bool obsolete_key_exists = false;
    esp_err_t obsolete_key_err = settings_store_has_key("bocha_key", &obsolete_key_exists);
    if (obsolete_key_err == ESP_OK && obsolete_key_exists) {
        obsolete_key_err = settings_store_erase_key("bocha_key");
    }
    if (obsolete_key_err != ESP_OK) {
        ESP_LOGW(TAG, "Could not remove obsolete search-provider key: %s", esp_err_to_name(obsolete_key_err));
    }

    for (size_t i = 0; i < sizeof(s_fields) / sizeof(s_fields[0]); ++i) {
        bool exists = false;

        if (strcmp(s_fields[i].key, "http_allow_ls") != 0) {
            continue;
        }

        esp_err_t err = settings_store_has_key(s_fields[i].key, &exists);
        if (err != ESP_OK) {
            return err;
        }
        if (exists) {
            continue;
        }

        err = settings_store_set_string(s_fields[i].key,
                                        app_config_field_ptr(config, &s_fields[i]));
        if (err != ESP_OK) {
            return err;
        }
    }

    return ESP_OK;
}

esp_err_t app_config_save(const app_config_t *config)
{
    const size_t count = sizeof(s_fields) / sizeof(s_fields[0]);
    settings_store_kv_t *items = calloc(count, sizeof(*items));
    settings_store_kv_t *rollback = calloc(count, sizeof(*rollback));
    app_config_t *previous = calloc(1, sizeof(*previous));

    if (!config) {
        free(items); free(rollback); free(previous);
        return ESP_ERR_INVALID_ARG;
    }
    if (!items || !rollback || !previous) {
        free(items); free(rollback); free(previous);
        return ESP_ERR_NO_MEM;
    }

    for (size_t i = 0; i < count; ++i) {
        items[i].key = s_fields[i].key;
        items[i].value = app_config_field_cptr(config, &s_fields[i]);
        rollback[i].key = s_fields[i].key;
    }
    /* Keep the previous complete snapshot for a bounded rollback if the single
     * commit fails. A failed rollback is reported, never hidden. */
    bool have_previous = app_config_load(previous) == ESP_OK;
    if (have_previous) {
        for (size_t i = 0; i < count; ++i) {
            rollback[i].value = app_config_field_cptr(previous, &s_fields[i]);
        }
    }

    esp_err_t err = settings_store_set_many(items, count);
    if (err == ESP_OK) {
        /* A successful NVS commit is not a readback proof. Detect a partial
         * namespace image before reporting the save as complete. */
        app_config_t *check = calloc(1, sizeof(*check));
        if (!check) {
            err = ESP_ERR_NO_MEM;
        } else if (app_config_load(check) != ESP_OK) {
            err = ESP_ERR_INVALID_STATE;
        } else {
            for (size_t i = 0; i < count; ++i) {
                if (strcmp(app_config_field_cptr(check, &s_fields[i]),
                           app_config_field_cptr(config, &s_fields[i])) != 0) {
                    err = ESP_ERR_INVALID_STATE;
                    break;
                }
            }
        }
        free(check);
    }
    if (err != ESP_OK && have_previous) {
        esp_err_t rollback_err = settings_store_set_many(rollback, count);
        if (rollback_err != ESP_OK) {
            ESP_LOGE(TAG, "Config commit failed and rollback failed: commit=%s rollback=%s",
                     esp_err_to_name(err), esp_err_to_name(rollback_err));
        } else {
            ESP_LOGW(TAG, "Config commit failed; previous values restored: %s",
                     esp_err_to_name(err));
        }
    }
    free(items);
    free(rollback);
    free(previous);
    return err;
}

esp_err_t app_config_validate_wifi(const app_config_t *config, const char **message)
{
    if (message) {
        *message = NULL;
    }
    if (!config) {
        if (message) {
            *message = "Missing Wi-Fi configuration";
        }
        return ESP_ERR_INVALID_ARG;
    }
    if (config->wifi_ssid[0] != '\0' && strlen(config->wifi_ssid) >= 32) {
        if (message) {
            *message = "wifi_ssid must be 1-31 characters";
        }
        return ESP_ERR_INVALID_ARG;
    }
    if (config->wifi_password[0] != '\0') {
        size_t wifi_password_len = strlen(config->wifi_password);
        if (wifi_password_len < 8 || wifi_password_len > 63) {
            if (message) {
                *message = "wifi_password must be empty or 8-63 characters";
            }
            return ESP_ERR_INVALID_ARG;
        }
    }
    if (config->ap_password[0] != '\0') {
        size_t ap_password_len = strlen(config->ap_password);
        if (ap_password_len < 8 || ap_password_len > 63) {
            if (message) {
                *message = "ap_password must be empty or 8-63 characters";
            }
            return ESP_ERR_INVALID_ARG;
        }
    }
    if (config->ap_ssid[0] != '\0' && strlen(config->ap_ssid) > 32) {
        if (message) {
            *message = "ap_ssid must be 1-32 characters";
        }
        return ESP_ERR_INVALID_ARG;
    }
    if (!app_config_ap_behavior_is_valid(config->ap_behavior)) {
        if (message) {
            *message = "ap_behavior must be keep or close_on_sta";
        }
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

void app_config_to_claw(const app_config_t *config, app_claw_config_t *out)
{
    if (!config || !out) {
        return;
    }

    memset(out, 0, sizeof(*out));

    strlcpy(out->llm_api_key, config->llm_api_key, sizeof(out->llm_api_key));
    strlcpy(out->llm_backend_type, config->llm_backend_type, sizeof(out->llm_backend_type));
    strlcpy(out->llm_endpoint_provider, config->llm_endpoint_provider, sizeof(out->llm_endpoint_provider));
    strlcpy(out->llm_model, config->llm_model, sizeof(out->llm_model));
    strlcpy(out->llm_base_url, config->llm_base_url, sizeof(out->llm_base_url));
    strlcpy(out->llm_auth_type, config->llm_auth_type, sizeof(out->llm_auth_type));
    strlcpy(out->llm_timeout_ms, config->llm_timeout_ms, sizeof(out->llm_timeout_ms));
    strlcpy(out->llm_max_tokens, config->llm_max_tokens, sizeof(out->llm_max_tokens));
    strlcpy(out->llm_default_image_max_bytes,
            config->llm_default_image_max_bytes,
            sizeof(out->llm_default_image_max_bytes));
    strlcpy(out->llm_max_tokens_field, config->llm_max_tokens_field, sizeof(out->llm_max_tokens_field));
    strlcpy(out->llm_reasoning_effort, config->llm_reasoning_effort, sizeof(out->llm_reasoning_effort));
    strlcpy(out->llm_supports_tools, config->llm_supports_tools, sizeof(out->llm_supports_tools));
    strlcpy(out->llm_supports_vision, config->llm_supports_vision, sizeof(out->llm_supports_vision));
    strlcpy(out->llm_image_remote_url_only,
            config->llm_image_remote_url_only,
            sizeof(out->llm_image_remote_url_only));
    strlcpy(out->tg_bot_token, config->tg_bot_token, sizeof(out->tg_bot_token));
    strlcpy(out->tg_admin_user_id, config->tg_admin_user_id, sizeof(out->tg_admin_user_id));
    strlcpy(out->tg_send_reasoning, config->tg_send_reasoning, sizeof(out->tg_send_reasoning));
    strlcpy(out->tg_language, config->tg_language, sizeof(out->tg_language));
    strlcpy(out->tg_live_progress, config->tg_live_progress, sizeof(out->tg_live_progress));
    strlcpy(out->tg_notifications, config->tg_notifications, sizeof(out->tg_notifications));
    strlcpy(out->tg_quick_actions, config->tg_quick_actions, sizeof(out->tg_quick_actions));
    strlcpy(out->image_quality, config->image_quality, sizeof(out->image_quality));
    strlcpy(out->image_auto_optimize, config->image_auto_optimize, sizeof(out->image_auto_optimize));
    strlcpy(out->session_retention_days, config->session_retention_days, sizeof(out->session_retention_days));
    strlcpy(out->memory_mode, config->memory_mode, sizeof(out->memory_mode));
    strlcpy(out->auto_compaction, config->auto_compaction, sizeof(out->auto_compaction));
    strlcpy(out->context_target_tokens, config->context_target_tokens, sizeof(out->context_target_tokens));
    strlcpy(out->recent_messages, config->recent_messages, sizeof(out->recent_messages));
    strlcpy(out->summary_budget, config->summary_budget, sizeof(out->summary_budget));
    strlcpy(out->tg_auto_register, config->tg_auto_register, sizeof(out->tg_auto_register));
    strlcpy(out->search_brave_key, config->search_brave_key, sizeof(out->search_brave_key));
    strlcpy(out->search_provider, config->search_provider, sizeof(out->search_provider));
    strlcpy(out->search_tavily_key, config->search_tavily_key, sizeof(out->search_tavily_key));
    strlcpy(out->search_http_allowlist,
            config->search_http_allowlist,
            sizeof(out->search_http_allowlist));
    strlcpy(out->mcp_policy, config->mcp_policy, sizeof(out->mcp_policy));
    strlcpy(out->enabled_cap_groups, config->enabled_cap_groups, sizeof(out->enabled_cap_groups));
    strlcpy(out->llm_visible_cap_groups, config->llm_visible_cap_groups, sizeof(out->llm_visible_cap_groups));
    strlcpy(out->enabled_lua_modules, config->enabled_lua_modules, sizeof(out->enabled_lua_modules));
}

const char *app_config_get_timezone(const app_config_t *config)
{
    return config ? config->time_timezone : NULL;
}
