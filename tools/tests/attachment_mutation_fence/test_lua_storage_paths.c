/*
 * Host regression for Lua storage path resolution and mutation fencing
 * (STO-03 follow-up).
 *
 * Compiles the real lua_module_storage.c, the real attachment store/manifest,
 * the transient pin registry, the staged file writer and the repository's
 * vendored Lua 5.4 sources. A private temporary DATA root is the only writable
 * filesystem; Lua scripts drive the production storage functions through a
 * real lua_State. Only ESP-IDF/NVS/FreeRTOS surfaces are host adapters.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "claw_paths.h"
#include "claw_utils_attachment_store.h"
#include "claw_utils_file_pin.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
#include "lua_module_storage.h"
#include "nvs.h"

#define TEST_PATH_MAX 1200

static char s_base[TEST_PATH_MAX];
static char s_root[TEST_PATH_MAX];

const char *esp_err_to_name(esp_err_t err)
{
    switch (err) {
    case ESP_OK: return "ESP_OK";
    case ESP_FAIL: return "ESP_FAIL";
    case ESP_ERR_NO_MEM: return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG: return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE: return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_INVALID_SIZE: return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_NOT_FOUND: return "ESP_ERR_NOT_FOUND";
    case ESP_ERR_NVS_NOT_FOUND: return "ESP_ERR_NVS_NOT_FOUND";
    default: return "ESP_ERROR";
    }
}

void host_log_noop(const char *tag, const char *format, ...)
{
    (void)tag;
    (void)format;
}

const char *claw_paths_get(claw_path_root_t root)
{
    return root == CLAW_PATH_DATA ? s_root : NULL;
}

esp_err_t claw_paths_get_space(claw_path_root_t root, uint64_t *total_bytes,
                               uint64_t *free_bytes)
{
    (void)root;
    (void)total_bytes;
    (void)free_bytes;
    return ESP_ERR_INVALID_STATE;
}

esp_err_t cap_lua_register_module(const char *name, lua_CFunction function)
{
    (void)name;
    (void)function;
    return ESP_OK;
}

/* The settings API is not exercised by this suite. */
esp_err_t nvs_open(const char *namespace_name, nvs_open_mode_t open_mode,
                   nvs_handle_t *out_handle)
{
    (void)namespace_name;
    (void)open_mode;
    (void)out_handle;
    return ESP_ERR_NVS_NOT_FOUND;
}

void nvs_close(nvs_handle_t handle)
{
    (void)handle;
}

esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *out_value,
                      size_t *length)
{
    (void)handle;
    (void)key;
    (void)out_value;
    (void)length;
    return ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_set_str(nvs_handle_t handle, const char *key, const char *value)
{
    (void)handle;
    (void)key;
    (void)value;
    return ESP_FAIL;
}

esp_err_t nvs_commit(nvs_handle_t handle)
{
    (void)handle;
    return ESP_FAIL;
}

/* --- FreeRTOS recursive mutex ------------------------------------------- */

struct host_recursive_semaphore {
    pthread_mutex_t mutex;
};

SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void)
{
    struct host_recursive_semaphore *semaphore = calloc(1, sizeof(*semaphore));
    pthread_mutexattr_t attributes;

    assert(semaphore);
    assert(pthread_mutexattr_init(&attributes) == 0);
    assert(pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE) == 0);
    assert(pthread_mutex_init(&semaphore->mutex, &attributes) == 0);
    assert(pthread_mutexattr_destroy(&attributes) == 0);
    return semaphore;
}

BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t semaphore,
                                   TickType_t ticks_to_wait)
{
    (void)ticks_to_wait;
    return pthread_mutex_lock(&semaphore->mutex) == 0 ? 1 : 0;
}

BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t semaphore)
{
    return pthread_mutex_unlock(&semaphore->mutex) == 0 ? 1 : 0;
}

/* --- filesystem helpers ------------------------------------------------- */

static void join(char *out, size_t out_size, const char *relative)
{
    int written = snprintf(out, out_size, "%s%s", s_root, relative);

    assert(written > 0 && (size_t)written < out_size);
}

static void make_dirs(const char *path)
{
    char buffer[TEST_PATH_MAX];

    assert(snprintf(buffer, sizeof(buffer), "%s", path) > 0);
    for (char *cursor = buffer + 1; ; cursor++) {
        if (*cursor == '/' || *cursor == '\0') {
            char saved = *cursor;

            *cursor = '\0';
            if (mkdir(buffer, 0775) != 0) assert(errno == EEXIST);
            *cursor = saved;
            if (!saved) break;
        }
    }
}

