/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Telegram integration endpoints for the settings page: the live command
 * registry with the last menu-registration snapshot, and an explicit refresh
 * that republishes the native Bot API command menu.
 */
#include "http_server_priv.h"

#include <stdlib.h>
#include <string.h>

#include "cap_im_tg.h"
#include "esp_log.h"

static const char *TAG = "http_tg_api";

static esp_err_t tg_send_json(httpd_req_t *req, cJSON *root)
{
    char *json;

    if (!root) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Telegram integration is unavailable");
    }
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    httpd_resp_set_type(req, "application/json");
    esp_err_t err = httpd_resp_sendstr(req, json);

    free(json);
    return err;
}

static esp_err_t tg_status_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    return tg_send_json(req, cap_im_tg_build_commands_json());
}

static esp_err_t tg_refresh_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) {
        return ESP_OK;
    }
    esp_err_t err = cap_im_tg_request_command_sync(true);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Command sync request failed: %s", esp_err_to_name(err));
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Telegram is not running");
    }
    cJSON *root = cJSON_CreateObject();

    if (!root) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    cJSON_AddBoolToObject(root, "ok", true);
    return tg_send_json(req, root);
}

esp_err_t http_server_register_tg_routes(httpd_handle_t server)
{
    static const httpd_uri_t routes[] = {
        { .uri = "/api/im/telegram", .method = HTTP_GET, .handler = tg_status_handler },
        { .uri = "/api/im/telegram/commands/refresh", .method = HTTP_POST,
          .handler = tg_refresh_handler },
    };

    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        esp_err_t err = httpd_register_uri_handler(server, &routes[i]);

        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to register %s: %s", routes[i].uri, esp_err_to_name(err));
            return err;
        }
    }
    return ESP_OK;
}
