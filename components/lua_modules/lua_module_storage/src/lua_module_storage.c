/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_storage.h"

#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "lauxlib.h"
#include "cap_lua.h"
#include "claw_paths.h"
#include "claw_utils_attachment_fence.h"
#include "claw_utils_attachment_store.h"
#include "claw_utils_file.h"
#include "claw_utils_file_pin.h"
#include "nvs.h"

#define LUA_STORAGE_NVS_NAMESPACE "lua_apps"
#define LUA_STORAGE_SETTING_MAX_SIZE 4096

/* The writable data root is owned by claw_paths; resolve it on each call so the
 * module always sees the current mount point (flash partition or SD card). */
static const char *lua_module_storage_base_path(void)
{
    return claw_paths_get(CLAW_PATH_DATA);
}

/* The fence (transient pins and the durable manifest) only accepts absolute
 * paths shorter than 256 bytes: the pin registry stores at most 255 path bytes
 * and the pure manifest predicate rejects longer targets. Resolve every
 * mutating path into that same bound before consulting either guard. The root
 * bound matches CLAW_ATTACHMENT_MANIFEST_ROOT_MAX; claw_paths itself stores at
 * most 31 path bytes. */
enum {
    LUA_STORAGE_PATH_MAX = 256,
    LUA_STORAGE_ROOT_MAX = 64,
};

typedef struct {
    char root[LUA_STORAGE_ROOT_MAX];
    size_t root_len;
    char path[LUA_STORAGE_PATH_MAX];
    size_t path_len;
} lua_storage_path_t;

/* Lexically normalize an absolute path: collapse repeated separators, drop
 * "." segments and resolve ".." without touching the filesystem. The DATA
 * volumes configured for this firmware expose no symlinks. Return an errno
 * value: EINVAL for a relative path or one that escapes above '/',
 * ENAMETOOLONG when the input or normalized result does not fit. */
static int lua_storage_normalize_absolute(const char *path, char *out,
                                          size_t out_size, size_t *out_len)
{
    size_t length = 1;
    const char *cursor;

    if (!path || !out || out_size < 2 || path[0] != '/') return EINVAL;
    if (strlen(path) >= out_size) return ENAMETOOLONG;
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
            if (length <= 1) return EINVAL;
            while (length > 1 && out[length - 1] != '/') length--;
            if (length > 1) length--;
            continue;
        }
        if (length > 1) {
            if (length + 1 >= out_size) return ENAMETOOLONG;
            out[length++] = '/';
        }
        if (length + segment_length >= out_size) return ENAMETOOLONG;
        memcpy(out + length, segment, segment_length);
        length += segment_length;
    }
    out[length] = '\0';
    if (out_len) *out_len = length;
    return 0;
}

/* Normalize the configured DATA root. A missing or unusable root fails closed
 * (ENODEV) instead of treating a relative path as an absolute one. */
static int lua_storage_normalized_root(char *out, size_t out_size,
                                       size_t *out_len)
{
    const char *root = lua_module_storage_base_path();

    if (!root || !root[0] || strchr(root, '\\')) return ENODEV;
    return lua_storage_normalize_absolute(root, out, out_size, out_len);
}

static bool lua_storage_path_within_root(const char *root, size_t root_len,
                                         const char *path, size_t path_len)
{
    if (path_len < root_len || memcmp(root, path, root_len) != 0) return false;
    if (path_len == root_len) return true;
    return root_len == 1 || path[root_len] == '/';
}

/* Append a DATA-relative path to the already-normalized root. ".." may not pop
 * the root itself, so a relative path cannot leave DATA and come back through
 * a different spelling. */
