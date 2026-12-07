/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"

typedef esp_err_t (*cap_im_tg_command_publish_fn)(const char *chat_id,
                                                   const char *sender_id,
                                                   const char *message_id,
                                                   const char *content);

bool cap_im_tg_commands_handle(const char *chat_id,
                               const char *admin_user_id,
                               const char *message_id,
                               const char *text,
                               cap_im_tg_command_publish_fn publish);
