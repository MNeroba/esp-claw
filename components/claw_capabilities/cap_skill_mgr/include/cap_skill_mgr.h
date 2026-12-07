/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t cap_skill_mgr_register_group(void);
/** Publish a staged runtime Skill after an out-of-band administrator approval. */
esp_err_t cap_skill_mgr_publish_admin_approved(const char *skill_id);

#ifdef __cplusplus
}
#endif
