/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_claw.h"
#include "app_claw_hw_bridge.h"
#include "app_fs.h"
#include "claw_version.h"
#include "claw_paths.h"
#include "edge_agent_version.h"
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdio.h>
#include "wifi_manager.h"
#include "time.h"
#include "nvs_flash.h"
#include "http_server.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_check.h"
#include "esp_system.h"
#include "esp_mac.h"
#include "esp_board_manager_includes.h"
#include "captive_dns.h"
#include "cmd_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_config.h"
#include "app_status_indicator.h"
#include "claw_endpoint.h"
#include "claw_llm_registry.h"

#define APP_ENABLE_MEM_LOG        (0)

static const char *TAG = "app";

/* Configuration saves validate the two LLM registry IDs. The probes are live
 * registry lookups, so a custom backend/provider registered after boot is
 * accepted by the next save; app_config_load() itself stays unvalidated so a
 * stored custom ID never blocks boot. */
static const app_config_llm_registry_probes_t s_llm_registry_probes = {
    .backend_registered = claw_llm_backend_registry_contains,
    .endpoint_provider_registered = claw_endpoint_provider_registry_contains,
};

static claw_hw_registry_handle_t s_hw_registry;
static app_config_t *s_config;
static app_claw_config_t *s_claw_config;

static esp_err_t app_allocate_runtime_state(void)
{
    if (!s_config) {
        s_config = calloc(1, sizeof(*s_config));
    }
    if (!s_claw_config) {
        s_claw_config = calloc(1, sizeof(*s_claw_config));
    }

    ESP_RETURN_ON_FALSE(s_config && s_claw_config, ESP_ERR_NO_MEM, TAG,
                        "Failed to allocate runtime state");

    return ESP_OK;
}

static void app_free_runtime_state(void)
{
    free(s_claw_config);
    s_claw_config = NULL;

    free(s_config);
    s_config = NULL;
}

static void log_wifi_startup_config(const app_config_t *config)
{
    ESP_LOGI(TAG,
             "Wi-Fi startup STA: ssid=%s pwd_len=%u",
             config->wifi_ssid[0] ? config->wifi_ssid : "(empty)",
             (unsigned)strlen(config->wifi_password));

    ESP_LOGI(TAG,
             "Wi-Fi startup AP: ssid=%s pwd_len=%u behavior=%s",
             config->ap_ssid[0] ? config->ap_ssid : "(auto:mac-suffix)",
             (unsigned)strlen(config->ap_password),
             config->ap_behavior[0] ? config->ap_behavior : "keep");
}

static void on_wifi_state_changed(bool connected, void *user_ctx)
{
    (void)user_ctx;

    wifi_manager_status_t status = {0};
    wifi_manager_get_status(&status);
    const char *ap_ssid = status.ap_active ? status.ap_ssid : NULL;

    ESP_LOGI(TAG, "Wi-Fi state: sta_connected=%d ap_active=%d mode=%s ap_ssid=%s",
             connected,
             status.ap_active,
             status.mode ? status.mode : "off",
             ap_ssid ? ap_ssid : "(none)");

    esp_err_t err = app_claw_set_network_status(connected, ap_ssid);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to update network UI: %s", esp_err_to_name(err));
    }
}

static esp_err_t main_load_config(app_config_t *config)
{
    return app_config_load(config);
}

static void main_update_indicator(const char *settings, app_indicator_phase_t phase,
                                  uint64_t now_ms, app_indicator_status_t *out)
{
    app_status_indicator_update(s_hw_registry, settings, phase, now_ms, out);
}

static esp_err_t main_get_storage_info(uint64_t *total_bytes, uint64_t *free_bytes)
{
    return app_fs_get_storage_space(NULL, total_bytes, free_bytes);
}

static esp_err_t main_validate_config(const app_config_t *config)
{
    app_config_validation_error_t error = {0};
    esp_err_t err = app_config_validate(config, &error);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Invalid config field %s: %s",
                 error.field ? error.field : "(snapshot)",
                 error.message ? error.message : esp_err_to_name(err));
    }
    return err;
}