static void put_bytes(const char *path, const void *bytes, size_t size)
{
    FILE *file = fopen(path, "wb");

    assert(file);
    assert(fwrite(bytes, 1, size, file) == size);
    assert(fclose(file) == 0);
}

static void expect_bytes(const char *path, const void *bytes, size_t size)
{
    unsigned char buffer[4096];
    size_t offset = 0;
    FILE *file = fopen(path, "rb");

    assert(file);
    for (;;) {
        size_t read = fread(buffer, 1, sizeof(buffer), file);

        assert(read <= size - offset);
        assert(memcmp(buffer, (const unsigned char *)bytes + offset, read) == 0);
        offset += read;
        if (read < sizeof(buffer)) break;
    }
    assert(!ferror(file));
    assert(offset == size);
    assert(fclose(file) == 0);
}

static bool exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

static char *read_bytes(const char *path, size_t *out_size)
{
    FILE *file = fopen(path, "rb");
    long size;
    char *buffer;

    assert(file);
    assert(fseek(file, 0, SEEK_END) == 0);
    size = ftell(file);
    assert(size >= 0);
    assert(fseek(file, 0, SEEK_SET) == 0);
    buffer = malloc((size_t)size + 1);
    assert(buffer);
    assert(fread(buffer, 1, (size_t)size, file) == (size_t)size);
    assert(fclose(file) == 0);
    buffer[size] = '\0';
    if (out_size) *out_size = (size_t)size;
    return buffer;
}

/* --- Lua helpers -------------------------------------------------------- */

static lua_State *new_lua(void)
{
    lua_State *L = luaL_newstate();

    assert(L);
    luaL_openlibs(L);
    lua_settop(L, 0);
    luaopen_storage(L);
    lua_setglobal(L, "storage");
    return L;
}

static void lua_run(lua_State *L, const char *code, bool expect_error,
                    bool require_refused)
{
    int status;

    lua_settop(L, 0);
    status = luaL_dostring(L, code);
    if (expect_error) {
        const char *message;

        assert(status != LUA_OK);
        message = lua_tostring(L, -1);
        assert(message);
        if (require_refused) assert(strstr(message, "refused") != NULL);
    } else if (status != LUA_OK) {
        fprintf(stderr, "Lua failed: %s\n", lua_tostring(L, -1));
        assert(0);
    }
    lua_settop(L, 0);
}

static void lua_ok(lua_State *L, const char *code)
{
    lua_run(L, code, false, false);
}

static void lua_refused(lua_State *L, const char *code)
{
    lua_run(L, code, true, true);
}

static void lua_any_error(lua_State *L, const char *code)
{
    lua_run(L, code, true, false);
}

static void lua_refused_with(lua_State *L, const char *code, const char *needle)
{
    int status;

    lua_settop(L, 0);
    status = luaL_dostring(L, code);
    assert(status != LUA_OK);
    const char *message = lua_tostring(L, -1);
    assert(message && strstr(message, "refused") && strstr(message, needle));
    lua_settop(L, 0);
}

static void lua_okf(lua_State *L, const char *format, ...)
{
    char code[4096];
    va_list arguments;

    va_start(arguments, format);
    vsnprintf(code, sizeof(code), format, arguments);
    va_end(arguments);
    lua_ok(L, code);
}

static void lua_refusedf(lua_State *L, const char *format, ...)
{
    char code[4096];
    va_list arguments;

    va_start(arguments, format);
    vsnprintf(code, sizeof(code), format, arguments);
    va_end(arguments);
    lua_refused(L, code);
}

static void expect_remove_tree_error(lua_State *L, const char *path,
                                     const char *code)
{
    lua_okf(L,
            "local ok, err = storage.remove_tree('%s')\n"
            "assert(ok == nil and type(err) == 'table' and err.code == '%s')\n"
            "assert(type(err.errno) == 'number' and err.operation == 'remove_tree')\n"
            "assert(type(err.path) == 'string' and type(err.message) == 'string')",
            path, code);
}

/* --- tests -------------------------------------------------------------- */

