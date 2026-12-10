#pragma once

/* Agent-manager and core surface used by the Web Chat send handler. */
#include <stdbool.h>
#include <stdint.h>

#include "claw_session_mgr.h"
#include "esp_err.h"

typedef void *claw_core_handle_t;

typedef struct {
    bool supports_vision;
} claw_core_diagnostics_t;

typedef struct {
    uint32_t run_id;
} claw_core_message_receipt_t;

claw_core_handle_t claw_agent_mgr_get_root_core(void);
esp_err_t claw_core_get_diagnostics(claw_core_handle_t core,
                                    claw_core_diagnostics_t *out);
esp_err_t claw_agent_mgr_post_session_images(const char *id, const char *text,
                                             const char *message_id,
                                             bool reply_to_source,
                                             const char *image_input_json,
                                             claw_core_message_receipt_t *receipt);
const char *claw_agent_mgr_session_state(const char *session_id);
esp_err_t claw_agent_mgr_delete_session(const char *id);