static esp_err_t main_save_config(const app_config_t *config)
{
    esp_err_t err;
    app_claw_config_t *claw_config = NULL;

    ESP_RETURN_ON_FALSE(config, ESP_ERR_INVALID_ARG, TAG, "config is NULL");
    ESP_RETURN_ON_ERROR(main_validate_config(config), TAG, "Invalid config snapshot");

    err = app_config_save(config);
    if (err != ESP_OK) {
        return err;
    }

    claw_config = calloc(1, sizeof(*claw_config));
    if (!claw_config) {
        ESP_LOGW(TAG, "Failed to allocate Claw config for runtime update");
        return ESP_OK;
    }
    app_config_to_claw(config, claw_config);
    err = app_claw_update_config(claw_config);
    free(claw_config);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "Failed to update running Claw config: %s", esp_err_to_name(err));
    }
    return ESP_OK;
}

static void main_copy_claw_to_app_config(const app_claw_config_t *src, app_config_t *dst)
{
    strlcpy(dst->tg_bot_token, src->tg_bot_token, sizeof(dst->tg_bot_token));
    strlcpy(dst->tg_admin_user_id, src->tg_admin_user_id, sizeof(dst->tg_admin_user_id));
    strlcpy(dst->tg_send_reasoning, src->tg_send_reasoning, sizeof(dst->tg_send_reasoning));
    strlcpy(dst->tg_language, src->tg_language, sizeof(dst->tg_language));
    strlcpy(dst->tg_live_progress, src->tg_live_progress, sizeof(dst->tg_live_progress));
    strlcpy(dst->tg_notifications, src->tg_notifications, sizeof(dst->tg_notifications));
    strlcpy(dst->tg_auto_register, src->tg_auto_register, sizeof(dst->tg_auto_register));
    strlcpy(dst->llm_api_key, src->llm_api_key, sizeof(dst->llm_api_key));
    strlcpy(dst->llm_backend_type, src->llm_backend_type, sizeof(dst->llm_backend_type));
    strlcpy(dst->llm_endpoint_provider, src->llm_endpoint_provider, sizeof(dst->llm_endpoint_provider));
    strlcpy(dst->llm_model, src->llm_model, sizeof(dst->llm_model));
    strlcpy(dst->llm_base_url, src->llm_base_url, sizeof(dst->llm_base_url));
    strlcpy(dst->llm_auth_type, src->llm_auth_type, sizeof(dst->llm_auth_type));
    strlcpy(dst->llm_timeout_ms, src->llm_timeout_ms, sizeof(dst->llm_timeout_ms));
    strlcpy(dst->llm_max_tokens, src->llm_max_tokens, sizeof(dst->llm_max_tokens));
    strlcpy(dst->llm_default_image_max_bytes,
            src->llm_default_image_max_bytes,
            sizeof(dst->llm_default_image_max_bytes));
    strlcpy(dst->llm_max_tokens_field, src->llm_max_tokens_field, sizeof(dst->llm_max_tokens_field));
    strlcpy(dst->llm_reasoning_effort, src->llm_reasoning_effort, sizeof(dst->llm_reasoning_effort));
    strlcpy(dst->llm_supports_tools, src->llm_supports_tools, sizeof(dst->llm_supports_tools));
    strlcpy(dst->llm_supports_vision, src->llm_supports_vision, sizeof(dst->llm_supports_vision));
    strlcpy(dst->llm_image_remote_url_only,
            src->llm_image_remote_url_only,
            sizeof(dst->llm_image_remote_url_only));
}

