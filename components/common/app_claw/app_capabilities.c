/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_capabilities.h"

#include "app_lua_modules.h"

#include <ctype.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>

#if CONFIG_APP_CLAW_CAP_AGENT_MGR
#include "cap_agent_mgr.h"
#endif
#if CONFIG_APP_CLAW_CAP_FILES
#include "cap_files.h"
#endif
#if CONFIG_APP_CLAW_CAP_IM_TG
#include "cap_im_tg.h"
#endif
#if CONFIG_APP_CLAW_CAP_IM_LOCAL
#include "cap_im_local.h"
#endif
#if CONFIG_APP_CLAW_CAP_LLM_INSPECT
#include "cap_llm_inspect.h"
#endif
#include "cap_llm_config.h"
#if CONFIG_APP_CLAW_CAP_LUA
#include "cap_app_mgr.h"
#include "cap_lua.h"
#endif
#if CONFIG_APP_CLAW_CAP_MCP_CLIENT
#include "cap_mcp_client.h"
#endif
#if CONFIG_APP_CLAW_CAP_ROUTER_MGR
#include "cap_router_mgr.h"
#endif
#if CONFIG_APP_CLAW_CAP_SCHEDULER
#include "cap_scheduler.h"
#include "claw_automation.h"
#endif
#if CONFIG_APP_CLAW_CAP_SESSION_MGR
#include "cap_session_mgr.h"
#endif
#if CONFIG_APP_CLAW_CAP_SKILL_MGR
#include "cap_skill_mgr.h"
#endif
#if CONFIG_APP_CLAW_CAP_SYSTEM
#include "cap_system.h"
#endif
#if CONFIG_APP_CLAW_CAP_HTTP_REQUEST
#include "cap_http_request.h"
#endif
#if CONFIG_APP_CLAW_CAP_WEB_SEARCH
#include "cap_web_search.h"
#endif
#include "claw_cap.h"
#if CONFIG_APP_CLAW_CAP_MEMORY
#include "claw_memory.h"
#endif
#include "claw_paths.h"
#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "app_capabilities";

#define APP_IM_ATTACHMENT_MAX_BYTES (2 * 1024 * 1024)
#define APP_CAP_EXTERNAL_GROUP_INITIAL_CAPACITY 4

typedef esp_err_t (*app_cap_prepare_fn)(const app_claw_config_t *config,
                                        const app_claw_storage_paths_t *paths);
typedef esp_err_t (*app_cap_register_fn)(const app_claw_config_t *config,
                                         const app_claw_storage_paths_t *paths);

typedef struct {
    const char *group_id;
    const char *display_name;
    const char *label;
    bool llm_visible_by_default;
    app_cap_prepare_fn prepare;
    app_cap_register_fn reg;
} app_capability_group_entry_t;

static app_capability_external_group_t *s_external_groups;
static size_t s_external_group_count;
static size_t s_external_group_capacity;
static app_capability_group_info_t *s_group_infos;
static size_t s_group_info_capacity;

static bool app_cap_groups_config_empty(const char *value)
{
    size_t i;

    if (!value) {
        return true;
    }

    for (i = 0; value[i]; i++) {
        if (!isspace((unsigned char)value[i])) {
            return false;
        }
    }

    return true;
}

static char *app_cap_trim_token(char *token)
{
    char *end;

    if (!token) {
        return NULL;
    }

    while (*token && isspace((unsigned char)*token)) {
        token++;
    }

    end = token + strlen(token);
    while (end > token && isspace((unsigned char)end[-1])) {
        end--;
    }
    *end = '\0';
    return token;
}

static int app_cap_find_group_entry(const app_capability_group_entry_t *entries,
                                    size_t count,
                                    const char *group_id)
{
    size_t i;

    if (!entries || !group_id || !group_id[0]) {
        return -1;
    }

    for (i = 0; i < count; i++) {
        if (entries[i].group_id && strcmp(entries[i].group_id, group_id) == 0) {
            return (int)i;
        }
    }

    return -1;
}

static int app_cap_find_external_group(const char *group_id)
{
    size_t i;

    if (!group_id || !group_id[0]) {
        return -1;
    }

    for (i = 0; i < s_external_group_count; i++) {
        if (s_external_groups[i].group_id &&
                strcmp(s_external_groups[i].group_id, group_id) == 0) {
            return (int)i;
        }
    }

    return -1;
}

static esp_err_t app_cap_reserve_external_groups(size_t required_count)
{
    app_capability_external_group_t *new_groups = NULL;
    size_t new_capacity = s_external_group_capacity;

    if (required_count <= s_external_group_capacity) {
        return ESP_OK;
    }

    if (new_capacity == 0) {
        new_capacity = APP_CAP_EXTERNAL_GROUP_INITIAL_CAPACITY;
    }
    while (new_capacity < required_count) {
        new_capacity *= 2;
    }

    new_groups = realloc(s_external_groups, new_capacity * sizeof(new_groups[0]));
    if (!new_groups) {
        return ESP_ERR_NO_MEM;
    }

    s_external_groups = new_groups;
    s_external_group_capacity = new_capacity;
    return ESP_OK;
}

