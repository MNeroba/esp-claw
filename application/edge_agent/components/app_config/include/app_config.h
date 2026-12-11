/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "app_claw.h"
#include "app_indicator.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define APP_CONFIG_STR_LEN        320
#define APP_CONFIG_TIMEZONE_LEN   32

#define APP_WIFI_SSID             CONFIG_APP_WIFI_SSID
#define APP_WIFI_PASSWORD         CONFIG_APP_WIFI_PASSWORD
#define APP_SEARCH_HTTP_ALLOWLIST CONFIG_APP_SEARCH_HTTP_ALLOWLIST

typedef struct {
    char wifi_ssid[APP_CONFIG_STR_LEN];
    char wifi_password[APP_CONFIG_STR_LEN];
    char ap_ssid[APP_CONFIG_STR_LEN];
    char ap_password[APP_CONFIG_STR_LEN];
    char ap_behavior[16];
    char llm_api_key[APP_CONFIG_STR_LEN];
    char llm_backend_type[32];
    char llm_endpoint_provider[32];
    char llm_model[64];
    char llm_base_url[APP_CONFIG_STR_LEN];
    char llm_auth_type[32];
    char llm_timeout_ms[16];
    char llm_max_tokens[16];
    char llm_default_image_max_bytes[16];
    char llm_max_tokens_field[32];
    char llm_reasoning_effort[16];
    char llm_supports_tools[8];
    char llm_supports_vision[8];
    char llm_image_remote_url_only[8];
    char tg_bot_token[APP_CONFIG_STR_LEN];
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
    char search_brave_key[APP_CONFIG_STR_LEN];
    char search_tavily_key[APP_CONFIG_STR_LEN];
    char search_http_allowlist[APP_CONFIG_STR_LEN];
    char mcp_policy[APP_CONFIG_STR_LEN];
    char enabled_cap_groups[APP_CONFIG_STR_LEN];
    char llm_visible_cap_groups[APP_CONFIG_STR_LEN];
    char enabled_lua_modules[APP_CONFIG_STR_LEN];
    char time_timezone[APP_CONFIG_TIMEZONE_LEN];
    char led_indicator[APP_INDICATOR_CONFIG_LEN];
    /* False when the optional indicator key could not be read. The text above
     * is then the safe Off default, not an applied user setting: callers must
     * not treat it as a valid snapshot for a live driver. */
    bool led_indicator_available;
} app_config_t;

/*
 * Single field catalogue and validation contract for every NVS-backed
 * setting. The table drives defaults, load/save, the HTTP config API and the
 * runtime save paths; add a setting there once. The descriptor is opaque so
 * the in-RAM layout stays private.
 */
typedef struct app_config_field app_config_field_t;

/* First failing field and a static, secret-free reason. Both are borrowed
 * from static storage. `field` is NULL for a whole-snapshot failure. */
typedef struct {
    const char *field;
    const char *message;
} app_config_validation_error_t;

esp_err_t app_config_init(void);
void app_config_load_defaults(app_config_t *config);
esp_err_t app_config_load(app_config_t *config);
/* Persistence primitive. Callers that accept external input must run
 * app_config_validate() first; the runtime save paths do.
 *
 * All 45 keys are written under one NVS commit and read back. On any failure
 * the complete previous snapshot is restored; if that snapshot cannot be read
 * the save fails closed with ESP_ERR_INVALID_STATE before writing anything,
 * rather than publishing without a rollback source. */
esp_err_t app_config_save(const app_config_t *config);
esp_err_t app_config_validate_wifi(const app_config_t *config, const char **message);
void app_config_to_claw(const app_config_t *config, app_claw_config_t *out);
const char *app_config_get_timezone(const app_config_t *config);

/*
 * ── Runtime-registry existence probes ────────────────────────────────
 *
 * llm_backend_type and llm_endpoint_provider name entries in the LLM
 * backend and endpoint-provider registries. Their syntax is always
 * validated by the field table. The composition root installs these live
 * probes once those registries are available; field and snapshot
 * validation then also reject a non-empty ID that the registry does not
 * currently contain.
 *
 * Probes are called on every validation, so a registration performed
 * after boot is accepted by the next save without reloading configuration.
 * app_config_load() never calls validation, so a stored ID whose
 * registration has not run yet still loads; the next save fails closed
 * until that registration exists (or the caller retries after it).
 *
 * While no probe is installed (or after clearing it with NULL), validation
 * keeps the historical syntax-only contract used by boot-time loading and
 * hosts that do not link the LLM runtime. Install both probes from the
 * composition root before the HTTP configuration API can save, and do not
 * replace them while a validation call is in flight.
 */
typedef struct {
    /** True when the backend ID currently exists in the LLM backend registry. */
    bool (*backend_registered)(const char *backend_type);
    /** True when the provider ID currently exists in the endpoint registry. */
    bool (*endpoint_provider_registered)(const char *provider_id);
} app_config_llm_registry_probes_t;

/* Install a copy of the probes, or clear them when probes is NULL. */
void app_config_set_llm_registry_probes(const app_config_llm_registry_probes_t *probes);

/* ── Field catalogue ─────────────────────────────────────────────────── */

size_t app_config_field_count(void);
const app_config_field_t *app_config_field_at(size_t index);
const app_config_field_t *app_config_field_find_by_name(const char *name);
const app_config_field_t *app_config_field_find_by_nvs_key(const char *nvs_key);
const char *app_config_field_name(const app_config_field_t *field);
const char *app_config_field_group(const app_config_field_t *field);
const char *app_config_field_nvs_key(const app_config_field_t *field);
const char *app_config_field_default(const app_config_field_t *field);
size_t app_config_field_size(const app_config_field_t *field);
bool app_config_field_is_optional(const app_config_field_t *field);
const char *app_config_field_value(const app_config_t *config,
                                   const app_config_field_t *field);
/* Low-level access for the loader and tests. User-submitted values must go
 * through app_config_field_set() or app_config_validate(). */
char *app_config_field_value_mut(app_config_t *config,
                                 const app_config_field_t *field);
bool app_config_field_available(const app_config_t *config,
                                const app_config_field_t *field);
void app_config_field_set_available(app_config_t *config,
                                    const app_config_field_t *field,
                                    bool available);

/* Validate one submitted value against the field's type, byte-length,
 * domain and UTF-8 contract. Does not copy or modify anything. */
esp_err_t app_config_field_validate(const app_config_field_t *field,
                                    const char *value,
                                    app_config_validation_error_t *error);
/* Validated copy. Rejects values that would not fit the fixed buffer, so a
 * UTF-8 character is never truncated at a buffer boundary. */
esp_err_t app_config_field_set(app_config_t *config,
                               const app_config_field_t *field,
                               const char *value);
/* Validate the complete snapshot; used by every runtime save path. The
 * optional indicator falls back to its documented default when unreadable,
 * so an absent optional key does not block validation. */
esp_err_t app_config_validate(const app_config_t *config,
                              app_config_validation_error_t *error);

#ifdef __cplusplus
}
#endif