static int lua_storage_append_relative(const char *path, char *out,
                                       size_t out_size, size_t start,
                                       size_t *out_len)
{
    size_t length = start;
    const char *cursor = path;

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
            if (length <= start) return EINVAL;
            while (length > start && out[length - 1] != '/') length--;
            if (length > start) length--;
            continue;
        }
        if (length == 0 || out[length - 1] != '/') {
            if (length + 1 >= out_size) return ENAMETOOLONG;
            out[length++] = '/';
        }
        if (length + segment_length >= out_size) return ENAMETOOLONG;
        memcpy(out + length, segment, segment_length);
        length += segment_length;
    }
    out[length] = '\0';
    if (out_len) *out_len = length;
    return 0;
}

/* Resolve a Lua-supplied path to the canonical absolute path the fence and the
 * filesystem operation must share. Relative paths are anchored at DATA;
 * absolute paths must already resolve below DATA. The DATA root itself is not
 * a mutable target. Backslashes are rejected because some FAT path layers
 * accept them as separators. */
static int lua_storage_resolve_path(const char *path, lua_storage_path_t *out)
{
    char root[LUA_STORAGE_ROOT_MAX];
    size_t root_len = 0;
    size_t length = 0;
    int error;

    if (!path || !out) return EINVAL;
    if (strlen(path) >= sizeof(out->path)) return ENAMETOOLONG;
    if (strchr(path, '\\')) return EINVAL;
    error = lua_storage_normalized_root(root, sizeof(root), &root_len);
    if (error) return error;

    if (path[0] == '/') {
        error = lua_storage_normalize_absolute(path, out->path,
                                               sizeof(out->path), &length);
        if (error) return error;
        if (!lua_storage_path_within_root(root, root_len, out->path, length)) {
            return EINVAL;
        }
    } else {
        if (root_len + 1 > sizeof(out->path)) return ENAMETOOLONG;
        memcpy(out->path, root, root_len + 1);
        length = root_len;
        error = lua_storage_append_relative(path, out->path,
                                            sizeof(out->path), root_len,
                                            &length);
        if (error) return error;
    }
    if (length == root_len) return EINVAL;
    memcpy(out->root, root, root_len + 1);
    out->root_len = root_len;
    out->path_len = length;
    return 0;
}

static const char *lua_storage_resolve_reason(int error)
{
    switch (error) {
    case ENODEV: return "storage root is not configured";
    case ENAMETOOLONG: return "path is too long";
    case EINVAL: return "path must resolve to a DATA descendant";
    default: return strerror(error);
    }
}

static int lua_storage_refuse(lua_State *L, const char *operation,
                              const char *path, int error)
{
    return luaL_error(L, "%s refused: %s: %s", operation,
                      lua_storage_resolve_reason(error), path);
}

/* Validate a path argument as a Lua string of the exact length. The explicit
 * length check rejects an embedded NUL instead of silently truncating. */
static const char *lua_storage_check_path_arg(lua_State *L, int index)
{
    size_t length = 0;
    const char *path = luaL_checklstring(L, index, &length);

    luaL_argcheck(L, strlen(path) == length, index, "path contains a NUL byte");
    return path;
}

/* Absolute DATA paths can be checked against the transient attachment pin
 * registry. Callers must resolve the path first: a relative path is not a
 * fence input. */
static bool lua_storage_path_pinned(const lua_storage_path_t *path,
                                    bool descendants)
{
    return claw_utils_file_pin_check_mutation(path->path, descendants) != ESP_OK;
}

/* Durable manifest records and the manifest self-paths are fenced through the
 * process-wide attachment store. The pure predicate also protects the manifest
 * file/quarantine/transaction names while the store is closed, which is why a
 * resolved root is required even when no manifest is open. */
static bool lua_storage_path_is_manifest_protected(
    const lua_storage_path_t *path, bool descendants)
{
    if (claw_attachment_store_check_mutation_absolute(path->path, descendants) !=
            ESP_OK) {
        return true;
    }
    return claw_utils_attachment_fence_check_paths(
               path->root, NULL, 0, path->path, descendants) !=
           CLAW_ATTACHMENT_MUTATION_ALLOWED;
}

