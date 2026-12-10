#pragma once

/* Only the configuration fields read by the Web Chat send handler. */
typedef struct {
    char llm_backend_type[32];
    char llm_image_remote_url_only[8];
    char llm_default_image_max_bytes[16];
} app_config_t;
