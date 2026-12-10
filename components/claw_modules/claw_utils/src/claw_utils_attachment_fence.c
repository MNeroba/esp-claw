/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_utils_attachment_fence.h"

#include <string.h>

/* FATFS name lookup is case-insensitive, so a case-only variant can alias the
 * manifest or a tracked file. Fold ASCII only; non-ASCII aliasing is outside
 * this guard and documented as a residual risk. */
static char fence_fold(char value)
{
    return (value >= 'A' && value <= 'Z') ? (char)(value - 'A' + 'a') : value;
}

static bool fence_equals_ci(const char *left, const char *right)
{
    if (!left || !right) return false;
    while (*left && *right) {
        if (fence_fold(*left) != fence_fold(*right)) return false;
        left++;
        right++;
    }
    return *left == *right;
}

static bool fence_starts_with_ci(const char *text, const char *prefix)
{
    if (!text || !prefix) return false;
    while (*prefix) {
        if (!*text || fence_fold(*text) != fence_fold(*prefix)) return false;
        text++;
        prefix++;
    }
    return true;
}

/* candidate lies below ancestor with a component boundary. Both are
 * DATA-relative with a leading '/'. The DATA root itself ("") is an ancestor
 * of everything. */
static bool fence_path_below_ci(const char *candidate, const char *ancestor)
{
    size_t length;

    if (!candidate || !ancestor) return false;
    length = strlen(ancestor);
    if (length == 0 || (length == 1 && ancestor[0] == '/')) return true;
    for (size_t i = 0; i < length; i++) {
        if (!candidate[i] || fence_fold(candidate[i]) != fence_fold(ancestor[i])) {
            return false;
        }
    }
    return candidate[length] == '/';
}

/* Lexically normalize an absolute path: collapse repeated separators, drop
 * "." segments and resolve ".." without touching the filesystem (the DATA
 * volumes configured for this firmware expose no symlinks). Returns false for
 * a relative path, one that escapes above '/', or one that does not fit. */
static bool fence_normalize_absolute(const char *path, char *out, size_t out_size)
{
    const char *cursor;
    size_t out_length = 1;

    if (!path || !out || out_size < 2 || path[0] != '/') return false;
    if (strlen(path) >= out_size) return false;
    out[0] = '/';

    cursor = path;
    while (*cursor) {
        const char *segment;
        size_t segment_length;

        while (*cursor == '/') cursor++;
        if (!*cursor) break;
        segment = cursor;
        while (*cursor && *cursor != '/') cursor++;
        segment_length = (size_t)(cursor - segment);

        if (segment_length == 1 && segment[0] == '.') continue;
        if (segment_length == 2 && segment[0] == '.' && segment[1] == '.') {
            if (out_length <= 1) return false;
            while (out_length > 1 && out[out_length - 1] != '/') out_length--;
            if (out_length > 1) out_length--;
            continue;
        }
        if (out_length > 1) {
            if (out_length + 1 >= out_size) return false;
            out[out_length++] = '/';
        }
        if (out_length + segment_length >= out_size) return false;
        memcpy(out + out_length, segment, segment_length);
        out_length += segment_length;
    }
    out[out_length] = '\0';
    return true;
}

/* Return the DATA-relative tail of an absolute path ("" for the root itself,
 * otherwise starting with '/'), or NULL when the path is outside the root. */
static const char *fence_root_tail(const char *root, const char *absolute)
{
    size_t root_length;

    if (!root || !absolute || root[0] != '/') return NULL;
    if (root[0] == '/' && root[1] == '\0') return absolute;
    root_length = strlen(root);
    if (strncmp(absolute, root, root_length) != 0) return NULL;
    if (absolute[root_length] == '\0') return absolute + root_length;
    if (absolute[root_length] != '/') return NULL;
    return absolute + root_length;
}

static bool fence_is_reserved(const char *relative)
{
    const char *reserved = CLAW_UTILS_ATTACHMENT_FENCE_RESERVED_RELATIVE;
    size_t length = strlen(reserved);

    if (!fence_starts_with_ci(relative, reserved)) return false;
    return relative[length] == '\0' || relative[length] == '.';
}

/* The manifest file (or a transaction/quarantine sibling) lies below relative:
 * covers a recursive delete or rename of the DATA root or a parent directory. */
static bool fence_reserved_below(const char *relative)
{
    const char *reserved = CLAW_UTILS_ATTACHMENT_FENCE_RESERVED_RELATIVE;
    size_t length;

    if (relative[0] == '\0') return true;
    if (relative[0] == '/' && relative[1] == '\0') return true;
    length = strlen(relative);
    if (!fence_starts_with_ci(reserved, relative)) return false;
    return reserved[length] == '/';
}

claw_attachment_mutation_t claw_utils_attachment_fence_check_paths(
    const char *data_root, const char *const *relative_paths, size_t count,
    const char *absolute_path, bool include_descendants)
{
    char normalized[CLAW_UTILS_ATTACHMENT_FENCE_TARGET_MAX];
    const char *tail;

    if (!data_root || data_root[0] != '/' || !absolute_path ||
            absolute_path[0] != '/') {
        return CLAW_ATTACHMENT_MUTATION_UNVERIFIABLE;
    }
    if (!fence_normalize_absolute(absolute_path, normalized, sizeof(normalized))) {
        return CLAW_ATTACHMENT_MUTATION_UNVERIFIABLE;
    }
    tail = fence_root_tail(data_root, normalized);
    if (!tail) return CLAW_ATTACHMENT_MUTATION_ALLOWED;
    if (fence_is_reserved(tail)) return CLAW_ATTACHMENT_MUTATION_RESERVED;

    for (size_t i = 0; i < count; i++) {
        const char *relative = relative_paths ? relative_paths[i] : NULL;

        if (relative && fence_equals_ci(tail, relative)) {
            return CLAW_ATTACHMENT_MUTATION_TRACKED;
        }
    }
    if (!include_descendants) return CLAW_ATTACHMENT_MUTATION_ALLOWED;

    if (fence_reserved_below(tail)) return CLAW_ATTACHMENT_MUTATION_RESERVED;
    for (size_t i = 0; i < count; i++) {
        const char *relative = relative_paths ? relative_paths[i] : NULL;

        if (relative && fence_path_below_ci(relative, tail)) {
            return CLAW_ATTACHMENT_MUTATION_TRACKED;
        }
    }
    return CLAW_ATTACHMENT_MUTATION_ALLOWED;
}
