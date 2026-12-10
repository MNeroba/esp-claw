/*
 * Host regression for the STO-03 transient attachment pin slice.
 *
 * Compiles the real claw_utils_file_pin.c, the real cap_files write/delete
 * handlers (extracted verbatim by run_tests.py) and the real
 * claw_core_release_image_pins helper. The filesystem is a private temporary
 * directory; only the ESP-IDF primitives are stubbed.
 */
#define _DEFAULT_SOURCE

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "claw_paths.h"
#include "claw_utils_file.h"
#include "claw_utils_file_pin.h"
#include "esp_log.h"

/* The extracted cap_files handlers take the capability call context pointer but
 * never inspect it; the real struct is not needed on the host. */
typedef struct {
    int unused;
} claw_cap_call_context_t;

static const char *TAG = "attachment_pins_test";

/* The durable manifest fence is a separate module with its own host suite;
 * this regression keeps it inactive so the transient pin behavior is isolated. */
esp_err_t claw_attachment_store_check_mutation_absolute(
    const char *absolute_path, bool include_descendants)
{
    (void)absolute_path;
    (void)include_descendants;
    return ESP_OK;
}

#include "production.inc"

static const char *s_data_root;
static unsigned s_atomic_writes;

const char *claw_paths_get(claw_path_root_t root)
{
    return root == CLAW_PATH_DATA ? s_data_root : NULL;
}

void host_log_noop(const char *tag, const char *format, ...)
{
    (void)tag;
    (void)format;
}

const char *esp_err_to_name(esp_err_t err)
{
    return err == ESP_OK ? "ESP_OK" : "ESP_ERROR";
}

/* The capability writer is stubbed only so a non-conflicting write can prove
 * that an allowed mutation still reaches the writer. */
esp_err_t claw_utils_file_write_atomic(const char *path, const void *data, size_t size)
{
    s_atomic_writes++;
    FILE *file = fopen(path, "wb");
    if (!file) {
        return ESP_FAIL;
    }
    bool ok = fwrite(data, 1, size, file) == size;
    if (fclose(file) != 0) {
        ok = false;
    }
    return ok ? ESP_OK : ESP_FAIL;
}

static char s_root[512];

static void join(char *out, size_t size, const char *name)
{
    int written = snprintf(out, size, "%s/%s", s_root, name);
    assert(written > 0 && (size_t)written < size);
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
    unsigned char buffer[256];
    FILE *file = fopen(path, "rb");
    assert(file);
    size_t read = fread(buffer, 1, sizeof(buffer), file);
    assert(!ferror(file));
    assert(fclose(file) == 0);
    assert(read == size);
    assert(memcmp(buffer, bytes, size) == 0);
}

static void expect_absent(const char *path)
{
    struct stat st;
    assert(stat(path, &st) != 0 && errno == ENOENT);
}