static esp_err_t main_save_claw_config(const app_claw_config_t *config, void *user_ctx)
{
    esp_err_t err;
    app_config_t *app_config = NULL;

    (void)user_ctx;
    ESP_RETURN_ON_FALSE(config, ESP_ERR_INVALID_ARG, TAG, "config is NULL");

    app_config = calloc(1, sizeof(*app_config));
    ESP_RETURN_ON_FALSE(app_config, ESP_ERR_NO_MEM, TAG, "Failed to allocate app config for Claw save");

    err = app_config_load(app_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to load config for Claw save: %s", esp_err_to_name(err));
        free(app_config);
        return err;
    }
    main_copy_claw_to_app_config(config, app_config);
    err = main_validate_config(app_config);
    if (err == ESP_OK) {
        err = app_config_save(app_config);
    }
    free(app_config);
    return err;
}

static esp_err_t main_get_wifi_status(http_server_wifi_status_t *status)
{
    ESP_RETURN_ON_FALSE(status, ESP_ERR_INVALID_ARG, TAG, "status is NULL");

    status->rssi_dbm = INT32_MIN;
    status->channel = -1;

    wifi_manager_status_t wifi_status = {0};
    wifi_manager_get_status(&wifi_status);
    status->wifi_connected = wifi_status.sta_connected;
    status->ip = wifi_status.sta_ip;
    status->ap_active = wifi_status.ap_active;
    status->ap_ssid = wifi_status.ap_ssid;
    status->ap_ip = wifi_status.ap_ip;
    status->wifi_mode = wifi_status.mode;
    status->reconnect_count = wifi_status.reconnect_count;
    if (wifi_status.sta_connected) {
        wifi_ap_record_t ap = {0};
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            memcpy(status->sta_ssid, ap.ssid, sizeof(status->sta_ssid) - 1);
            status->rssi_dbm = ap.rssi;
            status->channel = ap.primary;
            strlcpy(status->wifi_band, ap.primary <= 14 ? "2.4 GHz" : "5 GHz", sizeof(status->wifi_band));
            const char *standard = ap.phy_11ax ? "802.11ax" :
                                  ap.phy_11ac ? "802.11ac" :
                                  ap.phy_11n ? "802.11n" :
                                  ap.phy_11g ? "802.11g" :
                                  ap.phy_11b ? "802.11b" : NULL;
            if (standard) strlcpy(status->wifi_standard, standard, sizeof(status->wifi_standard));
        }
        uint8_t mac[6] = {0};
        if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
            snprintf(status->sta_mac, sizeof(status->sta_mac), "%02X:%02X:%02X:%02X:%02X:%02X",
                     mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        }
        esp_netif_t *sta_netif = wifi_manager_get_sta_netif();
        esp_netif_ip_info_t ip_info = {0};
        if (sta_netif && esp_netif_get_ip_info(sta_netif, &ip_info) == ESP_OK) {
            if (ip_info.gw.addr) snprintf(status->gateway, sizeof(status->gateway), IPSTR, IP2STR(&ip_info.gw));
            if (ip_info.netmask.addr) snprintf(status->netmask, sizeof(status->netmask), IPSTR, IP2STR(&ip_info.netmask));
        }
        esp_netif_dns_info_t dns_info = {0};
        if (sta_netif && esp_netif_get_dns_info(sta_netif, ESP_NETIF_DNS_MAIN, &dns_info) == ESP_OK &&
            dns_info.ip.type == ESP_IPADDR_TYPE_V4 && dns_info.ip.u_addr.ip4.addr) {
            snprintf(status->dns, sizeof(status->dns), IPSTR, IP2STR(&dns_info.ip.u_addr.ip4));
        }
    }
    return ESP_OK;
}

static void main_restart_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

static esp_err_t main_restart_device(void)
{
    BaseType_t ok = xTaskCreate(main_restart_task, "http_restart", 2048, NULL, 5, NULL);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "Failed to create restart task");
    return ESP_OK;
}



static esp_err_t init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    return err;
}

