/* Host regression for user-data writers converted to claw_utils_file_write_atomic.
 *
 * The exact production `write_atomic` (automation definitions, instructions,
 * state, drafts, execution files and the automation transaction journal) and
 * `cap_scheduler_write_file` (scheduler definitions) bodies are extracted by
 * run_tests.py and compiled with the complete shared staged-file helper.
 * fwrite/rename/unlink seams inject stage-write and publication failures while
 * all helper publication logic stays in the production source.
 */
#define _GNU_SOURCE
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "claw_utils_file.h"
#include "claw_utils_file_txn_journal.h"
#include "esp_err.h"
#include "esp_log.h"

#define TEST_PATH_MAX 1024

static const char *TAG = "direct_writer_test";

/* Deterministic strlcpy for the extracted production parent-directory helper. */
#ifndef strlcpy
static size_t test_strlcpy(char *dst, const char *src, size_t size)
{
    const size_t len = strlen(src);
    if (size != 0) {
        const size_t copy = len < size - 1 ? len : size - 1;
        memcpy(dst, src, copy);
        dst[copy] = '\0';
    }
    return len;
}
#define strlcpy test_strlcpy
#endif

static void cap_scheduler_log_errno_failure(const char *operation, const char *path)
{
    (void)operation;
    (void)path;
}

#include "automation.inc"
#include "scheduler.inc"

static char s_root[TEST_PATH_MAX];
static char s_case_dir[TEST_PATH_MAX];
static char s_target[TEST_PATH_MAX];
static char s_nested_dir[TEST_PATH_MAX];
static char s_txn_dir[TEST_PATH_MAX];
static char s_stage[TEST_PATH_MAX];
static char s_backup[TEST_PATH_MAX];

static bool s_fail_stage_write;
static bool s_fail_backup_rename;
static bool s_fail_publish_rename;
static bool s_fail_restore_rename;
static bool s_target_unlinked;

static const char s_old_bytes[] = "old user data: keep these exact bytes\n";
static const char s_new_bytes[] = "new user data: published only when complete\n";

static void make_path(char *out, size_t size, const char *base, const char *name)
{
    const int written = snprintf(out, size, "%s/%s", base, name);
    assert(written > 0 && (size_t)written < size);
}

static void make_dir(const char *path)
{
    if (mkdir(path, 0775) != 0) {
        assert(errno == EEXIST);
    }
}

static void write_bytes(const char *path, const void *data, size_t size)
{
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert(fd >= 0);
    size_t offset = 0;
    while (offset < size) {
        const ssize_t written = write(fd, (const unsigned char *)data + offset, size - offset);
        assert(written > 0);
        offset += (size_t)written;
    }
    assert(close(fd) == 0);
}

static void expect_bytes(const char *path, const void *data, size_t size)
{
    unsigned char buffer[512];
    assert(size <= sizeof(buffer));
    const int fd = open(path, O_RDONLY);
    assert(fd >= 0);
    size_t offset = 0;
    for (;;) {
        const ssize_t got = read(fd, buffer + offset, sizeof(buffer) - offset);
        assert(got >= 0);
        if (got == 0) break;
        offset += (size_t)got;
        assert(offset <= sizeof(buffer));
    }
    assert(offset == size);
    assert(memcmp(buffer, data, size) == 0);
    assert(close(fd) == 0);
}

static void expect_absent(const char *path)
{
    struct stat st;
    const int rc = stat(path, &st);
    if (rc == 0 || errno != ENOENT) {
        fprintf(stderr, "expected absent: %s rc=%d errno=%d\n", path, rc, errno);
    }
    assert(rc != 0 && errno == ENOENT);
}

static void expect_regular(const char *path)
{
    struct stat st;
    assert(stat(path, &st) == 0 && S_ISREG(st.st_mode));
}

static void expect_directory(const char *path)
{
    struct stat st;
    assert(stat(path, &st) == 0 && S_ISDIR(st.st_mode));
}

static void expect_size(const char *path, off_t size)
{
    struct stat st;
    assert(stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == size);
}

static void reset_case(const char *name)
{
    make_path(s_case_dir, sizeof(s_case_dir), s_root, name);
    make_dir(s_case_dir);
    make_path(s_target, sizeof(s_target), s_case_dir, "data.json");
    make_path(s_nested_dir, sizeof(s_nested_dir), s_case_dir, "nested");
    snprintf(s_txn_dir, sizeof(s_txn_dir), "%s%s", s_target, CLAW_UTILS_TXN_DIR_SUFFIX);
    make_path(s_stage, sizeof(s_stage), s_txn_dir, CLAW_UTILS_TXN_STAGE_NAME);
    make_path(s_backup, sizeof(s_backup), s_txn_dir, CLAW_UTILS_TXN_BACKUP_NAME);
    s_fail_stage_write = false;
    s_fail_backup_rename = false;
    s_fail_publish_rename = false;
    s_fail_restore_rename = false;
    s_target_unlinked = false;
}

