/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#define CLAW_WEB_IMAGE_PREFIX "/inbox/webim/"
#define CLAW_WEB_IMAGE_MAX_LEAF 180U
#define CLAW_WEB_IMAGE_MAX_COUNT 4U
#define CLAW_WEB_IMAGE_MAX_BYTES (512U * 1024U)
#define CLAW_WEB_IMAGE_MAX_TOTAL_BYTES (512U * 1024U)

/* Web Chat uploads use a single sanitized filename, not an arbitrary path. */
static inline bool claw_web_image_relative_path_valid(const char *path)
{
    if (!path || strncmp(path, CLAW_WEB_IMAGE_PREFIX,
                        sizeof(CLAW_WEB_IMAGE_PREFIX) - 1) != 0) return false;
    const char *leaf = path + sizeof(CLAW_WEB_IMAGE_PREFIX) - 1;
    size_t len = strlen(leaf);
    if (!len || len > CLAW_WEB_IMAGE_MAX_LEAF || leaf[0] == '.' ||
            strstr(leaf, "..")) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char ch = (unsigned char)leaf[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
              (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '.')) return false;
    }
    return true;
}
