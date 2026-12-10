#pragma once

/* Only the logical-root surface that cap_files reads at runtime. The host test
 * points CLAW_PATH_DATA at its temporary directory and leaves SYSTEM unset. */
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CLAW_PATH_DATA = 0,
    CLAW_PATH_SYSTEM,
    CLAW_PATH_ROOT_MAX,
} claw_path_root_t;

const char *claw_paths_get(claw_path_root_t root);

#ifdef __cplusplus
}
#endif