static int lua_module_storage_get_root_dir(lua_State *L)
{
    const char *base_path = lua_module_storage_base_path();

    if (!base_path || !base_path[0]) {
        return luaL_error(L, "storage root is not configured");
    }
    lua_pushstring(L, base_path);
    return 1;
}

static const char *lua_module_storage_stat_type(mode_t mode)
{
    if (S_ISDIR(mode)) {
        return "dir";
    }
    if (S_ISREG(mode)) {
        return "file";
    }
    return "other";
}

static void lua_module_storage_push_stat_table(lua_State *L, const char *name, const struct stat *st)
{
    lua_newtable(L);
    if (name) {
        lua_pushstring(L, name);
        lua_setfield(L, -2, "name");
    }
    lua_pushstring(L, lua_module_storage_stat_type(st->st_mode));
    lua_setfield(L, -2, "type");
    lua_pushinteger(L, (lua_Integer)st->st_size);
    lua_setfield(L, -2, "size");
    lua_pushinteger(L, (lua_Integer)st->st_mtime);
    lua_setfield(L, -2, "mtime");
    lua_pushinteger(L, (lua_Integer)st->st_mode);
    lua_setfield(L, -2, "mode");
}

static int lua_module_storage_join_path(lua_State *L)
{
    int argc = lua_gettop(L);
    luaL_Buffer buf;
    bool wrote = false;
    bool ends_with_slash = false;

    luaL_buffinit(L, &buf);

    for (int i = 1; i <= argc; i++) {
        size_t len = 0;
        size_t start = 0;
        size_t end = 0;
        const char *part = luaL_checklstring(L, i, &len);

        if (len == 0) {
            continue;
        }

        end = len;
        if (wrote) {
            while (start < end && part[start] == '/') {
                start++;
            }
        }
        while (end > start + 1 && part[end - 1] == '/') {
            end--;
        }
        if (end <= start) {
            continue;
        }

        if (wrote && !ends_with_slash) {
            luaL_addchar(&buf, '/');
        }
        luaL_addlstring(&buf, part + start, end - start);
        wrote = true;
        ends_with_slash = part[end - 1] == '/';
    }

    luaL_pushresult(&buf);
    return 1;
}

static int lua_module_storage_exists(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    struct stat st;

    lua_pushboolean(L, stat(path, &st) == 0);
    return 1;
}

static const char *storage_error_code(int error)
{
    switch (error) {
    case ENOENT: return "ENOENT";
    case ENOTDIR: return "ENOTDIR";
    case EACCES: return "EACCES";
    case EPERM: return "EPERM";
    case EIO: return "EIO";
    case ENOSPC: return "ENOSPC";
    case ENOTEMPTY: return "ENOTEMPTY";
    case EEXIST: return "EEXIST";
    case ENOMEM: return "ENOMEM";
    case EINVAL: return "EINVAL";
    case ELOOP: return "ELOOP";
    case ENAMETOOLONG: return "ENAMETOOLONG";
    case ENODEV: return "ENODEV";
    case EROFS: return "EROFS";
    case EBUSY: return "EBUSY";
    default: return "UNKNOWN";
    }
}

static void storage_push_error(lua_State *L, const char *operation, const char *path, int error)
{
    lua_newtable(L);
    lua_pushstring(L, storage_error_code(error));
    lua_setfield(L, -2, "code");
    lua_pushinteger(L, error);
    lua_setfield(L, -2, "errno");
    lua_pushstring(L, path);
    lua_setfield(L, -2, "path");
    lua_pushstring(L, operation);
    lua_setfield(L, -2, "operation");
    lua_pushfstring(L, "storage.%s failed for %s: %s", operation, path, strerror(error));
    lua_setfield(L, -2, "message");
}

static int lua_module_storage_stat(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    struct stat st;

    if (stat(path, &st) != 0) {
        const int error = errno;
        lua_pushnil(L);
        lua_pushfstring(L, "stat failed for %s: %s", path, strerror(error));
        storage_push_error(L, "stat", path, error);
        return 3;
    }

    lua_module_storage_push_stat_table(L, NULL, &st);
    return 1;
}