static esp_err_t app_cap_reserve_group_infos(size_t required_count)
{
    app_capability_group_info_t *new_infos = NULL;

    if (required_count <= s_group_info_capacity) {
        return ESP_OK;
    }

    new_infos = realloc(s_group_infos, required_count * sizeof(new_infos[0]));
    if (!new_infos) {
        return ESP_ERR_NO_MEM;
    }

    s_group_infos = new_infos;
    s_group_info_capacity = required_count;
    return ESP_OK;
}

static esp_err_t app_cap_build_group_map(const char *configured_groups,
                                         const app_capability_group_entry_t *entries,
                                         size_t entry_count,
                                         bool *selected_map,
                                         bool select_all_if_empty,
                                         bool use_llm_defaults_if_empty)
{
    char *groups_copy = NULL;
    char *saveptr = NULL;
    char *token = NULL;
    size_t i;

    if (!entries || !selected_map) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(selected_map, 0, entry_count * sizeof(selected_map[0]));

    if (app_cap_groups_config_empty(configured_groups)) {
        for (i = 0; i < entry_count; i++) {
            selected_map[i] = select_all_if_empty || (use_llm_defaults_if_empty &&
                                                      entries[i].llm_visible_by_default);
        }
        return ESP_OK;
    }

    groups_copy = malloc(strlen(configured_groups) + 1);
    if (!groups_copy) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(groups_copy, configured_groups, strlen(configured_groups) + 1);

    for (token = strtok_r(groups_copy, ",", &saveptr);
            token;
            token = strtok_r(NULL, ",", &saveptr)) {
        char *trimmed = app_cap_trim_token(token);
        int index;

        if (!trimmed || !trimmed[0]) {
            continue;
        }

        if (strcmp(trimmed, "__none__") == 0 || strcmp(trimmed, "none") == 0) {
            continue;
        }

        index = app_cap_find_group_entry(entries, entry_count, trimmed);
        if (index < 0) {
            ESP_LOGW(TAG, "Ignoring unknown or unavailable capability group: %s", trimmed);
            continue;
        }

        selected_map[index] = true;
    }

    free(groups_copy);
    return ESP_OK;
}

static esp_err_t app_cap_register_entry(const app_capability_group_entry_t *entry,
                                        const app_claw_config_t *config,
                                        const app_claw_storage_paths_t *paths)
{
    claw_cap_list_t cap_list;
    claw_cap_group_list_t group_list;
    esp_err_t err;

    if (!entry || !entry->reg) {
        return ESP_ERR_INVALID_ARG;
    }

    err = entry->reg(config, paths);
    cap_list = claw_cap_list();
    group_list = claw_cap_list_groups();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s failed: %s (groups=%u, caps=%u)",
                 entry->label, esp_err_to_name(err),
                 (unsigned)group_list.count,
                 (unsigned)cap_list.count);
        return err;
    }

    ESP_LOGI(TAG, "%s ok (groups=%u, caps=%u)",
             entry->label,
             (unsigned)group_list.count,
             (unsigned)cap_list.count);
    return ESP_OK;
}

static void app_cap_copy_app_to_llm_config(const app_claw_config_t *app_config,
                                           cap_llm_config_t *llm_config)
{
    strlcpy(llm_config->api_key, app_config->llm_api_key, sizeof(llm_config->api_key));
    strlcpy(llm_config->backend_type, app_config->llm_backend_type, sizeof(llm_config->backend_type));
    strlcpy(llm_config->endpoint_provider, app_config->llm_endpoint_provider, sizeof(llm_config->endpoint_provider));
    strlcpy(llm_config->model, app_config->llm_model, sizeof(llm_config->model));
    strlcpy(llm_config->base_url, app_config->llm_base_url, sizeof(llm_config->base_url));
    strlcpy(llm_config->auth_type, app_config->llm_auth_type, sizeof(llm_config->auth_type));
    strlcpy(llm_config->timeout_ms, app_config->llm_timeout_ms, sizeof(llm_config->timeout_ms));
    strlcpy(llm_config->max_tokens, app_config->llm_max_tokens, sizeof(llm_config->max_tokens));
    strlcpy(llm_config->default_image_max_bytes,
            app_config->llm_default_image_max_bytes,
            sizeof(llm_config->default_image_max_bytes));
    strlcpy(llm_config->max_tokens_field,
            app_config->llm_max_tokens_field,
            sizeof(llm_config->max_tokens_field));
    strlcpy(llm_config->reasoning_effort,
            app_config->llm_reasoning_effort,
            sizeof(llm_config->reasoning_effort));
    strlcpy(llm_config->supports_tools, app_config->llm_supports_tools, sizeof(llm_config->supports_tools));
    strlcpy(llm_config->supports_vision, app_config->llm_supports_vision, sizeof(llm_config->supports_vision));
    strlcpy(llm_config->image_remote_url_only,
            app_config->llm_image_remote_url_only,
            sizeof(llm_config->image_remote_url_only));
}

