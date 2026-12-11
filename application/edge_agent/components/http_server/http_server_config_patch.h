/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "app_config.h"
#include "cJSON.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Bounded copy of the failing field name. Empty when the failure is not
 * attributable to one field (for example a non-object body). */
#define HTTP_SERVER_CONFIG_ERROR_FIELD_LEN 48

typedef struct {
    /* Number of submitted fields accepted and saved (0 on rejection). */
    size_t applied;
    /* True when the accepted patch touched the Wi-Fi group. */
    bool wifi_changed;
    char field[HTTP_SERVER_CONFIG_ERROR_FIELD_LEN];
    /* Static, secret-free reason; NULL on success. */
    const char *message;
} http_server_config_patch_result_t;

/* Persists the merged snapshot after validation. Must return ESP_OK only
 * when a later readback observes the candidate configuration. */
typedef esp_err_t (*http_server_config_save_fn)(const app_config_t *config,
                                                void *user_ctx);

/*
 * Validate and apply one partial configuration update atomically.
 *
 * The body must be a JSON object whose keys are configuration field names
 * from app_config_field_* and whose values are strings. Unknown keys,
 * non-string values, overlong values, invalid UTF-8 and out-of-domain values
 * reject the whole request before save is called. A body with no recognized
 * field is also rejected.
 *
 * On success the candidate snapshot is passed to save() exactly once and,
 * only after save() returns ESP_OK, copied back into config. On any error
 * config and the persisted settings are unchanged. Duplicate keys and
 * embedded NULs are rejected earlier by http_server_json_body_parse; this
 * helper assumes a tree from that strict parser.
 *
 * @return ESP_OK, ESP_ERR_INVALID_ARG for a rejected request (details in
 *         result), ESP_ERR_NO_MEM, or the save callback's error.
 */
esp_err_t http_server_config_apply_patch_and_save(
    app_config_t *config,
    const cJSON *root,
    http_server_config_save_fn save,
    void *save_ctx,
    http_server_config_patch_result_t *result);

#ifdef __cplusplus
}
#endif