static void expect_no_target_unlink(void)
{
    assert(!s_target_unlinked);
}

size_t claw_test_fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream)
{
    if (s_fail_stage_write) {
        errno = ENOSPC;
        return 0;
    }
    return fwrite(ptr, size, nmemb, stream);
}

int claw_test_rename(const char *oldpath, const char *newpath)
{
    if (oldpath && newpath) {
        if (strcmp(oldpath, s_target) == 0 && strcmp(newpath, s_backup) == 0 &&
                s_fail_backup_rename) {
            errno = EIO;
            return -1;
        }
        if (strcmp(oldpath, s_backup) == 0 && strcmp(newpath, s_target) == 0 &&
                s_fail_restore_rename) {
            errno = EIO;
            return -1;
        }
        if (strcmp(oldpath, s_stage) == 0 && strcmp(newpath, s_target) == 0 &&
                s_fail_publish_rename) {
            errno = EEXIST;
            return -1;
        }
    }
    return rename(oldpath, newpath);
}

int claw_test_unlink(const char *path)
{
    if (path && strcmp(path, s_target) == 0) {
        s_target_unlinked = true;
    }
    return unlink(path);
}

static void automation_success_replace(void)
{
    reset_case("automation_success");
    write_bytes(s_target, s_old_bytes, sizeof(s_old_bytes) - 1);

    assert(write_atomic(s_target, s_new_bytes, sizeof(s_new_bytes) - 1) == ESP_OK);
    expect_bytes(s_target, s_new_bytes, sizeof(s_new_bytes) - 1);
    expect_absent(s_txn_dir);
    expect_absent(s_backup);
    expect_no_target_unlink();
}

static void automation_stage_write_failure_keeps_old(void)
{
    reset_case("automation_stage_write_failure");
    write_bytes(s_target, s_old_bytes, sizeof(s_old_bytes) - 1);
    s_fail_stage_write = true;

    assert(write_atomic(s_target, s_new_bytes, sizeof(s_new_bytes) - 1) != ESP_OK);
    expect_bytes(s_target, s_old_bytes, sizeof(s_old_bytes) - 1);
    expect_absent(s_txn_dir);
    expect_no_target_unlink();
}

static void automation_backup_rename_failure_keeps_old(void)
{
    reset_case("automation_backup_rename_failure");
    write_bytes(s_target, s_old_bytes, sizeof(s_old_bytes) - 1);
    s_fail_backup_rename = true;

    assert(write_atomic(s_target, s_new_bytes, sizeof(s_new_bytes) - 1) ==
           ESP_ERR_INVALID_STATE);
    expect_bytes(s_target, s_old_bytes, sizeof(s_old_bytes) - 1);
    /* The unverified transaction is retained for explicit recovery. */
    expect_directory(s_txn_dir);
    expect_regular(s_stage);
    expect_absent(s_backup);
    expect_no_target_unlink();
}

static void automation_publish_rename_failure_restores_old(void)
{
    reset_case("automation_publish_rename_failure");
    write_bytes(s_target, s_old_bytes, sizeof(s_old_bytes) - 1);
    s_fail_publish_rename = true;

    assert(write_atomic(s_target, s_new_bytes, sizeof(s_new_bytes) - 1) == ESP_FAIL);
    expect_bytes(s_target, s_old_bytes, sizeof(s_old_bytes) - 1);
    expect_absent(s_txn_dir);
    expect_no_target_unlink();
}

static void automation_failed_rollback_retains_old_backup(void)
{
    reset_case("automation_failed_rollback");
    write_bytes(s_target, s_old_bytes, sizeof(s_old_bytes) - 1);
    s_fail_publish_rename = true;
    s_fail_restore_rename = true;

    assert(write_atomic(s_target, s_new_bytes, sizeof(s_new_bytes) - 1) ==
           ESP_ERR_INVALID_STATE);
    /* The live name is absent after the failed publication, but the exact old
     * bytes were moved (not removed) and remain in the retained backup. */
    expect_absent(s_target);
    expect_regular(s_backup);
    expect_bytes(s_backup, s_old_bytes, sizeof(s_old_bytes) - 1);
    expect_directory(s_txn_dir);
    expect_no_target_unlink();
}