static int lua_module_storage_mkdir(lua_State *L)
{
    const char *path = lua_storage_check_path_arg(L, 1);
    lua_storage_path_t *resolved = lua_newuserdata(L, sizeof(*resolved));
    int error = lua_storage_resolve_path(path, resolved);

    if (error) return lua_storage_refuse(L, "mkdir", path, error);
    if (lua_storage_path_pinned(resolved, false)) {
        return luaL_error(L, "mkdir refused for pinned path: %s", path);
    }
    if (lua_storage_path_is_manifest_protected(resolved, false)) {
        return luaL_error(L,
                          "mkdir refused: path conflicts with the attachment manifest: %s",
                          path);
    }
    if (mkdir(resolved->path, 0755) != 0 && errno != EEXIST) {
        return luaL_error(L, "mkdir failed for %s", path);
    }

    lua_pushboolean(L, 1);
    return 1;
}

static int lua_module_storage_write_file(lua_State *L)
{
    const char *path = lua_storage_check_path_arg(L, 1);
    size_t content_len = 0;
    const char *content = luaL_checklstring(L, 2, &content_len);
    lua_storage_path_t *resolved = lua_newuserdata(L, sizeof(*resolved));
    int error = lua_storage_resolve_path(path, resolved);

    if (error) return lua_storage_refuse(L, "write", path, error);
    if (lua_storage_path_pinned(resolved, false)) {
        return luaL_error(L, "write refused for pinned path: %s", path);
    }
    if (lua_storage_path_is_manifest_protected(resolved, false)) {
        return luaL_error(L,
                          "write refused: path conflicts with the attachment manifest: %s",
                          path);
    }
    esp_err_t err = claw_utils_file_write_atomic(resolved->path, content,
                                                 content_len);
    if (err != ESP_OK) {
        return luaL_error(L, "write not confirmed for %s (%s); check destination and recovery files before retrying",
                          path, esp_err_to_name(err));
    }

    lua_pushboolean(L, 1);
    return 1;
}

static int lua_module_storage_read_file(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    FILE *file = NULL;
    long size = 0;
    char *buf = NULL;

    file = fopen(path, "rb");
    if (!file) {
        return luaL_error(L, "cannot open file for reading: %s", path);
    }

    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return luaL_error(L, "seek failed for %s", path);
    }

    size = ftell(file);
    if (size < 0) {
        fclose(file);
        return luaL_error(L, "tell failed for %s", path);
    }

    if (fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return luaL_error(L, "seek failed for %s", path);
    }

    buf = calloc(1, (size_t)size + 1);
    if (!buf) {
        fclose(file);
        return luaL_error(L, "failed to allocate read buffer");
    }

    if (size > 0 && fread(buf, 1, (size_t)size, file) != (size_t)size) {
        free(buf);
        fclose(file);
        return luaL_error(L, "read failed for %s", path);
    }

    fclose(file);
    lua_pushlstring(L, buf, (size_t)size);
    free(buf);
    return 1;
}

static int lua_module_storage_listdir(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    DIR *dir = NULL;
    struct dirent *entry = NULL;
    int index = 1;

    dir = opendir(path);
    if (!dir) {
        return luaL_error(L, "opendir failed for %s: %s", path, strerror(errno));
    }

    lua_newtable(L);
    while ((entry = readdir(dir)) != NULL) {
        size_t path_len = strlen(path);
        size_t name_len = strlen(entry->d_name);
        size_t full_len = path_len + 1 + name_len + 1;
        char *full_path = NULL;
        struct stat st;

        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        full_path = malloc(full_len);
        if (!full_path) {
            closedir(dir);
            return luaL_error(L, "failed to allocate listdir path buffer");
        }

        if (path_len > 0 && path[path_len - 1] == '/') {
            snprintf(full_path, full_len, "%s%s", path, entry->d_name);
        } else {
            snprintf(full_path, full_len, "%s/%s", path, entry->d_name);
        }

        if (stat(full_path, &st) == 0) {
            lua_module_storage_push_stat_table(L, entry->d_name, &st);
        } else {
            lua_newtable(L);
            lua_pushstring(L, entry->d_name);
            lua_setfield(L, -2, "name");
            lua_pushstring(L, "unknown");
            lua_setfield(L, -2, "type");
        }
        lua_rawseti(L, -2, index++);
        free(full_path);
    }

    closedir(dir);
    return 1;
}