static void test_identity_and_release(void)
{
    static const uint8_t sha256_abc[32] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
        0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
        0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad,
    };
    char pinned[512];
    char sibling[512];
    char missing[512];
    claw_utils_file_identity_t identity = {0};

    join(pinned, sizeof(pinned), "a.png");
    join(sibling, sizeof(sibling), "ab.png");
    join(missing, sizeof(missing), "missing.png");

    assert(claw_utils_file_pin_entry_count() == 0);
    assert(claw_utils_file_pin_reference_count() == 0);
    assert(claw_utils_file_pin_acquire(missing, NULL) == ESP_ERR_NOT_FOUND);
    assert(claw_utils_file_pin_acquire("relative.png", NULL) == ESP_ERR_INVALID_ARG);
    assert(claw_utils_file_pin_verify_bytes(NULL, "x", 1) == ESP_ERR_INVALID_ARG);

    put_bytes(pinned, "abc", 3);
    assert(claw_utils_file_pin_acquire(pinned, &identity) == ESP_OK);
    assert(identity.size == 3);
    assert(memcmp(identity.sha256, sha256_abc, sizeof(sha256_abc)) == 0);
    assert(claw_utils_file_pin_entry_count() == 1);
    assert(claw_utils_file_pin_reference_count() == 1);

    /* A second reference with identical bytes shares the same entry. */
    assert(claw_utils_file_pin_acquire(pinned, NULL) == ESP_OK);
    assert(claw_utils_file_pin_entry_count() == 1);
    assert(claw_utils_file_pin_reference_count() == 2);

    assert(claw_utils_file_pin_verify_bytes(pinned, "abc", 3) == ESP_OK);
    assert(claw_utils_file_pin_verify_bytes(pinned, "abd", 3) == ESP_ERR_INVALID_STATE);
    assert(claw_utils_file_pin_verify_bytes(pinned, "ab", 2) == ESP_ERR_INVALID_STATE);

    /* Exact and descendant mutations conflict; the parent and a name sharing
     * only a prefix do not. */
    assert(claw_utils_file_pin_check_mutation(pinned, false) == ESP_ERR_INVALID_STATE);
    assert(claw_utils_file_pin_check_mutation(s_root, false) == ESP_OK);
    assert(claw_utils_file_pin_check_mutation(s_root, true) == ESP_ERR_INVALID_STATE);
    assert(claw_utils_file_pin_check_mutation("/", true) == ESP_ERR_INVALID_STATE);
    assert(claw_utils_file_pin_check_mutation(sibling, true) == ESP_OK);

    /* An ungated writer changes the bytes; acquire/verify must conflict and
     * must not adopt the replacement as a new identity. */
    put_bytes(pinned, "abd", 3);
    assert(claw_utils_file_pin_acquire(pinned, NULL) == ESP_ERR_INVALID_STATE);
    assert(claw_utils_file_pin_verify_bytes(pinned, "abd", 3) == ESP_ERR_INVALID_STATE);
    assert(claw_utils_file_pin_entry_count() == 1);
    assert(claw_utils_file_pin_reference_count() == 2);

    claw_utils_file_pin_release(pinned);
    assert(claw_utils_file_pin_reference_count() == 1);
    claw_utils_file_pin_release(pinned);
    assert(claw_utils_file_pin_entry_count() == 0);
    assert(claw_utils_file_pin_reference_count() == 0);
    claw_utils_file_pin_release(pinned);  /* Unknown path is a no-op. */
    assert(claw_utils_file_pin_entry_count() == 0);

    /* Without a pin, legacy readers keep their existing behavior. */
    assert(claw_utils_file_pin_verify_bytes(pinned, "abd", 3) == ESP_OK);
    assert(claw_utils_file_pin_check_mutation(pinned, false) == ESP_OK);
}

static void test_tool_mutations_conflict(void)
{
    char guarded[512];
    char absent[512];
    char input[1024];
    char output[512];
    const char original[] = "pinned bytes";

    join(guarded, sizeof(guarded), "guarded.txt");
    join(absent, sizeof(absent), "absent.txt");
    put_bytes(guarded, original, sizeof(original) - 1);
    assert(claw_utils_file_pin_acquire(guarded, NULL) == ESP_OK);

    snprintf(input, sizeof(input), "{\"path\":\"%s\"}", guarded);
    memset(output, 0, sizeof(output));
    assert(cap_files_delete_file_execute(input, NULL, output, sizeof(output)) ==
           ESP_ERR_INVALID_STATE);
    assert(strstr(output, "pinned") != NULL);
    expect_bytes(guarded, original, sizeof(original) - 1);

    snprintf(input, sizeof(input), "{\"path\":\"%s\",\"content\":\"replacement\"}", guarded);
    memset(output, 0, sizeof(output));
    assert(cap_files_write_file_execute(input, NULL, output, sizeof(output)) ==
           ESP_ERR_INVALID_STATE);
    assert(strstr(output, "pinned") != NULL);
    expect_bytes(guarded, original, sizeof(original) - 1);
    assert(s_atomic_writes == 0);

    /* After the terminal release the same mutations are allowed again. */
    claw_utils_file_pin_release(guarded);
    memset(output, 0, sizeof(output));
    assert(cap_files_delete_file_execute(input, NULL, output, sizeof(output)) == ESP_OK);
    expect_absent(guarded);

    snprintf(input, sizeof(input), "{\"path\":\"%s\",\"content\":\"replacement\"}", guarded);
    memset(output, 0, sizeof(output));
    assert(cap_files_write_file_execute(input, NULL, output, sizeof(output)) == ESP_OK);
    assert(s_atomic_writes == 1);
    expect_bytes(guarded, "replacement", strlen("replacement"));
    expect_absent(absent);
}

