/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include "app_indicator.h"
#include "claw_hw_registry.h"

/* Single caller: startup, then the existing Status collector. No task or timer
 * is created here. The board registry must outlive the controller. */
void app_status_indicator_update(claw_hw_registry_handle_t registry, const char *settings,
                                 app_indicator_phase_t phase, uint64_t now_ms,
                                 app_indicator_status_t *out);