static void app_cap_copy_llm_to_app_config(const cap_llm_config_t *llm_config,
                                           app_claw_config_t *app_config)
{
    strlcpy(app_config->llm_api_key, llm_config->api_key, sizeof(app_config->llm_api_key));
    strlcpy(app_config->llm_backend_type, llm_config->backend_type, sizeof(app_config->llm_backend_type));
    strlcpy(app_config->llm_endpoint_provider, llm_config->endpoint_provider, sizeof(app_config->llm_endpoint_provider));
    strlcpy(app_config->llm_model, llm_config->model, sizeof(app_config->llm_model));
    strlcpy(app_config->llm_base_url, llm_config->base_url, sizeof(app_config->llm_base_url));
    strlcpy(app_config->llm_auth_type, llm_config->auth_type, sizeof(app_config->llm_auth_type));
    strlcpy(app_config->llm_timeout_ms, llm_config->timeout_ms, sizeof(app_config->llm_timeout_ms));
    strlcpy(app_config->llm_max_tokens, llm_config->max_tokens, sizeof(app_config->llm_max_tokens));
    strlcpy(app_config->llm_default_image_max_bytes,
            llm_config->default_image_max_bytes,
            sizeof(app_config->llm_default_image_max_bytes));
    strlcpy(app_config->llm_max_tokens_field,
            llm_config->max_tokens_field,
            sizeof(app_config->llm_max_tokens_field));
    strlcpy(app_config->llm_reasoning_effort,
            llm_config->reasoning_effort,
            sizeof(app_config->llm_reasoning_effort));
    strlcpy(app_config->llm_supports_tools, llm_config->supports_tools, sizeof(app_config->llm_supports_tools));
    strlcpy(app_config->llm_supports_vision, llm_config->supports_vision, sizeof(app_config->llm_supports_vision));
    strlcpy(app_config->llm_image_remote_url_only,
            llm_config->image_remote_url_only,
            sizeof(app_config->llm_image_remote_url_only));
}

static esp_err_t app_cap_llm_config_get(cap_llm_config_t *out_config, void *user_ctx)
{
    app_claw_config_t *app_config = NULL;
    esp_err_t err;

    (void)user_ctx;
    if (!out_config) {
        return ESP_ERR_INVALID_ARG;
    }

    app_config = calloc(1, sizeof(*app_config));
    if (!app_config) {
        return ESP_ERR_NO_MEM;
    }

    err = app_claw_get_config(app_config);
    if (err != ESP_OK) {
        free(app_config);
        return err;
    }

    app_cap_copy_app_to_llm_config(app_config, out_config);
    free(app_config);
    return ESP_OK;
}

static esp_err_t app_cap_llm_config_apply(const cap_llm_config_t *config, void *user_ctx)
{
    app_claw_config_t *app_config = NULL;
    esp_err_t err;

    (void)user_ctx;
    if (!config) {
        return ESP_ERR_INVALID_ARG;
    }

    app_config = calloc(1, sizeof(*app_config));
    if (!app_config) {
        return ESP_ERR_NO_MEM;
    }

    err = app_claw_get_config(app_config);
    if (err != ESP_OK) {
        free(app_config);
        return err;
    }

    app_cap_copy_llm_to_app_config(config, app_config);
    err = app_claw_apply_config(app_config);
    free(app_config);
    return err;
}

static esp_err_t app_cap_register_llm_config_command(void)
{
    ESP_RETURN_ON_ERROR(cap_llm_config_set_provider(&(cap_llm_config_provider_t) {
                            .get_config = app_cap_llm_config_get,
                            .apply_config = app_cap_llm_config_apply,
                        }),
                        TAG,
                        "Failed to set LLM config provider");

    return cap_llm_config_register_group();
}

#if CONFIG_APP_CLAW_CAP_FILES
static esp_err_t app_cap_register_files(const app_claw_config_t *config,
                                        const app_claw_storage_paths_t *paths)
{
    (void)config;
    (void)paths;
    return cap_files_register_group();
}
#endif

#if CONFIG_APP_CLAW_CAP_IM_TG
static esp_err_t app_cap_prepare_im_tg(const app_claw_config_t *config,
                                       const app_claw_storage_paths_t *paths)
{
    (void)config;
    (void)paths;
    return ESP_OK;
}