static void test_root_unset(void)
{
    lua_State *L = new_lua();

    s_root[0] = '\0';
    lua_refused(L, "storage.write_file('x', 'y')");
    lua_refused(L, "storage.mkdir('x')");
    lua_refused(L, "storage.remove('x')");
    lua_refused(L, "storage.rename('x', 'y')");
    lua_ok(L,
           "local ok, err = storage.remove_tree('x')\n"
           "assert(ok == nil and type(err) == 'table' and err.code == 'ENODEV')");
    lua_close(L);
    snprintf(s_root, sizeof(s_root), "%s/data", s_base);
    make_dirs(s_root);
    puts("PASS: unset DATA root fails closed for every mutator");
}

static void test_relative_and_absolute(lua_State *L)
{
    char absolute[TEST_PATH_MAX];
    static const unsigned char binary[] = {0x00, 0x01, 0x02, 0xff, 0xfe, 0x00, 0x7f};
    char binary_code[128];

    lua_ok(L, "assert(storage.mkdir('scratch'))");
    lua_ok(L, "assert(storage.mkdir('trailing/'))");
    join(absolute, sizeof(absolute), "/trailing");
    assert(exists(absolute));
    lua_ok(L, "assert(storage.remove_tree('trailing/'))");
    assert(!exists(absolute));
    lua_ok(L, "assert(storage.mkdir('scratch//nested'))");
    lua_ok(L, "assert(storage.mkdir('scratch/nested/./sub'))");
    lua_ok(L, "assert(storage.write_file('scratch//nested/./sub/../file.txt', 'relative-bytes'))");
    join(absolute, sizeof(absolute), "/scratch/nested/file.txt");
    expect_bytes(absolute, "relative-bytes", strlen("relative-bytes"));

    join(absolute, sizeof(absolute), "/absolute.txt");
    lua_okf(L, "assert(storage.write_file('%s', 'absolute-bytes'))", absolute);
    expect_bytes(absolute, "absolute-bytes", strlen("absolute-bytes"));

    lua_ok(L, "assert(storage.rename('scratch/nested/./file.txt', 'scratch//nested//renamed.txt'))");
    join(absolute, sizeof(absolute), "/scratch/nested/renamed.txt");
    expect_bytes(absolute, "relative-bytes", strlen("relative-bytes"));
    join(absolute, sizeof(absolute), "/scratch/nested/file.txt");
    assert(!exists(absolute));

    join(absolute, sizeof(absolute), "/absolute.txt");
    lua_okf(L, "assert(storage.rename('%s', 'absolute-renamed.txt'))", absolute);
    join(absolute, sizeof(absolute), "/absolute-renamed.txt");
    expect_bytes(absolute, "absolute-bytes", strlen("absolute-bytes"));
    join(absolute, sizeof(absolute), "/absolute.txt");
    assert(!exists(absolute));

    lua_ok(L, "assert(storage.remove('scratch/nested/renamed.txt'))");
    lua_ok(L, "assert(storage.remove('absolute-renamed.txt'))");
    lua_ok(L, "assert(storage.remove_tree('scratch/nested/sub'))");
    lua_ok(L, "assert(storage.remove_tree('scratch//nested/../nested'))");
    lua_ok(L, "assert(storage.remove_tree('scratch'))");
    join(absolute, sizeof(absolute), "/scratch");
    assert(!exists(absolute));

    /* Absolute DATA targets continue to work. */
    join(absolute, sizeof(absolute), "/absdir");
    lua_okf(L, "assert(storage.mkdir('%s'))", absolute);
    lua_okf(L, "assert(storage.write_file('%s//file.txt', 'absolute'))", absolute);
    join(absolute, sizeof(absolute), "/absdir/file.txt");
    expect_bytes(absolute, "absolute", strlen("absolute"));
    join(absolute, sizeof(absolute), "/absdir");
    lua_okf(L, "assert(storage.write_file('%s/./missing/../absnorm.txt', 'normalized'))", absolute);
    join(absolute, sizeof(absolute), "/absdir/absnorm.txt");
    expect_bytes(absolute, "normalized", strlen("normalized"));
    join(absolute, sizeof(absolute), "/absdir");
    lua_okf(L, "assert(storage.remove_tree('%s'))", absolute);
    assert(!exists(absolute));

    /* Binary bytes survive the resolved relative write and rename path. */
    snprintf(binary_code, sizeof(binary_code),
             "string.char(%u,%u,%u,%u,%u,%u,%u)", binary[0], binary[1],
             binary[2], binary[3], binary[4], binary[5], binary[6]);
    join(absolute, sizeof(absolute), "/binary.bin");
    put_bytes(absolute, "old", 3);
    lua_okf(L, "assert(storage.write_file('binary.bin', %s))", binary_code);
    expect_bytes(absolute, binary, sizeof(binary));
    lua_ok(L, "assert(storage.rename('binary.bin', 'binary-renamed.bin'))");
    join(absolute, sizeof(absolute), "/binary.bin");
    assert(!exists(absolute));
    join(absolute, sizeof(absolute), "/binary-renamed.bin");
    expect_bytes(absolute, binary, sizeof(binary));
    lua_ok(L, "assert(storage.remove('binary-renamed.bin'))");
    assert(!exists(absolute));
    join(absolute, sizeof(absolute), "/binary-renamed.bin.claw-txn");
    assert(!exists(absolute));

    puts("PASS: relative/absolute normalization and binary byte preservation");
}

