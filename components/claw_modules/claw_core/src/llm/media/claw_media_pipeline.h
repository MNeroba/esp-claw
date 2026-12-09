/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "llm/claw_llm_types.h"

esp_err_t claw_media_prepare_asset(const claw_media_asset_t *asset,
                                   const claw_llm_model_profile_t *profile,
                                   size_t image_max_bytes,
                                   claw_media_prepared_t *out_prepared,
                                   char **out_error_message);
/** Validate a batch of local Web Chat paths before queuing/encoding.
 * Individual and aggregate limits are capped at 512 KiB. */
esp_err_t claw_media_validate_web_images(const cJSON *paths, size_t max_image_bytes,
                                         size_t *out_bytes, char **out_error_message);
const char *claw_media_local_image_mime(const char *path);
void claw_media_prepared_free(claw_media_prepared_t *prepared);