static cap_im_tg_image_quality_t app_cap_image_quality(const char *value)
{
    if (value && strcmp(value, "fast") == 0) return CAP_IM_TG_IMAGE_FAST;
    if (value && strcmp(value, "high") == 0) return CAP_IM_TG_IMAGE_HIGH;
    return CAP_IM_TG_IMAGE_BALANCED;
}

static size_t app_cap_image_max_bytes(const char *value)
{
    unsigned long parsed = value ? strtoul(value, NULL, 10) : 0;
    if (parsed == 0 || parsed > 512UL * 1024UL) return 512UL * 1024UL;
    return (size_t)parsed;
}

static bool app_cap_bool_is_true(const char *value)
{
    return value && (strcmp(value, "true") == 0 || strcmp(value, "1") == 0 ||
                     strcmp(value, "TRUE") == 0);
}

static cap_im_tg_language_t app_cap_tg_language(const char *value)
{
    if (value && strcmp(value, "ru") == 0) {
        return CAP_IM_TG_LANGUAGE_RU;
    }
    if (value && strcmp(value, "en") == 0) {
        return CAP_IM_TG_LANGUAGE_EN;
    }
    return CAP_IM_TG_LANGUAGE_AUTO;
}

static const char *app_cap_tg_language_name(cap_im_tg_language_t language)
{
    switch (language) {
    case CAP_IM_TG_LANGUAGE_RU:
        return "ru";
    case CAP_IM_TG_LANGUAGE_EN:
        return "en";
    default:
        return "auto";
    }
}

/* Settings changed from Telegram are written back through the application
 * config so NVS stays the single source of truth. */
static esp_err_t app_cap_tg_persist_ui(const cap_im_tg_ui_config_t *ui, void *user_ctx)
{
    app_claw_config_t *config = NULL;
    esp_err_t err;

    (void)user_ctx;
    if (!ui) {
        return ESP_ERR_INVALID_ARG;
    }
    config = calloc(1, sizeof(*config));
    if (!config) {
        return ESP_ERR_NO_MEM;
    }
    err = app_claw_get_config(config);
    if (err == ESP_OK) {
        strlcpy(config->tg_language, app_cap_tg_language_name(ui->language),
                sizeof(config->tg_language));
        strlcpy(config->tg_live_progress, ui->live_progress ? "true" : "false",
                sizeof(config->tg_live_progress));
        strlcpy(config->tg_notifications, ui->notifications ? "true" : "false",
                sizeof(config->tg_notifications));
        strlcpy(config->tg_quick_actions, ui->quick_actions ? "true" : "false",
                sizeof(config->tg_quick_actions));
        strlcpy(config->tg_auto_register, ui->auto_register_commands ? "true" : "false",
                sizeof(config->tg_auto_register));
        err = app_claw_apply_config(config);
    }
    free(config);
    return err;
}

static esp_err_t app_cap_register_im_tg(const app_claw_config_t *config,
                                        const app_claw_storage_paths_t *paths)
{
    ESP_RETURN_ON_ERROR(cap_im_tg_register_group(),
                        TAG, "Failed to register Telegram group");

    ESP_RETURN_ON_ERROR(cap_im_tg_set_ui_config(&(cap_im_tg_ui_config_t) {
                            .language = app_cap_tg_language(config->tg_language),
                            .live_progress = app_cap_bool_is_true(config->tg_live_progress),
                            .notifications = app_cap_bool_is_true(config->tg_notifications),
                            .quick_actions = app_cap_bool_is_true(config->tg_quick_actions),
                            .image_quality = app_cap_image_quality(config->image_quality),
                            .image_max_bytes = app_cap_image_max_bytes(config->llm_default_image_max_bytes),
                            .image_auto_optimize = config->image_auto_optimize[0] == '\0' ||
                                                  app_cap_bool_is_true(config->image_auto_optimize),
                            .session_retention_days = (uint32_t)strtoul(config->session_retention_days,
                                                                       NULL, 10),
                            .auto_register_commands = config->tg_auto_register[0] == '\0' ||
                                                      app_cap_bool_is_true(config->tg_auto_register),
                        }),
                        TAG, "Failed to set Telegram UI config");
    ESP_RETURN_ON_ERROR(cap_im_tg_set_ui_persist_hook(app_cap_tg_persist_ui, NULL),
                        TAG, "Failed to set Telegram UI persist hook");

    ESP_RETURN_ON_ERROR(cap_im_tg_set_attachment_config(&(cap_im_tg_attachment_config_t) {
                            .storage_root_dir = paths->im_attachment_root,
                            .max_inbound_file_bytes = APP_IM_ATTACHMENT_MAX_BYTES,
                            .enable_inbound_attachments = true,
                        }),
                        TAG, "Failed to set Telegram attachment config");

    if (config->tg_bot_token[0] && config->tg_admin_user_id[0]) {
        esp_err_t err = cap_im_tg_set_admin_user_id(config->tg_admin_user_id);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Telegram disabled: admin User ID must be a positive numeric ID");
            return ESP_OK;
        }
        ESP_RETURN_ON_ERROR(cap_im_tg_set_token(config->tg_bot_token),
                            TAG, "Failed to set Telegram bot token");
    } else if (config->tg_bot_token[0]) {
        ESP_LOGW(TAG, "Telegram disabled: configure the admin User ID to enable it");
    }

    return ESP_OK;
}
#endif