static void test_traversal(lua_State *L)
{
    char outside[TEST_PATH_MAX];
    char sibling[TEST_PATH_MAX];
    char absolute[TEST_PATH_MAX];
    static const char outside_bytes[] = "outside bytes";

    snprintf(outside, sizeof(outside), "%s/outside.txt", s_base);
    put_bytes(outside, outside_bytes, sizeof(outside_bytes) - 1);
    snprintf(sibling, sizeof(sibling), "%s_other", s_root);

    lua_refused_with(L, "storage.write_file('../outside.txt', 'replacement')",
                     "DATA descendant");
    expect_bytes(outside, outside_bytes, sizeof(outside_bytes) - 1);
    lua_refused(L, "storage.remove('../outside.txt')");
    expect_bytes(outside, outside_bytes, sizeof(outside_bytes) - 1);
    expect_remove_tree_error(L, "..", "EINVAL");
    assert(exists(s_base));
    lua_refused(L, "storage.rename('../outside.txt', 'inside.txt')");
    expect_bytes(outside, outside_bytes, sizeof(outside_bytes) - 1);
    join(absolute, sizeof(absolute), "/inside.txt");
    assert(!exists(absolute));

    join(absolute, sizeof(absolute), "/plain.txt");
    put_bytes(absolute, "plain", 5);
    lua_refused(L, "storage.rename('plain.txt', '../outside.txt')");
    expect_bytes(absolute, "plain", 5);
    expect_bytes(outside, outside_bytes, sizeof(outside_bytes) - 1);

    lua_refusedf(L, "storage.write_file('%s', 'replacement')", outside);
    expect_bytes(outside, outside_bytes, sizeof(outside_bytes) - 1);
    lua_refusedf(L, "storage.remove('%s')", outside);
    expect_bytes(outside, outside_bytes, sizeof(outside_bytes) - 1);
    lua_refusedf(L, "storage.rename('%s', 'x')", outside);
    expect_bytes(outside, outside_bytes, sizeof(outside_bytes) - 1);
    expect_remove_tree_error(L, s_base, "EINVAL");
    expect_remove_tree_error(L, "/", "EINVAL");
    lua_refused(L, "storage.mkdir('/')");

    /* A sibling sharing the DATA root prefix is not a descendant. */
    lua_refusedf(L, "storage.write_file('%s/x', 'x')", sibling);
    assert(!exists(sibling));

    /* Relative traversal may not pop above DATA, even to re-enter it. */
    lua_refused(L, "storage.write_file('../data/inside.txt', 'x')");
    join(absolute, sizeof(absolute), "/inside.txt");
    assert(!exists(absolute));

    /* Absolute traversal that leaves DATA is rejected. */
    lua_refusedf(L, "storage.write_file('%s/../outside.txt', 'x')", s_root);
    expect_bytes(outside, outside_bytes, sizeof(outside_bytes) - 1);

    /* Backslashes are rejected before they can be interpreted as separators. */
    lua_refused(L, "storage.write_file('..\\\\outside.txt', 'x')");
    lua_refused(L, "storage.mkdir('foo\\\\bar')");
    expect_bytes(outside, outside_bytes, sizeof(outside_bytes) - 1);

    /* Embedded NUL is rejected rather than silently truncating. */
    lua_any_error(L, "storage.write_file('a' .. string.char(0) .. 'b', 'x')");
    lua_any_error(L, "storage.remove('a' .. string.char(0) .. 'b')");
    lua_any_error(L, "storage.mkdir('a' .. string.char(0) .. 'b')");
    lua_any_error(L, "storage.rename('a' .. string.char(0) .. 'b', 'c')");
    lua_any_error(L, "storage.remove_tree('a' .. string.char(0) .. 'b')");

    puts("PASS: traversal, prefix boundary, backslash and NUL are refused");
}

