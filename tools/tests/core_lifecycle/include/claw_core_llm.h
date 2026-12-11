#pragma once

/* Host stub for the LLM boundary. The lifecycle regression only needs the
 * owned LLM configuration type and the runtime teardown entry point. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct claw_llm_runtime claw_llm_runtime_t;
typedef struct claw_llm_response claw_core_llm_response_t;

typedef struct {
    const char *api_key;
    const char *backend_type;
    const char *endpoint_provider;
    const char *model;
    const char *base_url;
    const char *auth_type;
    const char *max_tokens_field;
    const char *reasoning_effort;
    uint32_t timeout_ms;
    uint32_t max_tokens;
    size_t image_max_bytes;
    bool supports_tools;
    bool supports_vision;
    bool image_remote_url_only;
} claw_core_llm_config_t;

void claw_llm_runtime_deinit(claw_llm_runtime_t *runtime);