#if CONFIG_APP_CLAW_CAP_IM_LOCAL
static esp_err_t app_cap_prepare_im_local(const app_claw_config_t *config,
                                          const app_claw_storage_paths_t *paths)
{
    (void)config;
    (void)paths;
    return cap_im_local_set_config(&(cap_im_local_config_t) {
        .default_sender_id = "web_user",
        .log_outbound_messages = true,
    });
}

static esp_err_t app_cap_register_im_local(const app_claw_config_t *config,
                                           const app_claw_storage_paths_t *paths)
{
    (void)config;
    (void)paths;
    return cap_im_local_register_group();
}
#endif

#if CONFIG_APP_CLAW_CAP_SCHEDULER
static esp_err_t app_cap_register_scheduler(const app_claw_config_t *config,
                                            const app_claw_storage_paths_t *paths)
{
    (void)config;
    (void)paths;
    ESP_RETURN_ON_ERROR(cap_scheduler_register_group(), TAG, "scheduler group");
    return claw_automation_register_group();
}
#endif

#if CONFIG_APP_CLAW_CAP_LUA
static esp_err_t app_cap_prepare_lua(const app_claw_config_t *config,
                                     const app_claw_storage_paths_t *paths)
{
    /* Builtin Lua libraries are baked into the read-only system partition by
     * sync_lua_module_resources.py, so require() must search there — not under
     * paths->lua_root_dir (the writable data root). */
    const char *system_root = claw_paths_get(CLAW_PATH_SYSTEM);
    char path_temp[96];

    ESP_RETURN_ON_FALSE(system_root, ESP_ERR_INVALID_STATE, TAG, "CLAW_PATH_SYSTEM not configured");
    snprintf(path_temp, sizeof(path_temp), "%s/scripts/builtin", system_root);
    cap_lua_add_package_path_dir(path_temp);
    snprintf(path_temp, sizeof(path_temp), "%s/scripts/builtin/lib", system_root);
    cap_lua_add_package_path_dir(path_temp);

    /* This firmware-baked downloader is the only bundled script the Agent is
     * instructed to launch that needs an effectful capability (http_request).
     * Mark it explicitly; administrative scripts such as the legacy scheduler
     * helper stay delegated and read-only. */
    ESP_RETURN_ON_ERROR(cap_lua_register_trusted_script(
                            "/skills/skills_lab_downloader/scripts/download_package.lua"),
                        TAG,
                        "Failed to register trusted Lua script");

    return app_lua_modules_register(config, paths->fatfs_base_path);
}

static esp_err_t app_cap_register_lua(const app_claw_config_t *config,
                                      const app_claw_storage_paths_t *paths)
{
    (void)config;
    (void)paths;
    ESP_RETURN_ON_ERROR(cap_lua_register_group(), TAG, "Failed to register Lua group");
    return cap_app_mgr_register_group();
}
#endif

bool app_capabilities_mcp_policy_valid(const char *policy)
{
#if CONFIG_APP_CLAW_CAP_MCP_CLIENT
    return cap_mcp_policy_valid(policy);
#else
    return policy && !policy[0];
#endif
}

#if CONFIG_APP_CLAW_CAP_MCP_CLIENT
static esp_err_t app_cap_register_mcp_client(const app_claw_config_t *config,
                                             const app_claw_storage_paths_t *paths)
{
    (void)paths;
    /* Invalid stored policy fails closed without blocking the rest of boot. */
    const char *policy = config->mcp_policy;
    if (!cap_mcp_policy_valid(policy)) {
        ESP_LOGW(TAG, "Invalid stored MCP policy; remote calls disabled");
        policy = "";
    }
    ESP_RETURN_ON_ERROR(cap_mcp_client_set_policy(policy), TAG, "Failed to configure MCP access");
    return cap_mcp_client_register_group();
}
#endif

#if CONFIG_APP_CLAW_CAP_SKILL_MGR
static esp_err_t app_cap_register_skill_mgr(const app_claw_config_t *config,
                                            const app_claw_storage_paths_t *paths)
{
    (void)config;
    (void)paths;
    return cap_skill_mgr_register_group();
}
#endif

#if CONFIG_APP_CLAW_CAP_SYSTEM
static esp_err_t app_cap_register_system(const app_claw_config_t *config,
                                         const app_claw_storage_paths_t *paths)
{
    (void)config;
    (void)paths;
    return cap_system_register_group();
}
#endif

