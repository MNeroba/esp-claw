/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"
#include "http_server_config_patch.h"
#include "http_server_secrets.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

/*
 * Field catalogue
 *
 * The single field table (name, group, NVS key, default, offset and value
 * rule) lives in app_config/app_config_validate.c and is consumed here via
 * app_config_field_*. GET serializes a partial read of that table; POST
 * validates and applies one partial update through
 * http_server_config_patch.c before a single save.
 *
 * Credential fields are NOT marked here. Their single source of truth is
 * HTTP_SERVER_SECRET_CONFIG_FIELDS in http_server_secrets.h, which also
 * drives GET masking, POST keep-on-placeholder handling and diagnostic
 * redaction. Do not add per-field masking logic to this handler.
 *
 * `llm_base_url` and `tg_admin_user_id` are intentionally returned unmodified:
 * the authenticated settings UI must edit them, and they are configuration
 * identifiers rather than stored bearer credentials. Provider-error redaction
 * still treats `llm_base_url` as credential-bearing because it can embed URL
 * userinfo (see http_server_status_collect.c and http_server_llm_test_support.c).
 */

static const char *TAG = "http_config_api";

/* ── Helpers ────────────────────────────────────────────────────────── */

static bool csv_contains(const char *csv, const char *token)
{
    if (!csv || !token) {
        return false;
    }
    size_t token_len = strlen(token);
    const char *cursor = csv;
    while (*cursor) {
        while (*cursor == ' ' || *cursor == ',') {
            cursor++;
        }
        if (!*cursor) {
            break;
        }
        const char *comma = strchr(cursor, ',');
        size_t seg_len = comma ? (size_t)(comma - cursor) : strlen(cursor);
        while (seg_len > 0 && cursor[seg_len - 1] == ' ') {
            seg_len--;
        }
        if (seg_len == token_len && strncmp(cursor, token, token_len) == 0) {
            return true;
        }
        cursor += seg_len;
        if (comma) {
            cursor = comma + 1;
        }
    }
    return false;
}

static bool field_matches_filter(const app_config_field_t *field,
                                 const char *groups_csv,
                                 const char *fields_csv)
{
    if (!groups_csv && !fields_csv) {
        return true;
    }
    if (groups_csv && csv_contains(groups_csv, app_config_field_group(field))) {
        return true;
    }
    if (fields_csv && csv_contains(fields_csv, app_config_field_name(field))) {
        return true;
    }
    return false;
}

static esp_err_t emit_config(httpd_req_t *req,
                             const app_config_t *config,
                             const char *groups_csv,
                             const char *fields_csv,
                             cJSON *extra_meta)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        /* emit_config owns extra_meta once called; free it here since it is
         * never attached to root on this failure path (caller does not). */
        cJSON_Delete(extra_meta);
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }

    for (size_t i = 0; i < app_config_field_count(); i++) {
        const app_config_field_t *field = app_config_field_at(i);
        if (!field_matches_filter(field, groups_csv, fields_csv)) {
            continue;
        }
        const char *raw = app_config_field_value(config, field);
        const char *name = app_config_field_name(field);
        if (http_server_config_field_is_secret(name)) {
            char masked[HTTP_SERVER_SECRET_PLACEHOLDER_LEN + 1];
            http_server_secret_present(raw, masked, sizeof(masked));
            http_server_json_add_string(root, name, masked);
        } else {
            http_server_json_add_string(root, name, raw);
        }
    }

    if (extra_meta) {
        cJSON_AddItemToObject(root, "_meta", extra_meta);
    }

    return http_server_send_json_response(req, root);
}

/* ── Handlers ───────────────────────────────────────────────────────── */

