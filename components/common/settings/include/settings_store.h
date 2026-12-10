/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *namespace_name;
} settings_store_config_t;

esp_err_t settings_store_init(const settings_store_config_t *config);
esp_err_t settings_store_get_string(const char *key,
                                    char *buf,
                                    size_t buf_size,
                                    const char *default_value);
esp_err_t settings_store_has_key(const char *key, bool *exists);
typedef struct {
    const char *key;
    const char *value;
} settings_store_kv_t;

/* Apply a bounded set of string keys and commit once. No value is committed
 * if an earlier nvs_set_str fails. This is a single NVS commit, not a
 * power-loss transaction; callers that need rollback must keep prior values. */
esp_err_t settings_store_set_many(const settings_store_kv_t *items, size_t count);

esp_err_t settings_store_set_string(const char *key, const char *value);
esp_err_t settings_store_erase_key(const char *key);
esp_err_t settings_store_erase_all(void);
esp_err_t settings_store_commit(void);

#ifdef __cplusplus
}
#endif