#if CONFIG_APP_CLAW_CAP_MEMORY && CONFIG_APP_CLAW_MEMORY_MODE_FULL
static esp_err_t app_cap_register_memory(const app_claw_config_t *config,
                                         const app_claw_storage_paths_t *paths)
{
    (void)config;
    (void)paths;
    return claw_memory_register_group();
}
#endif

#if CONFIG_APP_CLAW_CAP_LLM_INSPECT
static esp_err_t app_cap_register_llm_inspect(const app_claw_config_t *config,
                                              const app_claw_storage_paths_t *paths)
{
    (void)config;
    (void)paths;
    return cap_llm_inspect_register_group();
}
#endif

#if CONFIG_APP_CLAW_CAP_HTTP_REQUEST
static esp_err_t app_cap_prepare_http_request(const app_claw_config_t *config,
                                              const app_claw_storage_paths_t *paths)
{
    (void)paths;

    ESP_RETURN_ON_ERROR(cap_http_request_set_allowlist(config->search_http_allowlist),
                        TAG, "Failed to set HTTP allowlist");
    return ESP_OK;
}

static esp_err_t app_cap_register_http_request(const app_claw_config_t *config,
                                               const app_claw_storage_paths_t *paths)
{
    (void)config;
    (void)paths;
    return cap_http_request_register_group();
}
#endif

#if CONFIG_APP_CLAW_CAP_WEB_SEARCH
static esp_err_t app_cap_prepare_web_search(const app_claw_config_t *config,
                                            const app_claw_storage_paths_t *paths)
{
    (void)paths;

    ESP_RETURN_ON_ERROR(cap_web_search_set_provider(config->search_provider), TAG, "Invalid search provider");
    ESP_RETURN_ON_ERROR(cap_web_search_set_brave_key(config->search_brave_key), TAG, "Failed to set Brave search key");
    ESP_RETURN_ON_ERROR(cap_web_search_set_tavily_key(config->search_tavily_key), TAG, "Failed to set Tavily search key");

    return ESP_OK;
}

static esp_err_t app_cap_register_web_search(const app_claw_config_t *config,
                                             const app_claw_storage_paths_t *paths)
{
    (void)config;
    (void)paths;
    return cap_web_search_register_group();
}
#endif

#if CONFIG_APP_CLAW_CAP_ROUTER_MGR
static esp_err_t app_cap_register_router_mgr(const app_claw_config_t *config,
                                             const app_claw_storage_paths_t *paths)
{
    (void)config;
    (void)paths;
    return cap_router_mgr_register_group();
}
#endif

#if CONFIG_APP_CLAW_CAP_SESSION_MGR
static esp_err_t app_cap_register_session_mgr(const app_claw_config_t *config,
                                              const app_claw_storage_paths_t *paths)
{
    (void)config;
    (void)paths;
    return cap_session_mgr_register_group();
}
#endif

#if CONFIG_APP_CLAW_CAP_AGENT_MGR
static esp_err_t app_cap_register_agent_mgr(const app_claw_config_t *config,
                                            const app_claw_storage_paths_t *paths)
{
    (void)config;
    (void)paths;
    return cap_agent_mgr_register_group();
}
#endif

static const app_capability_group_entry_t s_capability_group_entries[] = {
#if CONFIG_APP_CLAW_CAP_AGENT_MGR
    { "cap_agent_mgr", "Agent Manager", "Register agent manager cap", true, NULL, app_cap_register_agent_mgr },
#endif
#if CONFIG_APP_CLAW_CAP_IM_TG
    { "cap_im_tg", "Telegram", "Register Telegram cap", false, app_cap_prepare_im_tg, app_cap_register_im_tg },
#endif
#if CONFIG_APP_CLAW_CAP_IM_LOCAL
    { "cap_im_local", "Local IM", "Register local / Web IM cap", false, app_cap_prepare_im_local, app_cap_register_im_local },
#endif
#if CONFIG_APP_CLAW_CAP_FILES
    { "cap_files", "Files", "Register files cap", true, NULL, app_cap_register_files },
#endif
#if CONFIG_APP_CLAW_CAP_SCHEDULER
    { "cap_scheduler", "Scheduler", "Register scheduler cap", true, NULL, app_cap_register_scheduler },
#endif
#if CONFIG_APP_CLAW_CAP_LUA
    { "cap_lua", "Lua", "Register Lua cap", true, app_cap_prepare_lua, app_cap_register_lua },
#endif
#if CONFIG_APP_CLAW_CAP_MCP_CLIENT
    { "cap_mcp_client", "MCP Client", "Register MCP client cap", false, NULL, app_cap_register_mcp_client },
#endif
#if CONFIG_APP_CLAW_CAP_SKILL_MGR
    { "cap_skill", "Skills", "Register skill capabilities", true, NULL, app_cap_register_skill_mgr },
#endif
#if CONFIG_APP_CLAW_CAP_SYSTEM
    { "cap_system", "System", "Register system cap", true, NULL, app_cap_register_system },
#endif
#if CONFIG_APP_CLAW_CAP_MEMORY && CONFIG_APP_CLAW_MEMORY_MODE_FULL
    { "claw_memory", "Memory", "Register claw_memory group", true, NULL, app_cap_register_memory },
#endif
#if CONFIG_APP_CLAW_CAP_LLM_INSPECT
    { "cap_llm_inspect", "LLM Inspect", "Register LLM inspect cap", true, NULL, app_cap_register_llm_inspect },
#endif
#if CONFIG_APP_CLAW_CAP_HTTP_REQUEST
    { "cap_http_request", "HTTP Request", "Register HTTP request cap", true, app_cap_prepare_http_request, app_cap_register_http_request },
#endif
#if CONFIG_APP_CLAW_CAP_WEB_SEARCH
    { "cap_web_search", "Web Search", "Register web search cap", true, app_cap_prepare_web_search, app_cap_register_web_search },
#endif
#if CONFIG_APP_CLAW_CAP_ROUTER_MGR
    { "cap_router_mgr", "Router Manager", "Register router manager cap", true, NULL, app_cap_register_router_mgr },
#endif
#if CONFIG_APP_CLAW_CAP_SESSION_MGR
    { "cap_session_mgr", "Session Manager", "Register session manager cap", false, NULL, app_cap_register_session_mgr },
#endif
};

