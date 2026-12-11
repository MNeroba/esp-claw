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

static esp_err_t app_config_upgrade_endpoint_settings(void)
{
    bool migrated = false;
    esp_err_t err = settings_store_has_key("llm_endpoint", &migrated);
    if (err != ESP_OK) return err;
    if (!migrated) {
        char backend[32];
        char auth[32];
        const char *provider = "static";
        err = settings_store_get_string("llm_backend", backend, sizeof(backend), "");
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

    for (size_t i = 0; i < app_config_field_count(); ++i) {
        const app_config_field_t *field = app_config_field_at(i);
        strlcpy(app_config_field_value_mut(config, field),
                app_config_field_default(field),
                app_config_field_size(field));
        app_config_field_set_available(config, field, true);
    }
}

esp_err_t app_config_load(app_config_t *config)
{
    if (!config) {
        return ESP_ERR_INVALID_ARG;
    }

    app_config_load_defaults(config);

    for (size_t i = 0; i < app_config_field_count(); ++i) {
        const app_config_field_t *field = app_config_field_at(i);
        esp_err_t err = settings_store_get_string(app_config_field_nvs_key(field),
                                                  app_config_field_value_mut(config, field),
                                                  app_config_field_size(field),
                                                  app_config_field_default(field));
        if (err == ESP_OK) {
            continue;
        }

        if (!app_config_field_is_optional(field)) {
            /* Required settings still block the load. */
            return err;
        }

        /* An optional setting must not block startup. Keep the documented
         * default in RAM, leave the stored value untouched for evidence and a
         * later recovery, and let callers see that this snapshot is fallback. */
        app_config_field_set_available(config, field, false);
        strlcpy(app_config_field_value_mut(config, field),
                app_config_field_default(field),
                app_config_field_size(field));
        ESP_LOGW(TAG, "Optional setting %s is unavailable (%s); using default",
                 app_config_field_nvs_key(field), esp_err_to_name(err));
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

    /* Seed the HTTP allowlist default once so later UI edits start from the
     * build-time contract instead of an implicit runtime fallback. */
    const app_config_field_t *allowlist = app_config_field_find_by_nvs_key("http_allow_ls");
    if (allowlist) {
        bool exists = false;
        esp_err_t err = settings_store_has_key(app_config_field_nvs_key(allowlist), &exists);
        if (err != ESP_OK) {
            return err;
        }
        if (!exists) {
            err = settings_store_set_string(app_config_field_nvs_key(allowlist),
                                            app_config_field_value(config, allowlist));
            if (err != ESP_OK) {
                return err;
            }
        }
    }

    return ESP_OK;
}

esp_err_t app_config_save(const app_config_t *config)
{
    const size_t count = app_config_field_count();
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
        const app_config_field_t *field = app_config_field_at(i);
        items[i].key = app_config_field_nvs_key(field);
        items[i].value = app_config_field_value(config, field);
        rollback[i].key = app_config_field_nvs_key(field);
    }
    /* Keep the previous complete snapshot for a bounded rollback if the single
     * commit fails. A failed rollback is reported, never hidden. If the prior
     * snapshot cannot be read, do not publish anything: a multi-key commit
     * without a rollback source could leave a mixed image after a failure.
     * The HTTP path always loads the snapshot before reaching this function,
     * so this only fails closed in an already-unreadable store. */
    if (app_config_load(previous) != ESP_OK) {
        ESP_LOGE(TAG, "Refusing configuration save: previous snapshot is unreadable");
        free(items);
        free(rollback);
        free(previous);
        return ESP_ERR_INVALID_STATE;
    }
    for (size_t i = 0; i < count; ++i) {
        const app_config_field_t *field = app_config_field_at(i);
        rollback[i].value = app_config_field_value(previous, field);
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
                const app_config_field_t *field = app_config_field_at(i);
                if (strcmp(app_config_field_value(check, field),
                           app_config_field_value(config, field)) != 0) {
                    err = ESP_ERR_INVALID_STATE;
                    break;
                }
            }
        }
        free(check);
    }
    if (err != ESP_OK) {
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