static void test_release_helper(void)
{
    char first[512];
    char second[512];
    char json[1024];
    const char malformed[] = "{\"paths\":[";

    join(first, sizeof(first), "release-a.png");
    join(second, sizeof(second), "release-b.png");
    put_bytes(first, "a", 1);
    put_bytes(second, "b", 1);
    assert(claw_utils_file_pin_acquire(first, NULL) == ESP_OK);
    assert(claw_utils_file_pin_acquire(second, NULL) == ESP_OK);
    snprintf(json, sizeof(json), "{\"paths\":[\"%s\",\"%s\",\"%s\"]}",
             first, second, "/nonexistent/path.png");
    claw_core_release_image_pins(json);
    assert(claw_utils_file_pin_entry_count() == 0);

    /* Unknown metadata retains the pin instead of guessing a release. */
    assert(claw_utils_file_pin_acquire(first, NULL) == ESP_OK);
    claw_core_release_image_pins(malformed);
    assert(claw_utils_file_pin_entry_count() == 1);
    claw_core_release_image_pins(NULL);
    assert(claw_utils_file_pin_entry_count() == 1);
    claw_utils_file_pin_release(first);
    assert(claw_utils_file_pin_entry_count() == 0);
}

static void test_limit_and_size(void)
{
    char paths[CLAW_UTILS_FILE_PIN_MAX_ENTRIES + 1U][512];
    char oversized[512];
    char long_path[600];
    int fd;

    for (size_t i = 0; i <= CLAW_UTILS_FILE_PIN_MAX_ENTRIES; i++) {
        char name[32];
        snprintf(name, sizeof(name), "limit-%u.png", (unsigned)i);
        join(paths[i], sizeof(paths[i]), name);
        unsigned char byte = (unsigned char)i;
        put_bytes(paths[i], &byte, 1);
    }
    for (size_t i = 0; i < CLAW_UTILS_FILE_PIN_MAX_ENTRIES; i++) {
        assert(claw_utils_file_pin_acquire(paths[i], NULL) == ESP_OK);
    }
    assert(claw_utils_file_pin_entry_count() == CLAW_UTILS_FILE_PIN_MAX_ENTRIES);
    assert(claw_utils_file_pin_reference_count() == CLAW_UTILS_FILE_PIN_MAX_ENTRIES);
    /* The bounded registry rejects the extra acquisition explicitly. */
    assert(claw_utils_file_pin_acquire(paths[CLAW_UTILS_FILE_PIN_MAX_ENTRIES], NULL) ==
           ESP_ERR_NO_MEM);
    assert(claw_utils_file_pin_entry_count() == CLAW_UTILS_FILE_PIN_MAX_ENTRIES);

    claw_utils_file_pin_release(paths[0]);
    assert(claw_utils_file_pin_entry_count() == CLAW_UTILS_FILE_PIN_MAX_ENTRIES - 1U);
    assert(claw_utils_file_pin_acquire(paths[CLAW_UTILS_FILE_PIN_MAX_ENTRIES], NULL) == ESP_OK);
    for (size_t i = 1; i <= CLAW_UTILS_FILE_PIN_MAX_ENTRIES; i++) {
        claw_utils_file_pin_release(paths[i]);
    }
    assert(claw_utils_file_pin_entry_count() == 0);

    join(oversized, sizeof(oversized), "oversized.png");
    fd = open(oversized, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    assert(fd >= 0);
    assert(ftruncate(fd, (off_t)CLAW_UTILS_FILE_PIN_MAX_BYTES + 1) == 0);
    assert(close(fd) == 0);
    assert(claw_utils_file_pin_acquire(oversized, NULL) == ESP_ERR_INVALID_SIZE);
    assert(remove(oversized) == 0);

    long_path[0] = '\0';
    int written = snprintf(long_path, sizeof(long_path), "%s/", s_root);
    assert(written > 0);
    memset(long_path + written, 'a', sizeof(long_path) - (size_t)written - 1);
    long_path[sizeof(long_path) - 1] = '\0';
    assert(strlen(long_path) >= CLAW_UTILS_FILE_PIN_PATH_MAX);
    assert(claw_utils_file_pin_acquire(long_path, NULL) == ESP_ERR_INVALID_ARG);
    /* A mutation path the registry cannot represent must stay blocked. */
    assert(claw_utils_file_pin_check_mutation(long_path, false) == ESP_ERR_INVALID_STATE);
    assert(claw_utils_file_pin_check_mutation("relative", false) == ESP_ERR_INVALID_ARG);
}

int main(void)
{
    char template[] = "/tmp/claw-attachment-pins-XXXXXX";
    char *root = mkdtemp(template);

    assert(root != NULL);
    assert(strlen(root) < sizeof(s_root));
    snprintf(s_root, sizeof(s_root), "%s", root);
    s_data_root = s_root;

    test_identity_and_release();
    test_release_helper();
    test_limit_and_size();
    test_tool_mutations_conflict();

    assert(claw_utils_file_pin_entry_count() == 0);
    assert(claw_utils_file_pin_reference_count() == 0);
    puts("PASS: attachment pins acquire/release/limit, identity conflict and tool mutation guards");
    return 0;
}
