#pragma once

/* Session-history reader used to build Web Chat session titles. */
#include <stddef.h>

#include "cJSON.h"
#include "esp_err.h"

esp_err_t claw_memory_read_session_messages(const char *session_id,
                                            size_t before, size_t limit,
                                            cJSON **out);