static esp_err_t init_timezone(const char *timezone)
{
    esp_err_t ret = ESP_OK;

    ESP_GOTO_ON_FALSE(timezone && timezone[0] != '\0', ESP_ERR_INVALID_ARG, tz_default, TAG,
                      "Timezone is empty.");
    ESP_GOTO_ON_FALSE(setenv("TZ", timezone, 1) == 0, ESP_FAIL, tz_default, TAG,
                      "Failed to set TZ env");
    tzset();
    ESP_LOGI(TAG, "Timezone set to %s", timezone);
    return ESP_OK;

tz_default:
    assert(setenv("TZ", "EET-2EEST,M3.5.0/3,M10.5.0/4", 1) == 0);
    tzset();
    ESP_LOGI(TAG, "Timezone set to default: Europe/Riga");
    return ret;
}

#if APP_ENABLE_MEM_LOG

#include "esp_gmf_oal_sys.h"

void print_memory_info(const char *tag)
{
    // Get basic heap memory information
    size_t free_heap = esp_get_free_heap_size();
    size_t min_free_heap = esp_get_minimum_free_heap_size();

    // Get memory region information
    size_t total_internal = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
    size_t free_internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t largest_free_internal = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);

    size_t total_spiram = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    size_t free_spiram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t largest_free_spiram = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);

    size_t total_dma = heap_caps_get_total_size(MALLOC_CAP_DMA);
    size_t free_dma = heap_caps_get_free_size(MALLOC_CAP_DMA);

    // FreeRTOS heap information
    size_t free_rtos_heap = xPortGetFreeHeapSize();
    size_t min_free_rtos_heap = xPortGetMinimumEverFreeHeapSize();

    // Calculate usage percentage
    size_t used_heap = total_internal - free_internal;
    float usage_percent = total_internal > 0 ? (float)used_heap * 100.0f / total_internal : 0.0f;

    // Print header
    ESP_LOGI(tag, "╔══════════════════════════════════════════════════════════════╗");
    ESP_LOGI(tag, "║              Memory Detail Report                            ║");
    ESP_LOGI(tag, "╠══════════════════════════════════════════════════════════════╣");

    // Overall heap memory information
    ESP_LOGI(tag, "║ Overall Heap Memory:                                         ║");
    ESP_LOGI(tag, "║   Current Free Heap:     %8" PRIu32 " bytes (%6.1f KB)          ║",
             (uint32_t)free_heap, free_heap / 1024.0f);
    ESP_LOGI(tag, "║   Min Free Ever:         %8" PRIu32 " bytes (%6.1f KB)          ║",
             (uint32_t)min_free_heap, min_free_heap / 1024.0f);
    ESP_LOGI(tag, "╠══════════════════════════════════════════════════════════════╣");

    // Internal memory region (SRAM)
    ESP_LOGI(tag, "║ Internal Memory (SRAM):                                      ║");
    ESP_LOGI(tag, "║   Total Capacity:        %8" PRIu32 " bytes (%6.1f KB)          ║",
             (uint32_t)total_internal, total_internal / 1024.0f);
    ESP_LOGI(tag, "║   Used:                  %8" PRIu32 " bytes (%6.1f KB) [%5.1f%%] ║",
             (uint32_t)used_heap, used_heap / 1024.0f, usage_percent);
    ESP_LOGI(tag, "║   Free:                  %8" PRIu32 " bytes (%6.1f KB)          ║",
             (uint32_t)free_internal, free_internal / 1024.0f);
    ESP_LOGI(tag, "║   Largest Free Block:    %8" PRIu32 " bytes (%6.1f KB)          ║",
             (uint32_t)largest_free_internal, largest_free_internal / 1024.0f);

    // SPI RAM region (if exists)
    if (total_spiram > 0) {
        ESP_LOGI(tag, "╠══════════════════════════════════════════════════════════════╣");
        ESP_LOGI(tag, "║ SPI RAM Memory:                                              ║");
        ESP_LOGI(tag, "║   Total Capacity:        %8" PRIu32 " bytes (%6.1f KB)          ║",
                 (uint32_t)total_spiram, total_spiram / 1024.0f);
        ESP_LOGI(tag, "║   Free:                  %8" PRIu32 " bytes (%6.1f KB)          ║",
                 (uint32_t)free_spiram, free_spiram / 1024.0f);
        ESP_LOGI(tag, "║   Largest Free Block:    %8" PRIu32 " bytes (%6.1f KB)          ║",
                 (uint32_t)largest_free_spiram, largest_free_spiram / 1024.0f);
    }

    // DMA memory region
    if (total_dma > 0) {
        ESP_LOGI(tag, "╠══════════════════════════════════════════════════════════════╣");
        ESP_LOGI(tag, "║ DMA Memory:                                                  ║");
        ESP_LOGI(tag, "║   Total Capacity:        %8" PRIu32 " bytes (%6.1f KB)          ║",
                 (uint32_t)total_dma, total_dma / 1024.0f);
        ESP_LOGI(tag, "║   Free:                  %8" PRIu32 " bytes (%6.1f KB)          ║",
                 (uint32_t)free_dma, free_dma / 1024.0f);
    }

    // FreeRTOS heap information
    ESP_LOGI(tag, "╠══════════════════════════════════════════════════════════════╣");
    ESP_LOGI(tag, "║ FreeRTOS Heap:                                               ║");
    ESP_LOGI(tag, "║   Current Free:          %8" PRIu32 " bytes (%6.1f KB)          ║",
             (uint32_t)free_rtos_heap, free_rtos_heap / 1024.0f);
    ESP_LOGI(tag, "║   Min Free Ever:         %8" PRIu32 " bytes (%6.1f KB)          ║",
             (uint32_t)min_free_rtos_heap, min_free_rtos_heap / 1024.0f);

    // Memory health status
    ESP_LOGI(tag, "╠══════════════════════════════════════════════════════════════╣");
    if (free_heap < 10 * 1024) {
        ESP_LOGW(tag, "║ WARNING: Free memory below 10KB, possible memory leak!       ║");
    } else if (free_heap < 50 * 1024) {
        ESP_LOGW(tag, "║ CAUTION: Free memory below 50KB, monitor usage carefully     ║");
    } else {
        ESP_LOGI(tag, "║ Status: OK                                                   ║");
    }

    // Footer
    ESP_LOGI(tag, "╚══════════════════════════════════════════════════════════════╝");
}