static int lua_module_storage_remove(lua_State *L)
{
    const char *path = lua_storage_check_path_arg(L, 1);
    lua_storage_path_t *resolved = lua_newuserdata(L, sizeof(*resolved));
    int error = lua_storage_resolve_path(path, resolved);

    if (error) return lua_storage_refuse(L, "remove", path, error);
    if (lua_storage_path_pinned(resolved, true)) {
        return luaL_error(L, "remove refused for pinned path: %s", path);
    }
    if (lua_storage_path_is_manifest_protected(resolved, true)) {
        return luaL_error(L,
                          "remove refused: path conflicts with the attachment manifest: %s",
                          path);
    }
    /* ESP-IDF remove() may only unlink; directories require rmdir(). */
    int result = unlink(resolved->path);
    if (result != 0 && errno == EISDIR) {
        result = rmdir(resolved->path);
    }
    if (result != 0) {
        const int remove_error = errno;
        return luaL_error(L, "remove failed for %s: %s", path,
                          strerror(remove_error));
    }

    lua_pushboolean(L, 1);
    return 1;
}

enum { STORAGE_TREE_DEPTH_MAX = 16 };

static int storage_tree_stat(const char *path, struct stat *st)
{
#ifdef ESP_PLATFORM
    /* ESP-IDF FATFS and LittleFS do not support symbolic links. */
    return stat(path, st);
#else
    return lstat(path, st);
#endif
}

static int storage_remove_tree(lua_storage_path_t *tree, unsigned depth)
{
    struct stat st;
    if (storage_tree_stat(tree->path, &st) != 0) return errno == ENOENT ? 0 : errno;
    if (!S_ISDIR(st.st_mode)) return unlink(tree->path) == 0 || errno == ENOENT ? 0 : errno;
    if (depth >= STORAGE_TREE_DEPTH_MAX) return ELOOP;

    DIR *dir = opendir(tree->path);
    if (!dir) return errno;
    size_t parent_len = strlen(tree->path);
    int error = 0;
    while (!error) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) { error = errno; break; }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        size_t name_len = strlen(entry->d_name);
        if (parent_len + name_len + 2 > sizeof(tree->path)) { error = ENAMETOOLONG; break; }
        tree->path[parent_len] = '/';
        memcpy(tree->path + parent_len + 1, entry->d_name, name_len + 1);
        error = storage_remove_tree(tree, depth + 1);
        /* Retain the failing child's path for diagnostics. */
        if (!error) tree->path[parent_len] = '\0';
    }
    if (closedir(dir) != 0 && !error) error = errno;
    if (!error && rmdir(tree->path) != 0 && errno != ENOENT) error = errno;
    return error;
}