static void test_root_self(lua_State *L)
{
    char absolute[TEST_PATH_MAX];

    lua_refused(L, "storage.mkdir('')");
    lua_refused(L, "storage.mkdir('.')");
    lua_refused(L, "storage.mkdir('foo/..')");
    lua_refused(L, "storage.write_file('', 'x')");
    lua_refused(L, "storage.write_file('.', 'x')");
    lua_refused(L, "storage.write_file('foo/..', 'x')");
    lua_refused(L, "storage.remove('.')");
    lua_refused(L, "storage.remove('foo/..')");
    expect_remove_tree_error(L, "foo/..", "EINVAL");
    lua_refusedf(L, "storage.mkdir('%s')", s_root);
    lua_refusedf(L, "storage.mkdir('%s/')", s_root);
    lua_refusedf(L, "storage.write_file('%s', 'x')", s_root);
    lua_refusedf(L, "storage.remove('%s')", s_root);
    lua_refused(L, "storage.rename('.', 'x')");
    lua_refusedf(L, "storage.rename('x', '%s')", s_root);
    lua_refusedf(L, "storage.rename('%s', 'x')", s_root);
    expect_remove_tree_error(L, "", "EINVAL");
    expect_remove_tree_error(L, ".", "EINVAL");
    expect_remove_tree_error(L, s_root, "EINVAL");
    {
        char with_slash[TEST_PATH_MAX];

        assert(snprintf(with_slash, sizeof(with_slash), "%s/", s_root) > 0);
        expect_remove_tree_error(L, with_slash, "EINVAL");
    }
    assert(exists(s_root));
    join(absolute, sizeof(absolute), "/x");
    assert(!exists(absolute));

    puts("PASS: DATA root self-path is never mutable");
}

static void setup_protected_files(void)
{
    char path[TEST_PATH_MAX];
    char *guarded = NULL;
    size_t guarded_size = 0;
    claw_utils_file_identity_t identity = {0};

    join(path, sizeof(path), "/inbox/webim");
    make_dirs(path);
    join(path, sizeof(path), "/scratch");
    make_dirs(path);

    join(path, sizeof(path), "/inbox/webim/guarded.png");
    put_bytes(path, "accepted bytes", strlen("accepted bytes"));
    assert(claw_attachment_store_track_file_absolute(
               path, "test", "session", "message", false, true, 1000000,
               &identity) == ESP_OK);
    guarded_size = strlen("accepted bytes");
    guarded = malloc(guarded_size);
    assert(guarded);
    memcpy(guarded, "accepted bytes", guarded_size);
    expect_bytes(path, guarded, guarded_size);
    free(guarded);

    join(path, sizeof(path), "/inbox/webim/pinned.png");
    put_bytes(path, "pinned bytes", strlen("pinned bytes"));
    assert(claw_utils_file_pin_acquire(path, &identity) == ESP_OK);

    join(path, sizeof(path), "/inbox/webim/ordinary.png");
    put_bytes(path, "ordinary bytes", strlen("ordinary bytes"));

    join(path, sizeof(path), "/plain.txt");
    put_bytes(path, "plain", 5);
    join(path, sizeof(path), "/scratch_manifest.txt");
    put_bytes(path, "scratch", 6);
}

