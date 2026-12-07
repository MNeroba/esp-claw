/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "claw_version.h"

#include <string.h>

#define CLAW_STRINGIFY_INNER(x) #x
#define CLAW_STRINGIFY(x) CLAW_STRINGIFY_INNER(x)

#ifndef CLAW_GIT_VERSION
#define CLAW_GIT_VERSION "unknown"
#endif
#ifndef CLAW_GIT_COMMIT
#define CLAW_GIT_COMMIT "unknown"
#endif

/* The CMake build runs `git describe --always --tags --dirty`, which appends this
 * suffix when the working tree is dirty. */
#define CLAW_GIT_DIRTY_SUFFIX "-dirty"

const char *claw_get_version(void)
{
    return CLAW_STRINGIFY(CLAW_VERSION_MAJOR) "." CLAW_STRINGIFY(CLAW_VERSION_MINOR) "." CLAW_STRINGIFY(CLAW_VERSION_PATCH);
}

const char *claw_get_git_version(void)
{
    return CLAW_GIT_VERSION;
}

bool claw_get_git_dirty(void)
{
    static int8_t dirty = -1;
    size_t version_len;
    size_t suffix_len;

    if (dirty < 0) {
        version_len = strlen(CLAW_GIT_VERSION);
        suffix_len = strlen(CLAW_GIT_DIRTY_SUFFIX);
        dirty = (version_len >= suffix_len &&
                 strcmp(CLAW_GIT_VERSION + version_len - suffix_len, CLAW_GIT_DIRTY_SUFFIX) == 0) ? 1 : 0;
    }
    return dirty == 1;
}

const char *claw_get_git_commit(void)
{
    return CLAW_GIT_COMMIT;
}