static void memory_monitor_task(void *arg)
{
    (void)arg;
    #define PERF_REPORT_INTERVAL_MS 5000

    while (true) {
        vTaskDelay(pdMS_TO_TICKS(PERF_REPORT_INTERVAL_MS));

       esp_gmf_oal_sys_get_real_time_stats(PERF_REPORT_INTERVAL_MS, 0);
       print_memory_info(TAG);

        ESP_LOGI(TAG, "=====================================================\n");
    }
}
#endif

void app_main(void)
{
    http_server_diag_boot();
    http_server_diag_register_oom_hook();
    esp_log_level_set("esp-x509-crt-bundle", ESP_LOG_WARN);
    esp_log_level_set("http_reuse", ESP_LOG_WARN);

    ESP_LOGI(TAG, "Starting app");
    ESP_LOGI(TAG, "ESP-Claw version: %s", claw_get_version());
    ESP_LOGI(TAG, "ESP-Claw git version: %s", claw_get_git_version());
    ESP_LOGI(TAG, "Edge Agent version: %s", edge_agent_get_version());
    ESP_ERROR_CHECK(app_allocate_runtime_state());
    ESP_ERROR_CHECK(init_nvs());
    ESP_ERROR_CHECK(app_config_init());
    ESP_ERROR_CHECK(app_config_load(s_config));
    /* Install registry-backed validation only after the boot snapshot is
     * loaded; a stored custom ID must never block boot. */
    app_config_set_llm_registry_probes(&s_llm_registry_probes);
    app_config_to_claw(s_config, s_claw_config);
    init_timezone(app_config_get_timezone(s_config)); // no need to check error
    ESP_ERROR_CHECK(claw_hw_registry_create(&s_hw_registry));
    ESP_ERROR_CHECK(app_claw_hw_bridge_init(s_hw_registry));
    ESP_ERROR_CHECK(esp_board_manager_init());
    /* Optional LED feedback must never prevent the device from booting. The
     * loader substitutes the Off default for an unreadable optional indicator
     * key; the status collector becomes the sole caller after HTTP startup. */
    app_indicator_status_t indicator_boot;
    main_update_indicator(s_config->led_indicator, APP_INDICATOR_BOOT, 0, &indicator_boot);
    ESP_ERROR_CHECK(app_fs_init());

    /* Publish the resolved storage roots so any component can compose paths
     * without knowing whether data lives on flash or an SD card. */
    ESP_ERROR_CHECK(claw_paths_set(CLAW_PATH_DATA, app_fs_storage_base_path()));
    ESP_ERROR_CHECK(claw_paths_set(CLAW_PATH_SYSTEM, app_fs_system_base_path()));
    ESP_ERROR_CHECK(claw_paths_set_space_provider(CLAW_PATH_DATA,
                                                  app_fs_get_storage_space,
                                                  NULL));

    ESP_ERROR_CHECK(wifi_manager_init());

    ESP_ERROR_CHECK(app_claw_ui_start());

    ESP_ERROR_CHECK(http_server_init(&(http_server_config_t) {
        .storage_base_path = app_fs_storage_base_path(),
        .firmware_version = edge_agent_get_version(),
        .services = {
            .load_config = main_load_config,
            .save_config = main_save_config,
            .get_wifi_status = main_get_wifi_status,
            .restart_device = main_restart_device,
            .get_storage_info = main_get_storage_info,
            .update_indicator = main_update_indicator,

        },
    }));
    ESP_ERROR_CHECK(wifi_manager_register_state_callback(on_wifi_state_changed, NULL));

    log_wifi_startup_config(s_config);

    esp_err_t wifi_err = wifi_manager_start(&(wifi_manager_config_t) {
        .sta_ssid = s_config->wifi_ssid,
        .sta_password = s_config->wifi_password,
        .ap_ssid = s_config->ap_ssid[0] ? s_config->ap_ssid : NULL,
        .ap_password = s_config->ap_password[0] ? s_config->ap_password : NULL,
        .ap_behavior = s_config->ap_behavior,
    });
    if (wifi_err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi start failed: %s", esp_err_to_name(wifi_err));
    } else {
        ESP_ERROR_CHECK(http_server_start());
        http_server_diag_mark(1, 0);
        if (captive_dns_start(&(captive_dns_config_t) {
                .ap_netif = wifi_manager_get_ap_netif(),
                .configure_dhcp_dns = true,
            }) != ESP_OK) {
            ESP_LOGW(TAG, "Captive DNS could not start, portal pop-up disabled");
        }

        wifi_manager_status_t status = {0};
        wifi_manager_get_status(&status);
        if (status.sta_configured && !status.sta_connected) {
            ESP_LOGI(TAG, "Wi-Fi STA connection continuing in background");
        }
        if (status.ap_active) {
            const char *portal_auth = s_config->ap_password[0] ? "wpa2" : "open";
            ESP_LOGW(TAG,
                     "*** Provisioning portal: SSID=\"%s\" (auth=%s) IP=%s URL=http://%s/ ***",
                     status.ap_ssid,
                     portal_auth,
                     status.ap_ip,
                     status.ap_ip);
        }
    }

    ESP_ERROR_CHECK(app_claw_set_save_config_callback(main_save_claw_config, NULL));
    ESP_ERROR_CHECK(app_claw_start(s_claw_config, s_hw_registry));
#if CONFIG_APP_CLAW_CAP_IM_LOCAL
    ESP_ERROR_CHECK(http_server_webim_bind_im());
#endif

    register_wifi_command();

#if APP_ENABLE_MEM_LOG
    xTaskCreate(memory_monitor_task, "mem_mon", 4096, NULL, 1, NULL);
#endif

    app_free_runtime_state();
}
