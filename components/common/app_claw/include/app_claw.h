/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "claw_hw_registry.h"

#ifdef __cplusplus
extern "C" {
#endif

#define APP_CLAW_STR_LEN              320
#define APP_CLAW_SHORT_STR_LEN        32
#define APP_CLAW_MODEL_LEN            64
#define APP_CLAW_TIMEOUT_LEN          16
#define APP_CLAW_PATH_LEN             64
#define APP_CLAW_FILE_PATH_LEN        96

typedef struct claw_core_state *claw_core_handle_t;

typedef struct {
    char llm_api_key[APP_CLAW_STR_LEN];
    char llm_backend_type[APP_CLAW_SHORT_STR_LEN];
    char llm_endpoint_provider[APP_CLAW_SHORT_STR_LEN];
    char llm_model[APP_CLAW_MODEL_LEN];
    char llm_base_url[APP_CLAW_STR_LEN];
    char llm_auth_type[APP_CLAW_SHORT_STR_LEN];
    char llm_timeout_ms[APP_CLAW_TIMEOUT_LEN];
    char llm_max_tokens[APP_CLAW_TIMEOUT_LEN];
    char llm_default_image_max_bytes[APP_CLAW_TIMEOUT_LEN];
    char llm_max_tokens_field[APP_CLAW_SHORT_STR_LEN];
    char llm_reasoning_effort[APP_CLAW_TIMEOUT_LEN];
    char llm_supports_tools[8];
    char llm_supports_vision[8];
    char llm_image_remote_url_only[8];
    char tg_bot_token[APP_CLAW_STR_LEN];
    char tg_admin_user_id[32];
    char tg_send_reasoning[8];
    char tg_language[8];
    char tg_live_progress[8];
    char tg_notifications[8];
    char tg_quick_actions[8];
    char image_quality[16];
    char image_auto_optimize[8];
    char session_retention_days[4];
    char memory_mode[8];
    char auto_compaction[8];
    char context_target_tokens[8];
    char recent_messages[4];
    char summary_budget[8];
    char tg_auto_register[8];
    char search_provider[16];
    char search_brave_key[APP_CLAW_STR_LEN];
    char search_tavily_key[APP_CLAW_STR_LEN];
    char search_http_allowlist[APP_CLAW_STR_LEN];
    char mcp_policy[APP_CLAW_STR_LEN];
    char asr_provider[APP_CLAW_SHORT_STR_LEN];
    char asr_endpoint_provider[APP_CLAW_SHORT_STR_LEN];
    char asr_api_key[APP_CLAW_STR_LEN];
    char asr_workspace_id[APP_CLAW_STR_LEN];
    char asr_language_hint[APP_CLAW_SHORT_STR_LEN];
    char asr_model[APP_CLAW_MODEL_LEN];
    char asr_endpoint[APP_CLAW_STR_LEN];
    char enabled_cap_groups[APP_CLAW_STR_LEN];
    char llm_visible_cap_groups[APP_CLAW_STR_LEN];
    char enabled_lua_modules[APP_CLAW_STR_LEN];
} app_claw_config_t;

typedef esp_err_t (*app_claw_save_config_fn)(const app_claw_config_t *config,
                                             void *user_ctx);
typedef bool (*app_claw_network_ready_fn)(void *user_ctx);

esp_err_t app_claw_set_save_config_callback(app_claw_save_config_fn save_config,
                                            void *user_ctx);
esp_err_t app_claw_set_network_ready_callback(app_claw_network_ready_fn network_ready,
                                              void *user_ctx);
esp_err_t app_claw_start(const app_claw_config_t *config, claw_hw_registry_handle_t registry);
esp_err_t app_claw_update_config(const app_claw_config_t *config);
esp_err_t app_claw_get_config(app_claw_config_t *out_config);
esp_err_t app_claw_apply_config(const app_claw_config_t *config);
claw_core_handle_t app_claw_get_core(void);
esp_err_t app_claw_ui_start(void);
esp_err_t app_claw_set_network_status(bool sta_connected, const char *ap_ssid);

#ifdef __cplusplus
}
#endif
