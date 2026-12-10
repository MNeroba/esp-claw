/* Host regression for recoverable Event Router rule publication (STO-04).
 *
 * The production rule-writer functions are extracted by run_tests.py and
 * compiled together with the complete shared transaction helper. Rename and
 * unlink entry points are redirected to this fixture so FAT-style EEXIST and
 * interruption windows can be exercised without changing helper logic. */
#define _DARWIN_C_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "claw_utils_file.h"
#include "claw_utils_file_txn_journal.h"
#include "esp_err.h"
#include "esp_log.h"

static const char *TAG = "router_publication_test";
#include "router.inc"

#define TEST_PATH_MAX 1024

static char s_root[TEST_PATH_MAX];
static char s_case_dir[TEST_PATH_MAX];
static char s_target[TEST_PATH_MAX];
static char s_temp[TEST_PATH_MAX];
static char s_txn_dir[TEST_PATH_MAX];
static char s_stage[TEST_PATH_MAX];
static char s_backup[TEST_PATH_MAX];
static char s_journal[TEST_PATH_MAX];

static int s_backup_errno;
static int s_publish_errno;
static bool s_exit_after_backup;
static bool s_exit_after_publish;
static bool s_create_rival_on_publish;
static bool s_fail_restore;
static bool s_target_unlinked;

static const char s_old_rules[] =
    "[{\"id\":\"user_rule\",\"actions\":[{\"type\":\"drop\"}]}]\n";
static const char s_new_rules[] =
    "[{\"id\":\"user_rule_updated\",\"actions\":[{\"type\":\"drop\"}]}]\n";
static const char s_rival_rules[] =
    "[{\"id\":\"competing_writer\",\"actions\":[{\"type\":\"drop\"}]}]\n";