static void automation_empty_replacement(void)
{
    reset_case("automation_empty");
    write_bytes(s_target, s_old_bytes, sizeof(s_old_bytes) - 1);

    assert(write_atomic(s_target, "", 0) == ESP_OK);
    expect_size(s_target, 0);
    expect_absent(s_txn_dir);
    expect_no_target_unlink();
}

static void automation_new_file(void)
{
    reset_case("automation_new_file");

    assert(write_atomic(s_target, s_new_bytes, sizeof(s_new_bytes) - 1) == ESP_OK);
    expect_bytes(s_target, s_new_bytes, sizeof(s_new_bytes) - 1);
    expect_absent(s_txn_dir);
    expect_no_target_unlink();
}

static void scheduler_success_replace(void)
{
    reset_case("scheduler_success");
    write_bytes(s_target, s_old_bytes, sizeof(s_old_bytes) - 1);

    assert(cap_scheduler_write_file(s_target, s_new_bytes) == ESP_OK);
    expect_bytes(s_target, s_new_bytes, sizeof(s_new_bytes) - 1);
    expect_absent(s_txn_dir);
    expect_no_target_unlink();
}

static void scheduler_creates_parent_directory(void)
{
    reset_case("scheduler_creates_parent");
    assert(snprintf(s_target, sizeof(s_target), "%s/scheduler_rules.json",
                    s_nested_dir) > 0);
    snprintf(s_txn_dir, sizeof(s_txn_dir), "%s%s", s_target, CLAW_UTILS_TXN_DIR_SUFFIX);
    make_path(s_stage, sizeof(s_stage), s_txn_dir, CLAW_UTILS_TXN_STAGE_NAME);
    make_path(s_backup, sizeof(s_backup), s_txn_dir, CLAW_UTILS_TXN_BACKUP_NAME);
    expect_absent(s_nested_dir);

    assert(cap_scheduler_write_file(s_target, s_new_bytes) == ESP_OK);
    expect_directory(s_nested_dir);
    expect_bytes(s_target, s_new_bytes, sizeof(s_new_bytes) - 1);
    expect_absent(s_txn_dir);
    expect_no_target_unlink();
}

static void scheduler_stage_write_failure_keeps_old(void)
{
    reset_case("scheduler_stage_write_failure");
    write_bytes(s_target, s_old_bytes, sizeof(s_old_bytes) - 1);
    s_fail_stage_write = true;

    assert(cap_scheduler_write_file(s_target, s_new_bytes) != ESP_OK);
    expect_bytes(s_target, s_old_bytes, sizeof(s_old_bytes) - 1);
    expect_absent(s_txn_dir);
    expect_no_target_unlink();
}

static void scheduler_publish_failure_restores_old(void)
{
    reset_case("scheduler_publish_failure");
    write_bytes(s_target, s_old_bytes, sizeof(s_old_bytes) - 1);
    s_fail_publish_rename = true;

    assert(cap_scheduler_write_file(s_target, s_new_bytes) != ESP_OK);
    expect_bytes(s_target, s_old_bytes, sizeof(s_old_bytes) - 1);
    expect_absent(s_txn_dir);
    expect_no_target_unlink();
}

static void remove_tree(const char *path)
{
    struct stat st;

    if (stat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *dir = opendir(path);
        assert(dir != NULL);
        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL) {
            if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
                continue;
            }
            char child[TEST_PATH_MAX];
            const int written = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
            assert(written > 0 && (size_t)written < sizeof(child));
            remove_tree(child);
        }
        assert(closedir(dir) == 0);
        assert(rmdir(path) == 0);
    } else {
        assert(unlink(path) == 0);
    }
}

int main(void)
{
    char template[] = "/tmp/claw-direct-writers-XXXXXX";

    assert(mkdtemp(template) != NULL);
    assert(snprintf(s_root, sizeof(s_root), "%s", template) > 0);

    automation_success_replace();
    automation_stage_write_failure_keeps_old();
    automation_backup_rename_failure_keeps_old();
    automation_publish_rename_failure_restores_old();
    automation_failed_rollback_retains_old_backup();
    automation_empty_replacement();
    automation_new_file();
    scheduler_success_replace();
    scheduler_creates_parent_directory();
    scheduler_stage_write_failure_keeps_old();
    scheduler_publish_failure_restores_old();

    remove_tree(s_root);
    puts("direct writer publication: PASS");
    return 0;
}