static int lua_module_storage_remove_tree(lua_State *L)
{
    const char *path = lua_storage_check_path_arg(L, 1);
    /* Lua owns the recursively mutated buffer even if an error table raises. */
    lua_storage_path_t *tree = lua_newuserdata(L, sizeof(*tree));
    int error = lua_storage_resolve_path(path, tree);

    if (error) {
        lua_pushnil(L);
        storage_push_error(L, "remove_tree", path, error);
        return 2;
    }
    bool missing_parent = false;
    /* Reject symlink ancestors before walking; callers must own the tree
     * exclusively. The resolved path is normalized, so only real ancestor
     * components are inspected. */
    for (size_t i = tree->root_len + 1; i < tree->path_len; i++) {
        if (tree->path[i] != '/') continue;
        tree->path[i] = '\0';
        struct stat st;
        if (storage_tree_stat(tree->path, &st) != 0) {
            error = errno;
            missing_parent = error == ENOENT;
        } else if (!S_ISDIR(st.st_mode)) error = ENOTDIR;
        if (error) break;
        tree->path[i] = '/';
    }
    if (!error && lua_storage_path_pinned(tree, true)) {
        return luaL_error(L, "remove_tree refused for pinned path: %s", tree->path);
    }
    if (!error && lua_storage_path_is_manifest_protected(tree, true)) {
        return luaL_error(L,
                          "remove_tree refused: path conflicts with the attachment manifest: %s",
                          tree->path);
    }
    if (!error) error = storage_remove_tree(tree, 0);
    if (error && !missing_parent) {
        lua_pushnil(L);
        storage_push_error(L, "remove_tree", tree->path, error);
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_module_storage_rename(lua_State *L)
{
    const char *old_path = lua_storage_check_path_arg(L, 1);
    const char *new_path = lua_storage_check_path_arg(L, 2);
    lua_storage_path_t *old_resolved = lua_newuserdata(L, sizeof(*old_resolved));
    lua_storage_path_t *new_resolved = lua_newuserdata(L, sizeof(*new_resolved));
    int error = lua_storage_resolve_path(old_path, old_resolved);

    if (error) return lua_storage_refuse(L, "rename", old_path, error);
    error = lua_storage_resolve_path(new_path, new_resolved);
    if (error) return lua_storage_refuse(L, "rename", new_path, error);

    if (lua_storage_path_pinned(old_resolved, true) ||
            lua_storage_path_pinned(new_resolved, true)) {
        return luaL_error(L, "rename refused for pinned path: %s -> %s", old_path, new_path);
    }
    if (lua_storage_path_is_manifest_protected(old_resolved, true) ||
            lua_storage_path_is_manifest_protected(new_resolved, true)) {
        return luaL_error(L,
                          "rename refused: path conflicts with the attachment manifest: %s -> %s",
                          old_path, new_path);
    }
    if (rename(old_resolved->path, new_resolved->path) != 0) {
        return luaL_error(L, "rename failed from %s to %s: %s", old_path,
                          new_path, strerror(errno));
    }

    lua_pushboolean(L, 1);
    return 1;
}

static int lua_module_storage_get_free_space(lua_State *L)
{
    const char *base_path = lua_module_storage_base_path();
    uint64_t total = 0;
    uint64_t free_bytes = 0;

    if (!base_path || !base_path[0]) {
        return luaL_error(L, "storage root is not configured");
    }

    /* Use the DATA backend registered by the application. */
    esp_err_t err = claw_paths_get_space(CLAW_PATH_DATA, &total, &free_bytes);

    if (err != ESP_OK) {
        return luaL_error(L, "failed to query storage free space: %s", esp_err_to_name(err));
    }

    lua_newtable(L);
    lua_pushinteger(L, (lua_Integer)total);
    lua_setfield(L, -2, "total");
    lua_pushinteger(L, (lua_Integer)free_bytes);
    lua_setfield(L, -2, "free");
    lua_pushinteger(L, (lua_Integer)(total - free_bytes));
    lua_setfield(L, -2, "used");
    return 1;
}

static const char *lua_module_storage_check_setting_key(lua_State *L)
{
    size_t len = 0;
    const char *key = luaL_checklstring(L, 1, &len);

    luaL_argcheck(L, len > 0 && len <= 15 && strlen(key) == len, 1, "setting key must be 1-15 bytes without NUL");
    return key;
}

static int lua_module_storage_get_app_setting(lua_State *L)
{
    const char *key = lua_module_storage_check_setting_key(L);
    nvs_handle_t handle;
    esp_err_t err = nvs_open(LUA_STORAGE_NVS_NAMESPACE, NVS_READONLY, &handle);

    if (err == ESP_ERR_NVS_NOT_FOUND) {
        if (lua_gettop(L) >= 2) lua_pushvalue(L, 2); else lua_pushnil(L);
        return 1;
    }
    if (err != ESP_OK) return luaL_error(L, "nvs_open failed: %s", esp_err_to_name(err));

    size_t size = 0;
    err = nvs_get_str(handle, key, NULL, &size);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(handle);
        if (lua_gettop(L) >= 2) lua_pushvalue(L, 2); else lua_pushnil(L);
        return 1;
    }
    if (err != ESP_OK || size == 0 || size > LUA_STORAGE_SETTING_MAX_SIZE) {
        nvs_close(handle);
        return luaL_error(L, "nvs_get_str(%s) failed: %s", key, err == ESP_OK ? "invalid size" : esp_err_to_name(err));
    }

    char *value = malloc(size);
    if (!value) {
        nvs_close(handle);
        return luaL_error(L, "setting allocation failed");
    }
    err = nvs_get_str(handle, key, value, &size);
    nvs_close(handle);
    if (err != ESP_OK) {
        free(value);
        return luaL_error(L, "nvs_get_str(%s) failed: %s", key, esp_err_to_name(err));
    }
    lua_pushlstring(L, value, size - 1);
    free(value);
    return 1;
}

static int lua_module_storage_set_app_setting(lua_State *L)
{
    const char *key = lua_module_storage_check_setting_key(L);
    size_t len = 0;
    const char *value = luaL_checklstring(L, 2, &len);
    luaL_argcheck(L, len < LUA_STORAGE_SETTING_MAX_SIZE && strlen(value) == len, 2, "setting value must be under 4096 bytes without NUL");

    nvs_handle_t handle;
    esp_err_t err = nvs_open(LUA_STORAGE_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return luaL_error(L, "nvs_open failed: %s", esp_err_to_name(err));
    err = nvs_set_str(handle, key, value);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err != ESP_OK) return luaL_error(L, "nvs_set_str(%s) failed: %s", key, esp_err_to_name(err));
    lua_pushboolean(L, 1);
    return 1;
}

int luaopen_storage(lua_State *L)
{
    lua_newtable(L);
    lua_pushcfunction(L, lua_module_storage_get_root_dir);
    lua_setfield(L, -2, "get_root_dir");
    lua_pushcfunction(L, lua_module_storage_join_path);
    lua_setfield(L, -2, "join_path");
    lua_pushcfunction(L, lua_module_storage_exists);
    lua_setfield(L, -2, "exists");
    lua_pushcfunction(L, lua_module_storage_stat);
    lua_setfield(L, -2, "stat");
    lua_pushcfunction(L, lua_module_storage_mkdir);
    lua_setfield(L, -2, "mkdir");
    lua_pushcfunction(L, lua_module_storage_write_file);
    lua_setfield(L, -2, "write_file");
    lua_pushcfunction(L, lua_module_storage_read_file);
    lua_setfield(L, -2, "read_file");
    lua_pushcfunction(L, lua_module_storage_listdir);
    lua_setfield(L, -2, "listdir");
    lua_pushcfunction(L, lua_module_storage_remove);
    lua_setfield(L, -2, "remove");
    lua_pushcfunction(L, lua_module_storage_remove_tree);
    lua_setfield(L, -2, "remove_tree");
    lua_pushcfunction(L, lua_module_storage_rename);
    lua_setfield(L, -2, "rename");
    lua_pushcfunction(L, lua_module_storage_get_free_space);
    lua_setfield(L, -2, "get_free_space");
    lua_pushcfunction(L, lua_module_storage_get_app_setting);
    lua_setfield(L, -2, "get_app_setting");
    lua_pushcfunction(L, lua_module_storage_set_app_setting);
    lua_setfield(L, -2, "set_app_setting");
    return 1;
}

esp_err_t lua_module_storage_register(void)
{
    return cap_lua_register_module("storage", luaopen_storage);
}
