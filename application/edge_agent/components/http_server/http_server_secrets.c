/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_secrets.h"

#include <string.h>

static const char *const SECRET_FIELD_NAMES[] = {
#define SECRET_FIELD_NAME(field) #field,
    HTTP_SERVER_SECRET_CONFIG_FIELDS(SECRET_FIELD_NAME)
#undef SECRET_FIELD_NAME
    NULL,
};

_Static_assert(sizeof(HTTP_SERVER_SECRET_PLACEHOLDER) - 1 ==
                   HTTP_SERVER_SECRET_PLACEHOLDER_LEN,
               "Secret placeholder length must match its definition");

bool http_server_config_field_is_secret(const char *name)
{
    if (!name) {
        return false;
    }
    for (size_t i = 0; SECRET_FIELD_NAMES[i] != NULL; i++) {
        if (strcmp(name, SECRET_FIELD_NAMES[i]) == 0) {
            return true;
        }
    }
    return false;
}

bool http_server_secret_is_placeholder(const char *value)
{
    if (!value || value[0] == '\0') {
        return false;
    }
    for (const char *cursor = value; *cursor != '\0'; cursor++) {
        if (*cursor != '*') {
            return false;
        }
    }
    return true;
}

void http_server_secret_present(const char *value, char *out, size_t out_size)
{
    size_t masked_len;

    if (!out || out_size == 0) {
        return;
    }
    out[0] = '\0';
    if (!value || value[0] == '\0') {
        return;
    }

    masked_len = HTTP_SERVER_SECRET_PLACEHOLDER_LEN;
    if (masked_len >= out_size) {
        masked_len = out_size - 1;
    }
    if (masked_len > 0) {
        memset(out, '*', masked_len);
    }
    out[masked_len] = '\0';
}