static void test_manifest_self_protection(lua_State *L)
{
    char manifest_path[TEST_PATH_MAX];
    char absolute[TEST_PATH_MAX];
    char *manifest = NULL;
    size_t manifest_size = 0;

    join(manifest_path, sizeof(manifest_path), "/attachment_manifest.txt");
    manifest = read_bytes(manifest_path, &manifest_size);

    lua_refused_with(L, "storage.write_file('attachment_manifest.txt', 'hijack')",
                     "attachment manifest");
    expect_bytes(manifest_path, manifest, manifest_size);
    lua_refused(L, "storage.write_file('./attachment_manifest.txt', 'hijack')");
    expect_bytes(manifest_path, manifest, manifest_size);
    lua_refused(L, "storage.remove('sub/../attachment_manifest.txt')");
    expect_bytes(manifest_path, manifest, manifest_size);
    lua_refused(L, "storage.mkdir('attachment_manifest.txt')");
    lua_refused(L, "storage.write_file('ATTACHMENT_MANIFEST.TXT', 'hijack')");
    lua_refused(L, "storage.write_file('attachment_manifest.txt.corrupt.1', 'hijack')");
    lua_refused(L, "storage.remove('attachment_manifest.txt.claw-txn/journal')");
    lua_refused(L, "storage.remove_tree('attachment_manifest.txt.claw-txn')");
    lua_refused(L, "storage.rename('scratch_manifest.txt', 'attachment_manifest.txt')");
    expect_bytes(manifest_path, manifest, manifest_size);
    join(absolute, sizeof(absolute), "/scratch_manifest.txt");
    expect_bytes(absolute, "scratch", 6);

    /* A prefix-sharing ordinary name is not reserved. */
    lua_ok(L, "assert(storage.write_file('attachment_manifest.txtx', 'ok'))");
    join(absolute, sizeof(absolute), "/attachment_manifest.txtx");
    expect_bytes(absolute, "ok", 2);
    lua_ok(L, "assert(storage.remove('attachment_manifest.txtx'))");
    assert(!exists(absolute));

    /* The manifest self-path stays reserved even when the store is closed. */
    claw_attachment_store_close();
    assert(!claw_attachment_store_is_open());
    lua_refused(L, "storage.write_file('attachment_manifest.txt', 'closed')");
    expect_bytes(manifest_path, manifest, manifest_size);
    lua_refused(L, "storage.remove('attachment_manifest.txt')");
    expect_bytes(manifest_path, manifest, manifest_size);
    assert(claw_attachment_store_open(s_root) == ESP_OK);

    free(manifest);
    puts("PASS: manifest self-paths are fenced while open and while closed");
}

static void test_tracked_and_pinned(lua_State *L)
{
    char absolute[TEST_PATH_MAX];
    char pinned[TEST_PATH_MAX];
    char plain[TEST_PATH_MAX];

    join(absolute, sizeof(absolute), "/inbox/webim/guarded.png");
    join(pinned, sizeof(pinned), "/inbox/webim/pinned.png");
    join(plain, sizeof(plain), "/plain.txt");

    lua_refused_with(L, "storage.write_file('inbox/webim/guarded.png', 'replacement')",
                     "attachment manifest");
    expect_bytes(absolute, "accepted bytes", strlen("accepted bytes"));
    lua_refused(L, "storage.remove('inbox//./webim/../webim/guarded.png')");
    expect_bytes(absolute, "accepted bytes", strlen("accepted bytes"));
    lua_refused(L, "storage.remove_tree('inbox')");
    expect_bytes(absolute, "accepted bytes", strlen("accepted bytes"));
    lua_refused(L, "storage.remove_tree('inbox/webim')");
    expect_bytes(absolute, "accepted bytes", strlen("accepted bytes"));
    lua_refused(L, "storage.mkdir('inbox/webim/guarded.png')");
    lua_ok(L, "assert(storage.mkdir('inbox/webim'))");
    lua_refused(L, "storage.rename('inbox/webim/guarded.png', 'inbox/webim/moved.png')");
    expect_bytes(absolute, "accepted bytes", strlen("accepted bytes"));
    join(absolute, sizeof(absolute), "/inbox/webim/moved.png");
    assert(!exists(absolute));

    lua_refused(L, "storage.rename('plain.txt', 'inbox/./webim/guarded.png')");
    expect_bytes(plain, "plain", 5);
    join(absolute, sizeof(absolute), "/inbox/webim/guarded.png");
    expect_bytes(absolute, "accepted bytes", strlen("accepted bytes"));

    lua_refusedf(L, "storage.write_file('%s', 'replacement')", absolute);
    lua_refusedf(L, "storage.remove('%s')", absolute);
    expect_bytes(absolute, "accepted bytes", strlen("accepted bytes"));

    /* A transient pin also fences relative and absolute spellings. */
    lua_refused_with(L, "storage.write_file('inbox/webim/pinned.png', 'replacement')",
                     "pinned");
    expect_bytes(pinned, "pinned bytes", strlen("pinned bytes"));
    lua_refused(L, "storage.mkdir('inbox/webim/pinned.png')");
    expect_bytes(pinned, "pinned bytes", strlen("pinned bytes"));
    lua_refused(L, "storage.remove('inbox/webim/pinned.png')");
    expect_bytes(pinned, "pinned bytes", strlen("pinned bytes"));
    lua_refused(L, "storage.rename('inbox/webim/pinned.png', 'inbox/webim/pinned2.png')");
    expect_bytes(pinned, "pinned bytes", strlen("pinned bytes"));
    lua_refusedf(L, "storage.rename('plain.txt', '%s')", pinned);
    expect_bytes(pinned, "pinned bytes", strlen("pinned bytes"));

    /* Untracked siblings stay writable, so the fence is not a global lockout. */
    join(absolute, sizeof(absolute), "/inbox/webim/ordinary.png");
    lua_ok(L, "assert(storage.write_file('inbox/webim/ordinary.png', 'ordinary replacement'))");
    expect_bytes(absolute, "ordinary replacement", strlen("ordinary replacement"));
    lua_ok(L, "assert(storage.remove('inbox/webim/ordinary.png'))");
    assert(!exists(absolute));

    claw_utils_file_pin_release(pinned);
    lua_ok(L, "assert(storage.write_file('inbox/webim/pinned.png', 'released'))");
    expect_bytes(pinned, "released", strlen("released"));

    puts("PASS: tracked/pinned relative paths refuse and preserve original bytes");
}

