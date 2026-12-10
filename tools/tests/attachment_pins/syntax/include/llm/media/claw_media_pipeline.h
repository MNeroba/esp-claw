#pragma once

/* The HTTP handlers only need the local image validation/probe entry points;
 * the full LLM type stack is irrelevant for this syntax check. */
#include <stddef.h>

#include "cJSON.h"
#include "esp_err.h"

esp_err_t claw_media_validate_web_images(const cJSON *paths,
                                         size_t max_image_bytes,
                                         size_t *out_bytes,
                                         char **out_error_message);
const char *claw_media_local_image_mime(const char *path);
