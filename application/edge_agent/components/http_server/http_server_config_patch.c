/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_config_patch.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "http_server_secrets.h"

static void copy_field_name(char *out, size_t capacity, const char *name)
{
    size_t index = 0;

    if (!out || capacity == 0) {
        return;
    }
    for (; name && name[index] != '\0' && index + 1 < capacity; index++) {
        unsigned char c = (unsigned char)name[index];
        out[index] = (c >= 0x20 && c <= 0x7e) ? (char)c : '?';
    }
    out[index] = '\0';
}

static esp_err_t reject(http_server_config_patch_result_t *result,
                        const char *field, const char *message)
{
    copy_field_name(result->field, sizeof(result->field), field);
    result->message = message;
    return ESP_ERR_INVALID_ARG;
}

static bool field_is_wifi(const app_config_field_t *field)
{
    return strcmp(app_config_field_group(field), "wifi") == 0;
}

esp_err_t http_server_config_apply_patch_and_save(
    app_config_t *config,
    const cJSON *root,
    http_server_config_save_fn save,
    void *save_ctx,
    http_server_config_patch_result_t *result)
{
    app_config_t *candidate;
    size_t applied = 0;
    bool wifi_changed = false;
    esp_err_t err = ESP_OK;

    if (!config || !root || !save || !result) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(result, 0, sizeof(*result));

    if (!cJSON_IsObject(root)) {
        return reject(result, NULL, "Request body must be a JSON object");
    }

    candidate = calloc(1, sizeof(*candidate));
    if (!candidate) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(candidate, config, sizeof(*candidate));

    for (const cJSON *item = root->child; item; item = item->next) {
        if (!item->string) {
            err = reject(result, NULL, "Configuration field name is missing");
            goto out;
        }
        const app_config_field_t *field = app_config_field_find_by_name(item->string);
        if (!field) {
            err = reject(result, item->string, "Unknown configuration field");
            goto out;
        }
        if (!cJSON_IsString(item)) {
            err = reject(result, app_config_field_name(field),
                         "Configuration value must be a string");
            goto out;
        }
        const char *value = item->valuestring;
        if (!value) {
            err = reject(result, app_config_field_name(field),
                         "Configuration value is missing");
            goto out;
        }

        /* A GET response represents any stored secret as an all-asterisk
         * placeholder. If a client echoes it back, keep the stored value
         * instead of overwriting it with the presentation placeholder. The
         * empty string is still an explicit clear and a different value
         * still replaces it. */
        if (http_server_config_field_is_secret(item->string) &&
                http_server_secret_is_placeholder(value)) {
            applied++;
            if (field_is_wifi(field)) {
                wifi_changed = true;
            }
            continue;
        }

        app_config_validation_error_t field_error = {0};
        err = app_config_field_validate(field, value, &field_error);
        if (err != ESP_OK) {
            err = reject(result,
                         field_error.field ? field_error.field : app_config_field_name(field),
                         field_error.message ? field_error.message : "Invalid configuration value");
            goto out;
        }
        err = app_config_field_set(candidate, field, value);
        if (err != ESP_OK) {
            err = reject(result, app_config_field_name(field),
                         "Configuration value could not be applied");
            goto out;
        }
        applied++;
        if (field_is_wifi(field)) {
            wifi_changed = true;
        }
    }

    if (applied == 0) {
        err = reject(result, NULL,
                     "Request did not contain any recognized configuration fields");
        goto out;
    }

    /* Full-snapshot validation catches a legacy invalid value that was not
     * part of this body, so a partial update can never publish an
     * inconsistent effective configuration. */
    app_config_validation_error_t snapshot_error = {0};
    err = app_config_validate(candidate, &snapshot_error);
    if (err != ESP_OK) {
        err = reject(result,
                     snapshot_error.field ? snapshot_error.field : NULL,
                     snapshot_error.message ? snapshot_error.message
                                            : "Configuration snapshot is invalid");
        goto out;
    }

    err = save(candidate, save_ctx);
    if (err != ESP_OK) {
        goto out;
    }

    memcpy(config, candidate, sizeof(*config));
    result->applied = applied;
    result->wifi_changed = wifi_changed;
    result->field[0] = '\0';
    result->message = NULL;
    err = ESP_OK;

out:
    free(candidate);
    return err;
}