static void make_path(char *out, size_t size, const char *fmt, const char *a, const char *b)
{
    const int written = snprintf(out, size, fmt, a, b);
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
    assert(stat(path, &st) != 0 && errno == ENOENT);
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

static void reset_hooks(const char *case_name)
{
    make_path(s_case_dir, sizeof(s_case_dir), "%s/%s", s_root, case_name);
    make_path(s_target, sizeof(s_target), "%s/router_rules.json", s_case_dir, "");
    make_path(s_temp, sizeof(s_temp), "%s.tmp", s_target, "");
    make_path(s_txn_dir, sizeof(s_txn_dir), "%s%s", s_target, CLAW_UTILS_TXN_DIR_SUFFIX);
    make_path(s_stage, sizeof(s_stage), "%s/%s", s_txn_dir, CLAW_UTILS_TXN_STAGE_NAME);
    make_path(s_backup, sizeof(s_backup), "%s/%s", s_txn_dir, CLAW_UTILS_TXN_BACKUP_NAME);
    make_path(s_journal, sizeof(s_journal), "%s/%s", s_txn_dir, CLAW_UTILS_TXN_JOURNAL_NAME);
    s_backup_errno = 0;
    s_publish_errno = 0;
    s_exit_after_backup = false;
    s_exit_after_publish = false;
    s_create_rival_on_publish = false;
    s_fail_restore = false;
    s_target_unlinked = false;
}

static void expect_no_target_unlink(void)
{
    assert(!s_target_unlinked);
}

int claw_test_rename(const char *oldpath, const char *newpath)
{
    if (strcmp(oldpath, s_target) == 0 && strcmp(newpath, s_backup) == 0) {
        if (s_backup_errno != 0) {
            errno = s_backup_errno;
            return -1;
        }
        const int result = rename(oldpath, newpath);
        if (result == 0 && s_exit_after_backup) {
            _exit(0);
        }
        return result;
    }
    if (strcmp(oldpath, s_backup) == 0 && strcmp(newpath, s_target) == 0 && s_fail_restore) {
        errno = EIO;
        return -1;
    }
    if (strcmp(oldpath, s_stage) == 0 && strcmp(newpath, s_target) == 0) {
        if (s_create_rival_on_publish) {
            write_bytes(s_target, s_rival_rules, strlen(s_rival_rules));
            errno = EEXIST;
            return -1;
        }
        if (s_publish_errno != 0) {
            errno = s_publish_errno;
            return -1;
        }
        const int result = rename(oldpath, newpath);
        if (result == 0 && s_exit_after_publish) {
            _exit(0);
        }
        return result;
    }
    return rename(oldpath, newpath);
}

int claw_test_unlink(const char *path)
{
    if (strcmp(path, s_target) == 0) {
        s_target_unlinked = true;
    }
    return unlink(path);
}

static void test_successful_replacement(void)
{
    reset_hooks("success");
    make_dir(s_case_dir);
    write_bytes(s_target, s_old_rules, strlen(s_old_rules));

    assert(claw_event_router_write_rules_json_file(s_target, s_new_rules) == ESP_OK);
    expect_bytes(s_target, s_new_rules, strlen(s_new_rules));
    expect_absent(s_txn_dir);
    expect_absent(s_temp);
    expect_no_target_unlink();
    puts("PASS: replacement publishes new rules and removes transaction metadata");
}

static void test_missing_parent_is_created(void)
{
    reset_hooks("missing-parent");

    assert(claw_event_router_write_rules_json_file(s_target, s_new_rules) == ESP_OK);
    expect_bytes(s_target, s_new_rules, strlen(s_new_rules));
    expect_absent(s_txn_dir);
    expect_absent(s_temp);
    expect_no_target_unlink();
    puts("PASS: existing parent creation behavior is preserved");
}

static void test_publish_rename_failure(int error)
{
    char name[64];
    snprintf(name, sizeof(name), "publish-failure-%d", error);
    reset_hooks(name);
    make_dir(s_case_dir);
    write_bytes(s_target, s_old_rules, strlen(s_old_rules));
    s_publish_errno = error;

    /* This is the historical FAT EEXIST/ENOTEMPTY branch. The live rules must
     * survive, and the helper must not fall back to removing them. */
    const esp_err_t err = claw_event_router_write_rules_json_file(s_target, s_new_rules);
    assert(err != ESP_OK);
    expect_bytes(s_target, s_old_rules, strlen(s_old_rules));
    expect_absent(s_txn_dir);
    expect_absent(s_temp);
    expect_no_target_unlink();
    puts(error == EEXIST
         ? "PASS: injected publication EEXIST restores the original rules"
         : "PASS: injected publication ENOTEMPTY restores the original rules");
}

static void test_failed_rollback_retains_old_rules(void)
{
    reset_hooks("failed-rollback");
    make_dir(s_case_dir);
    write_bytes(s_target, s_old_rules, strlen(s_old_rules));
    s_publish_errno = EEXIST;
    s_fail_restore = true;

    assert(claw_event_router_write_rules_json_file(s_target, s_new_rules) == ESP_ERR_INVALID_STATE);
    expect_absent(s_target);
    expect_bytes(s_backup, s_old_rules, strlen(s_old_rules));
    expect_bytes(s_stage, s_new_rules, strlen(s_new_rules));
    expect_regular(s_journal);
    expect_no_target_unlink();
    puts("PASS: failed publication and rollback retain the exact original rules");
}

static void test_competing_target_is_never_overwritten(void)
{
    reset_hooks("competing-target");
    make_dir(s_case_dir);
    write_bytes(s_target, s_old_rules, strlen(s_old_rules));
    s_create_rival_on_publish = true;

    assert(claw_event_router_write_rules_json_file(s_target, s_new_rules) == ESP_ERR_INVALID_STATE);
    expect_bytes(s_target, s_rival_rules, strlen(s_rival_rules));
    expect_bytes(s_backup, s_old_rules, strlen(s_old_rules));
    expect_bytes(s_stage, s_new_rules, strlen(s_new_rules));
    expect_directory(s_txn_dir);
    expect_no_target_unlink();
    puts("PASS: a competing target modified at publication is never overwritten");
}

static void test_backup_rename_failure_is_cleaned_by_boot_scan(void)
{
    reset_hooks("backup-failure");
    make_dir(s_case_dir);
    write_bytes(s_target, s_old_rules, strlen(s_old_rules));
    s_backup_errno = EACCES;

    assert(claw_event_router_write_rules_json_file(s_target, s_new_rules) == ESP_ERR_INVALID_STATE);
    expect_bytes(s_target, s_old_rules, strlen(s_old_rules));
    expect_directory(s_txn_dir);
    expect_regular(s_stage);
    expect_regular(s_journal);
    expect_no_target_unlink();

    claw_utils_file_txn_scan_report_t report;
    assert(claw_utils_file_txn_scan(s_case_dir, &report) == ESP_OK);
    assert(report.transactions_found == 1);
    assert(report.cleaned == 1);
    assert(report.restored == 0);
    assert(report.retained == 0);
    expect_bytes(s_target, s_old_rules, strlen(s_old_rules));
    expect_absent(s_txn_dir);
    expect_no_target_unlink();
    puts("PASS: pre-publication failure keeps old rules and boot scan cleans the stage");
}

static void test_foreign_transaction_blocks_without_touching_rules(void)
{
    reset_hooks("foreign-transaction");
    make_dir(s_case_dir);
    write_bytes(s_target, s_old_rules, strlen(s_old_rules));
    make_dir(s_txn_dir);

    assert(claw_event_router_write_rules_json_file(s_target, s_new_rules) == ESP_ERR_INVALID_STATE);
    expect_bytes(s_target, s_old_rules, strlen(s_old_rules));
    expect_directory(s_txn_dir);
    expect_absent(s_stage);
    expect_absent(s_temp);
    expect_no_target_unlink();
    assert(rmdir(s_txn_dir) == 0);
    puts("PASS: an existing transaction directory blocks publication and preserves rules");
}

static void test_interrupted_after_publication_recovers_new_rules(void)
{
    reset_hooks("after-publication");
    make_dir(s_case_dir);
    write_bytes(s_target, s_old_rules, strlen(s_old_rules));

    const pid_t child = fork();
    assert(child >= 0);
    if (child == 0) {
        s_exit_after_publish = true;
        (void)claw_event_router_write_rules_json_file(s_target, s_new_rules);
        _exit(3);
    }
    int status = 0;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    expect_bytes(s_target, s_new_rules, strlen(s_new_rules));
    expect_directory(s_txn_dir);
    expect_absent(s_stage);
    expect_bytes(s_backup, s_old_rules, strlen(s_old_rules));

    claw_utils_file_txn_scan_report_t report;
    assert(claw_utils_file_txn_scan(s_case_dir, &report) == ESP_OK);
    assert(report.transactions_found == 1);
    assert(report.cleaned == 1);
    expect_bytes(s_target, s_new_rules, strlen(s_new_rules));
    expect_absent(s_txn_dir);
    expect_no_target_unlink();
    puts("PASS: exit after publication recovers the verified replacement on boot");
}

static void test_interrupted_between_renames_preserves_old_bytes(void)
{
    reset_hooks("between-renames");
    make_dir(s_case_dir);
    write_bytes(s_target, s_old_rules, strlen(s_old_rules));

    const pid_t child = fork();
    assert(child >= 0);
    if (child == 0) {
        s_exit_after_backup = true;
        (void)claw_event_router_write_rules_json_file(s_target, s_new_rules);
        _exit(3);
    }
    int status = 0;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    expect_absent(s_target);
    expect_directory(s_txn_dir);
    expect_bytes(s_backup, s_old_rules, strlen(s_old_rules));
    expect_bytes(s_stage, s_new_rules, strlen(s_new_rules));

    /* Current helper policy deliberately retains an ambiguous window rather
     * than publishing a candidate or deleting either version. The old user
     * rules remain byte-identical in the backup for explicit recovery. */
    claw_utils_file_txn_scan_report_t report;
    assert(claw_utils_file_txn_scan(s_case_dir, &report) == ESP_OK);
    assert(report.transactions_found == 1);
    assert(report.retained == 1);
    expect_absent(s_target);
    expect_bytes(s_backup, s_old_rules, strlen(s_old_rules));
    expect_bytes(s_stage, s_new_rules, strlen(s_new_rules));
    expect_no_target_unlink();
    puts("PASS: between-rename interruption retains both candidates (no destructive unlink)");
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    const int written = snprintf(s_root, sizeof(s_root), "%s", argv[1]);
    assert(written > 0 && (size_t)written < sizeof(s_root));

    test_successful_replacement();
    test_missing_parent_is_created();
    test_publish_rename_failure(EEXIST);
    test_publish_rename_failure(ENOTEMPTY);
    test_failed_rollback_retains_old_rules();
    test_competing_target_is_never_overwritten();
    test_backup_rename_failure_is_cleaned_by_boot_scan();
    test_foreign_transaction_blocks_without_touching_rules();
    test_interrupted_after_publication_recovers_new_rules();
    test_interrupted_between_renames_preserves_old_bytes();
    puts("PASS: all Event Router rule publication regressions");
    return 0;
}