static const app_capability_group_info_t s_capability_group_infos[] = {
#if CONFIG_APP_CLAW_CAP_AGENT_MGR
    { "cap_agent_mgr", "Agent Manager", true },
#endif
#if CONFIG_APP_CLAW_CAP_IM_TG
    { "cap_im_tg", "Telegram", false },
#endif
#if CONFIG_APP_CLAW_CAP_IM_LOCAL
    { "cap_im_local", "Local IM", false },
#endif
#if CONFIG_APP_CLAW_CAP_FILES
    { "cap_files", "Files", true },
#endif
#if CONFIG_APP_CLAW_CAP_SCHEDULER
    { "cap_scheduler", "Scheduler", false },
#endif
#if CONFIG_APP_CLAW_CAP_LUA
    { "cap_lua", "Lua", true },
#endif
#if CONFIG_APP_CLAW_CAP_MCP_CLIENT
    { "cap_mcp_client", "MCP Client", false },
#endif
#if CONFIG_APP_CLAW_CAP_SKILL_MGR
    { "cap_skill", "Skills", true },
#endif
#if CONFIG_APP_CLAW_CAP_SYSTEM
    { "cap_system", "System", true },
#endif
#if CONFIG_APP_CLAW_CAP_MEMORY && CONFIG_APP_CLAW_MEMORY_MODE_FULL
    { "claw_memory", "Memory", true },
#endif
#if CONFIG_APP_CLAW_CAP_LLM_INSPECT
    { "cap_llm_inspect", "LLM Inspect", false },
#endif
#if CONFIG_APP_CLAW_CAP_HTTP_REQUEST
    { "cap_http_request", "HTTP Request", false },
#endif
#if CONFIG_APP_CLAW_CAP_WEB_SEARCH
    { "cap_web_search", "Web Search", false },
#endif
#if CONFIG_APP_CLAW_CAP_ROUTER_MGR
    { "cap_router_mgr", "Router Manager", false },
#endif
#if CONFIG_APP_CLAW_CAP_SESSION_MGR
    { "cap_session_mgr", "Session Manager", false },
#endif
};

esp_err_t app_capabilities_register_external_group(const app_capability_external_group_t *group)
{
    app_capability_external_group_t *slot = NULL;

    if (!group || !group->group_id || !group->group_id[0] || !group->reg) {
        return ESP_ERR_INVALID_ARG;
    }
    if (app_cap_find_group_entry(s_capability_group_entries,
                                 sizeof(s_capability_group_entries) / sizeof(s_capability_group_entries[0]),
                                 group->group_id) >= 0 ||
            app_cap_find_external_group(group->group_id) >= 0) {
        ESP_LOGW(TAG, "Capability group already registered: %s", group->group_id);
        return ESP_ERR_INVALID_STATE;
    }
    ESP_RETURN_ON_ERROR(app_cap_reserve_external_groups(s_external_group_count + 1),
                        TAG, "Failed to grow external capability registry");

    slot = &s_external_groups[s_external_group_count++];
    *slot = *group;
    if (!slot->display_name) {
        slot->display_name = slot->group_id;
    }
    return ESP_OK;
}

