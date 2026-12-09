/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

/* Private, build-local IDs. Never persist these values or put them in Telegram
 * commands/callbacks: only the matching immutable string table uses them. */
typedef enum {
#define X(id, en, ru) CAP_IM_TG_STR_##id,
#include "cap_im_tg_i18n_strings.inc"
#undef X
    CAP_IM_TG_STR_COUNT,
} cap_im_tg_i18n_id_t;