static esp_err_t config_get_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    http_server_ctx_t *ctx = http_server_ctx();
    app_config_t *config = NULL;
    esp_err_t err;

    config = calloc(1, sizeof(*config));
    if (!config) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }

    err = ctx->services.load_config(config);
    if (err != ESP_OK) {
        free(config);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to load config");
    }

    char filter_buf[192];
    char *groups_csv = NULL;
    char *fields_csv = NULL;
    bool include_meta = false;

    if (http_server_query_get(req, "groups", filter_buf, sizeof(filter_buf)) == ESP_OK) {
        groups_csv = strdup(filter_buf);
    }
    if (http_server_query_get(req, "fields", filter_buf, sizeof(filter_buf)) == ESP_OK) {
        fields_csv = strdup(filter_buf);
    }
    if (http_server_query_get(req, "meta", filter_buf, sizeof(filter_buf)) == ESP_OK) {
        include_meta = (filter_buf[0] == '1' || strcmp(filter_buf, "true") == 0);
    }

    cJSON *meta = NULL;
    if (include_meta) {
        meta = cJSON_CreateObject();
        cJSON *groups = meta ? cJSON_CreateArray() : NULL;
        cJSON *fields = meta ? cJSON_CreateArray() : NULL;
        if (meta && groups && fields) {
            for (size_t i = 0; i < app_config_field_count(); i++) {
                const app_config_field_t *field = app_config_field_at(i);
                cJSON *entry = cJSON_CreateObject();
                if (entry) {
                    cJSON_AddStringToObject(entry, "name", app_config_field_name(field));
                    cJSON_AddStringToObject(entry, "group", app_config_field_group(field));
                    cJSON_AddItemToArray(fields, entry);
                }
            }

            for (size_t i = 0; i < app_config_field_count(); i++) {
                const char *name = app_config_field_group(app_config_field_at(i));
                bool seen = false;
                cJSON *existing = NULL;
                cJSON_ArrayForEach(existing, groups) {
                    if (cJSON_IsString(existing) && strcmp(existing->valuestring, name) == 0) {
                        seen = true;
                        break;
                    }
                }
                if (!seen) {
                    cJSON_AddItemToArray(groups, cJSON_CreateString(name));
                }
            }

            cJSON_AddItemToObject(meta, "groups", groups);
            cJSON_AddItemToObject(meta, "fields", fields);
        } else {
            cJSON_Delete(groups);
            cJSON_Delete(fields);
            cJSON_Delete(meta);
            meta = NULL;
        }
    }

    esp_err_t send_err = emit_config(req, config, groups_csv, fields_csv, meta);
    free(config);
    free(groups_csv);
    free(fields_csv);
    return send_err;
}

static esp_err_t config_save_service(const app_config_t *config, void *user_ctx)
{
    http_server_ctx_t *ctx = user_ctx;

    return ctx->services.save_config(config);
}

static esp_err_t config_post_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    http_server_ctx_t *ctx = http_server_ctx();
    app_config_t *config = NULL;
    esp_err_t err;

    config = calloc(1, sizeof(*config));
    if (!config) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }

    err = ctx->services.load_config(config);
    if (err != ESP_OK) {
        free(config);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to load config");
    }

    cJSON *root = NULL;
    err = http_server_parse_json_body(req, &root);
    if (err != ESP_OK) {
        free(config);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON body");
    }

    http_server_config_patch_result_t patch = {0};
    err = http_server_config_apply_patch_and_save(config,
                                                  root,
                                                  config_save_service,
                                                  ctx,
                                                  &patch);
    cJSON_Delete(root);
    if (err != ESP_OK) {
        if (err == ESP_ERR_NO_MEM) {
            free(config);
            httpd_resp_send_500(req);
            return err;
        }
        if (err == ESP_ERR_INVALID_ARG && patch.message) {
            char detail[192];
            if (patch.field[0] && patch.message) {
                snprintf(detail, sizeof(detail), "%s: %s", patch.field, patch.message);
            } else if (patch.message) {
                snprintf(detail, sizeof(detail), "%s", patch.message);
            } else {
                snprintf(detail, sizeof(detail), "Invalid configuration");
            }
            free(config);
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, detail);
        }
        free(config);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to save config");
    }

    if (patch.wifi_changed) {
        ESP_LOGI(TAG, "Saved Web Wi-Fi config: sta_ssid=%s ap_ssid=%s ap_behavior=%s",
                 config->wifi_ssid,
                 config->ap_ssid[0] ? config->ap_ssid : "(auto:mac-suffix)",
                 config->ap_behavior);
    }
    ESP_LOGI(TAG, "Saved %u config field%s",
             (unsigned)patch.applied, patch.applied == 1 ? "" : "s");
    free(config);

    cJSON *resp = cJSON_CreateObject();
    if (!resp) {
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":true}");
    }
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddNumberToObject(resp, "applied", (double)patch.applied);
    http_server_json_add_string(resp, "message",
                                "Saved. Restart the device to apply Wi-Fi, core LLM, capability, and Lua module changes.");
    return http_server_send_json_response(req, resp);
}

esp_err_t http_server_register_config_routes(httpd_handle_t server)
{
    const httpd_uri_t handlers[] = {
        { .uri = "/api/config", .method = HTTP_GET,  .handler = config_get_handler  },
        { .uri = "/api/config", .method = HTTP_POST, .handler = config_post_handler },
    };

    for (size_t i = 0; i < sizeof(handlers) / sizeof(handlers[0]); ++i) {
        esp_err_t err = httpd_register_uri_handler(server, &handlers[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