esp_err_t app_capabilities_init(const app_claw_config_t *config,
                                const app_claw_storage_paths_t *paths)
{
    const size_t builtin_entry_count = sizeof(s_capability_group_entries) / sizeof(s_capability_group_entries[0]);
    const size_t entry_count = builtin_entry_count + s_external_group_count;
    app_capability_group_entry_t *entries = NULL;
    bool *enabled_map = NULL;
    bool *llm_visible_map = NULL;
    const char **llm_visible_groups = NULL;
    size_t llm_visible_group_count = 0;
    size_t i;
    esp_err_t ret = ESP_OK;

    if (!config || !paths) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_RETURN_ON_ERROR(claw_cap_init(), TAG, "Failed to init claw_cap");
    ESP_GOTO_ON_ERROR(app_cap_register_llm_config_command(),
                      cleanup, TAG, "Failed to register LLM config command");

    entries = calloc(entry_count > 0 ? entry_count : 1, sizeof(entries[0]));
    enabled_map = calloc(entry_count > 0 ? entry_count : 1, sizeof(enabled_map[0]));
    llm_visible_map = calloc(entry_count > 0 ? entry_count : 1, sizeof(llm_visible_map[0]));
    llm_visible_groups = calloc(entry_count > 0 ? entry_count : 1, sizeof(llm_visible_groups[0]));
    if (!entries || !enabled_map || !llm_visible_map || !llm_visible_groups) {
        ret = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    memcpy(entries, s_capability_group_entries, builtin_entry_count * sizeof(entries[0]));
    for (i = 0; i < s_external_group_count; i++) {
        entries[builtin_entry_count + i] = (app_capability_group_entry_t) {
            .group_id = s_external_groups[i].group_id,
            .display_name = s_external_groups[i].display_name,
            .label = s_external_groups[i].display_name,
            .llm_visible_by_default = s_external_groups[i].llm_visible_by_default,
            .prepare = s_external_groups[i].prepare,
            .reg = s_external_groups[i].reg,
        };
    }

    ESP_GOTO_ON_ERROR(app_cap_build_group_map(config->enabled_cap_groups,
                                              entries,
                                              entry_count,
                                              enabled_map,
                                              true,
                                              false),
                      cleanup, TAG, "Failed to parse capability whitelist");
    ESP_GOTO_ON_ERROR(app_cap_build_group_map(config->llm_visible_cap_groups,
                                              entries,
                                              entry_count,
                                              llm_visible_map,
                                              false,
                                              true),
                      cleanup, TAG, "Failed to parse LLM-visible capability groups");

    for (i = 0; i < entry_count; i++) {
        const app_capability_group_entry_t *entry = &entries[i];

        if (!enabled_map[i]) {
            ESP_LOGI(TAG, "Skipping capability group at init: %s", entry->group_id);
            continue;
        }

        if (entry->prepare) {
            ESP_GOTO_ON_ERROR(entry->prepare(config, paths),
                              cleanup, TAG, "Failed to prepare %s", entry->group_id);
        }

        ESP_GOTO_ON_ERROR(app_cap_register_entry(entry, config, paths),
                          cleanup, TAG, "Failed to register %s", entry->group_id);

        if (llm_visible_map[i]) {
            llm_visible_groups[llm_visible_group_count++] = entry->group_id;
        }
    }

    ret = claw_cap_set_llm_visible_groups(llm_visible_groups, llm_visible_group_count);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set LLM-visible capability groups: %s", esp_err_to_name(ret));
        goto cleanup;
    }

    ret = claw_cap_start_all();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start capabilities: %s", esp_err_to_name(ret));
        goto cleanup;
    }

cleanup:
    free(entries);
    free(enabled_map);
    free(llm_visible_map);
    free(llm_visible_groups);
    return ret;
}

esp_err_t app_capabilities_get_compiled_groups(const app_capability_group_info_t **groups,
                                               size_t *count)
{
    const size_t builtin_count = sizeof(s_capability_group_infos) / sizeof(s_capability_group_infos[0]);
    const size_t total_count = builtin_count + s_external_group_count;
    size_t i;

    if (!groups || !count) {
        return ESP_ERR_INVALID_ARG;
    }

    if (s_external_group_count == 0) {
        *groups = s_capability_group_infos;
        *count = builtin_count;
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(app_cap_reserve_group_infos(total_count > 0 ? total_count : 1),
                        TAG, "Failed to grow capability group info cache");

    memcpy(s_group_infos, s_capability_group_infos, builtin_count * sizeof(s_group_infos[0]));
    for (i = 0; i < s_external_group_count; i++) {
        s_group_infos[builtin_count + i] = (app_capability_group_info_t) {
            .group_id = s_external_groups[i].group_id,
            .display_name = s_external_groups[i].display_name,
            .llm_visible_by_default = s_external_groups[i].llm_visible_by_default,
        };
    }

    *groups = s_group_infos;
    *count = total_count;
    return ESP_OK;
}
