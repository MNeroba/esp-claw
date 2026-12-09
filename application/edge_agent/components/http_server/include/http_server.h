/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_config.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool wifi_connected;
    const char *ip;
    bool ap_active;
    const char *ap_ssid;
    const char *ap_ip;
    const char *wifi_mode;
    char sta_ssid[33];
    char sta_mac[18];
    char gateway[16];
    char dns[16];
    char netmask[16];
    char wifi_standard[24];
    char wifi_band[12];
    int32_t rssi_dbm;
    int32_t channel;
    uint32_t reconnect_count;
} http_server_wifi_status_t;

typedef struct {
    esp_err_t (*load_config)(app_config_t *config);
    esp_err_t (*save_config)(const app_config_t *config);
    esp_err_t (*get_wifi_status)(http_server_wifi_status_t *status);
    esp_err_t (*restart_device)(void);
    esp_err_t (*get_storage_info)(uint64_t *total_bytes, uint64_t *free_bytes);
    /* Optional board indicator, called only by the existing status collector. */
    void (*update_indicator)(const char *settings, app_indicator_phase_t phase,
                             uint64_t now_ms, app_indicator_status_t *out);
} http_server_services_t;

typedef struct {
    const char *storage_base_path;
    const char *firmware_version;
    http_server_services_t services;
} http_server_config_t;

esp_err_t http_server_init(const http_server_config_t *config);
esp_err_t http_server_start(void);
esp_err_t http_server_stop(void);
esp_err_t http_server_webim_bind_im(void);

/** Rotate RTC diagnostics and register the heap OOM callback at boot. */
void http_server_diag_boot(void);
void http_server_diag_register_oom_hook(void);
/** Record a non-allocating RTC breadcrumb for reset/panic diagnostics. */
void http_server_diag_mark(uint32_t stage, uint32_t detail);

#ifdef __cplusplus
}
#endif
