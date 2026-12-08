/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

/** Convert the supported Markdown subset to Telegram HTML (heap string). */
char *cap_im_tg_markdown_to_html(const char *markdown);
