/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>

#include "cap_im_tg.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Handle one administrator text command.
 *
 * @param lang effective interface language resolved from the Telegram client
 *             locale and the saved preference
 * @return true when the text was a command (handled or ignored as another
 *         bot's command), false when it is a normal message
 */
bool cap_im_tg_commands_handle(const char *chat_id,
                               const char *admin_user_id,
                               const char *message_id,
                               const char *text,
                               cap_im_tg_lang_t lang);

#ifdef __cplusplus
}
#endif