static void test_too_long(lua_State *L)
{
    char relative[400];
    char absolute[TEST_PATH_MAX];
    char manifest_path[TEST_PATH_MAX];
    char boundary[256];
    char boundary_absolute[TEST_PATH_MAX];
    size_t boundary_length = 255 - strlen(s_root) - 1;

    assert(strlen(s_root) + 1 < 255);
    memset(boundary, 'b', boundary_length);
    boundary[boundary_length] = '\0';
    assert(strlen(s_root) + 1 + boundary_length == 255);
    assert(snprintf(boundary_absolute, sizeof(boundary_absolute), "%s/%s",
                    s_root, boundary) > 0);
    lua_okf(L, "assert(storage.write_file('%s', 'boundary'))", boundary);
    expect_bytes(boundary_absolute, "boundary", strlen("boundary"));
    lua_okf(L, "assert(storage.remove('%s'))", boundary);
    assert(!exists(boundary_absolute));

    memset(relative, 'a', sizeof(relative) - 1);
    relative[sizeof(relative) - 1] = '\0';
    {
        char code[512];

        snprintf(code, sizeof(code), "storage.write_file('%s', 'x')", relative);
        lua_refused_with(L, code, "too long");
        snprintf(code, sizeof(code), "storage.mkdir('%s')", relative);
        lua_refused_with(L, code, "too long");
    }
    lua_refusedf(L, "storage.rename('%s', 'short')", relative);
    lua_refusedf(L, "storage.remove('%s')", relative);
    lua_okf(L,
            "local ok, err = storage.remove_tree('%s')\n"
            "assert(ok == nil and type(err) == 'table' and err.code == 'ENAMETOOLONG')",
            relative);

    assert(snprintf(absolute, sizeof(absolute), "%s/%s", s_root, relative) > 0);
    lua_refusedf(L, "storage.write_file('%s', 'x')", absolute);
    lua_refusedf(L, "storage.remove('%s')", absolute);
    expect_remove_tree_error(L, absolute, "ENAMETOOLONG");

    join(manifest_path, sizeof(manifest_path), "/attachment_manifest.txt");
    assert(exists(manifest_path));
    assert(!exists(absolute));

    puts("PASS: overlong relative/absolute paths fail closed");
}

int main(void)
{
    char temporary[] = "/tmp/claw-lua-storage-XXXXXX";
    lua_State *L;

    assert(mkdtemp(temporary) != NULL);
    snprintf(s_base, sizeof(s_base), "%s", temporary);

    test_root_unset();

    L = new_lua();
    test_relative_and_absolute(L);
    test_traversal(L);
    test_root_self(L);

    assert(claw_attachment_store_open(s_root) == ESP_OK);
    setup_protected_files();
    test_manifest_self_protection(L);
    test_tracked_and_pinned(L);
    test_too_long(L);

    claw_attachment_store_close();
    lua_close(L);

    puts("PASS: Lua storage relative path resolution and mutation fence");
    return 0;
}
