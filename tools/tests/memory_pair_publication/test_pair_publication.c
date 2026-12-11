/* Host fault-injection and restart-recovery tests for the two-file publication
 * helper.  All publication and recovery logic is the production source; only
 * libc seams (open/rename/unlink/fsync/fwrite) are redirected. */
#define _DARWIN_C_SOURCE
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "claw_utils_file.h"
#include "claw_utils_file_pair_journal.h"
#include "esp_err.h"
#include "esp_log.h"

#define PATH_CAP 1024

typedef struct {
    char case_dir[PATH_CAP];
    char first[PATH_CAP];
    char second[PATH_CAP];
    char dir[PATH_CAP];
    char stage[2][PATH_CAP];
    char backup[2][PATH_CAP];
    char journal[PATH_CAP];
} fixture_t;

static const char s_old_first[] = "{\"version\":3,\"summaries\":[],\"keyword_index\":{}}";
static const char s_new_first[] = "{\"version\":3,\"summaries\":[{\"summary_id\":1}],\"keyword_index\":{}}";
static const char s_old_second[] = "# Long-term Memory\n\nold rendered body\n";
static const char s_new_second[] = "# Long-term Memory\n\nnew rendered body with more facts\n";

/* Fault seams.  Counters are reset immediately before the operation under
 * test so call numbers are stable. */
int claw_test_open(const char *path, int flags, ...);
int claw_test_rename(const char *oldpath, const char *newpath);
int claw_test_unlink(const char *path);
int claw_test_fsync(int fd);
size_t claw_test_fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream);

static uint32_t s_fail_open_mask, s_fail_rename_mask, s_fail_unlink_mask;
static uint32_t s_fail_fsync_mask, s_fail_fwrite_mask;
static uint32_t s_exit_before_rename_mask, s_exit_after_rename_mask;
static unsigned s_open_calls, s_rename_calls, s_unlink_calls, s_fsync_calls, s_fwrite_calls;

static bool mask_hit(uint32_t mask, unsigned call)
{
    return call > 0 && call <= 32 && (mask & (1u << (call - 1))) != 0;
}

int claw_test_open(const char *path, int flags, ...)
{
    va_list ap;
    memset(&ap, 0, sizeof(ap));
    va_start(ap, flags);
    const int mode = va_arg(ap, int);
    va_end(ap);
    (void)path;
    ++s_open_calls;
    if (mask_hit(s_fail_open_mask, s_open_calls)) {
        errno = ENOSPC;
        return -1;
    }
    return open(path, flags, mode);
}

int claw_test_rename(const char *oldpath, const char *newpath)
{
    ++s_rename_calls;
    if (mask_hit(s_exit_before_rename_mask, s_rename_calls)) _exit(0);
    if (mask_hit(s_fail_rename_mask, s_rename_calls)) {
        errno = EIO;
        return -1;
    }
    const int result = rename(oldpath, newpath);
    if (mask_hit(s_exit_after_rename_mask, s_rename_calls)) _exit(0);
    return result;
}

int claw_test_unlink(const char *path)
{
    ++s_unlink_calls;
    if (mask_hit(s_fail_unlink_mask, s_unlink_calls)) {
        errno = EIO;
        return -1;
    }
    return unlink(path);
}

int claw_test_fsync(int fd)
{
    ++s_fsync_calls;
    if (mask_hit(s_fail_fsync_mask, s_fsync_calls)) {
        errno = EIO;
        return -1;
    }
    return fsync(fd);
}

size_t claw_test_fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream)
{
    ++s_fwrite_calls;
    if (mask_hit(s_fail_fwrite_mask, s_fwrite_calls)) {
        errno = ENOSPC;
        return 0;
    }
    return fwrite(ptr, size, nmemb, stream);
}

static void fault_reset(void)
{
    s_fail_open_mask = s_fail_rename_mask = s_fail_unlink_mask = 0;
    s_fail_fsync_mask = s_fail_fwrite_mask = 0;
    s_exit_before_rename_mask = s_exit_after_rename_mask = 0;
    s_open_calls = s_rename_calls = s_unlink_calls = s_fsync_calls = s_fwrite_calls = 0;
}

static char s_base[PATH_CAP];

static void fixture_init(fixture_t *fixture, const char *name)
{
    int written = snprintf(fixture->case_dir, sizeof(fixture->case_dir), "%s/%s", s_base, name);
    assert(written > 0 && (size_t)written < sizeof(fixture->case_dir));
    assert(mkdir(fixture->case_dir, 0775) == 0 || errno == EEXIST);
    written = snprintf(fixture->first, sizeof(fixture->first), "%s/memory_index.json",
                       fixture->case_dir);
    assert(written > 0 && (size_t)written < sizeof(fixture->first));
    written = snprintf(fixture->second, sizeof(fixture->second), "%s/MEMORY.md",
                       fixture->case_dir);
    assert(written > 0 && (size_t)written < sizeof(fixture->second));
    written = snprintf(fixture->dir, sizeof(fixture->dir), "%s%s", fixture->first,
                       CLAW_UTILS_PAIR_TXN_DIR_SUFFIX);
    assert(written > 0 && (size_t)written < sizeof(fixture->dir));
    for (unsigned i = 0; i < 2; ++i) {
        written = snprintf(fixture->stage[i], sizeof(fixture->stage[i]), "%s/%s", fixture->dir,
                           i == 0 ? CLAW_UTILS_PAIR_TXN_STAGE0_NAME
                                  : CLAW_UTILS_PAIR_TXN_STAGE1_NAME);
        assert(written > 0 && (size_t)written < sizeof(fixture->stage[i]));
        written = snprintf(fixture->backup[i], sizeof(fixture->backup[i]), "%s/%s", fixture->dir,
                           i == 0 ? CLAW_UTILS_PAIR_TXN_BACKUP0_NAME
                                  : CLAW_UTILS_PAIR_TXN_BACKUP1_NAME);
        assert(written > 0 && (size_t)written < sizeof(fixture->backup[i]));
    }
    written = snprintf(fixture->journal, sizeof(fixture->journal), "%s/%s", fixture->dir,
                       CLAW_UTILS_PAIR_TXN_JOURNAL_NAME);
    assert(written > 0 && (size_t)written < sizeof(fixture->journal));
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
    if (fd < 0) fprintf(stderr, "missing file: %s\n", path);
    assert(fd >= 0);
    size_t offset = 0;
    for (;;) {
        const ssize_t got = read(fd, buffer + offset, sizeof(buffer) - offset);
        assert(got >= 0);
        if (got == 0) break;
        offset += (size_t)got;
        assert(offset <= sizeof(buffer));
    }
    if (offset != size) fprintf(stderr, "size mismatch %s: got=%zu want=%zu\n", path, offset, size);
    assert(offset == size);
    assert(memcmp(buffer, data, size) == 0);
    assert(close(fd) == 0);
}

static void expect_absent(const char *path)
{
    struct stat st;
    const int rc = lstat(path, &st);
    assert(rc != 0 && errno == ENOENT);
}

static void expect_directory(const char *path)
{
    struct stat st;
    assert(lstat(path, &st) == 0 && S_ISDIR(st.st_mode));
}

static void expect_regular(const char *path)
{
    struct stat st;
    assert(lstat(path, &st) == 0 && S_ISREG(st.st_mode));
}

static void expect_old_pair(const fixture_t *fixture)
{
    expect_bytes(fixture->first, s_old_first, sizeof(s_old_first));
    expect_bytes(fixture->second, s_old_second, sizeof(s_old_second));
}

static void expect_new_pair(const fixture_t *fixture)
{
    expect_bytes(fixture->first, s_new_first, sizeof(s_new_first));
    expect_bytes(fixture->second, s_new_second, sizeof(s_new_second));
}

static void expect_resolved(const fixture_t *fixture,
                            claw_utils_file_pair_recovery_t expected)
{
    claw_utils_file_pair_recovery_t action = CLAW_UTILS_FILE_PAIR_RETAINED;
    const esp_err_t recover_err =
        claw_utils_file_pair_txn_recover(fixture->first, fixture->second, &action);
    if (recover_err != ESP_OK || action != expected) {
        fprintf(stderr, "recover %s: err=%d action=%d expected=%d\n",
                fixture->case_dir, recover_err, (int)action, (int)expected);
    }
    assert(recover_err == ESP_OK);
    assert(action == expected);
    expect_absent(fixture->dir);
}

static void put_journal(const fixture_t *fixture, uint8_t phase, uint8_t flags,
                        const void *old0, size_t old0_size,
                        const void *new0, size_t new0_size,
                        const void *old1, size_t old1_size,
                        const void *new1, size_t new1_size)
{
    uint8_t record[CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE];
    const bool existed0 = (flags & CLAW_UTILS_PAIR_FLAG_FIRST_EXISTED) != 0;
    const bool existed1 = (flags & CLAW_UTILS_PAIR_FLAG_SECOND_EXISTED) != 0;
    assert(claw_utils_file_pair_journal_encode(
        phase, flags, "memory_index.json", "MEMORY.md",
        existed0 ? old0_size : 0,
        existed0 ? claw_utils_pair_crc32(old0, old0_size) : 0,
        new0_size, claw_utils_pair_crc32(new0, new0_size),
        existed1 ? old1_size : 0,
        existed1 ? claw_utils_pair_crc32(old1, old1_size) : 0,
        new1_size, claw_utils_pair_crc32(new1, new1_size),
        record, sizeof(record)));
    write_bytes(fixture->journal, record, sizeof(record));
}

/* Fabricate the previous (v1) wire format: prior sizes but no prior CRCs. */
static void put_journal_v1(const fixture_t *fixture, uint8_t phase, uint8_t flags,
                           const void *old0, size_t old0_size,
                           const void *new0, size_t new0_size,
                           const void *old1, size_t old1_size,
                           const void *new1, size_t new1_size)
{
    (void)old0;
    (void)old1;
    uint8_t record[CLAW_UTILS_PAIR_JOURNAL_V1_RECORD_SIZE];
    assert(claw_utils_file_pair_journal_encode_v1(
        phase, flags, "memory_index.json", "MEMORY.md",
        (flags & CLAW_UTILS_PAIR_FLAG_FIRST_EXISTED) ? old0_size : 0,
        new0_size, claw_utils_pair_crc32(new0, new0_size),
        (flags & CLAW_UTILS_PAIR_FLAG_SECOND_EXISTED) ? old1_size : 0,
        new1_size, claw_utils_pair_crc32(new1, new1_size),
        record, sizeof(record)));
    write_bytes(fixture->journal, record, sizeof(record));
}

static const uint8_t s_flags_both =
    CLAW_UTILS_PAIR_FLAG_FIRST_EXISTED | CLAW_UTILS_PAIR_FLAG_SECOND_EXISTED;

static void prepare_pair(fixture_t *fixture, const char *name)
{
    fixture_init(fixture, name);
    write_bytes(fixture->first, s_old_first, sizeof(s_old_first));
    write_bytes(fixture->second, s_old_second, sizeof(s_old_second));
}

static esp_err_t publish_pair(const fixture_t *fixture)
{
    return claw_utils_file_pair_publish(fixture->first, s_new_first, sizeof(s_new_first),
                                        fixture->second, s_new_second, sizeof(s_new_second));
}

static void test_publication_lifecycle(void)
{
    fixture_t fixture;
    prepare_pair(&fixture, "lifecycle");

    fault_reset();
    assert(publish_pair(&fixture) == ESP_OK);
    expect_new_pair(&fixture);
    expect_absent(fixture.dir);
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_NOT_FOUND);

    claw_utils_file_pair_txn_t txn = NULL;
    assert(claw_utils_file_pair_txn_begin(fixture.first, fixture.second, &txn) == ESP_OK);
    expect_directory(fixture.dir);
    expect_regular(fixture.journal);
    assert(claw_utils_file_pair_txn_write(txn, 0, "staged", 6) == ESP_OK);
    assert(claw_utils_file_pair_txn_write(txn, 1, "staged2", 7) == ESP_OK);
    expect_new_pair(&fixture);  /* staging never touches live names */
    claw_utils_file_pair_txn_abort(txn);
    expect_new_pair(&fixture);
    expect_absent(fixture.dir);

    /* Zero-length replacement is still a published pair. */
    fixture_t empty;
    fixture_init(&empty, "empty");
    write_bytes(empty.first, "", 0);
    write_bytes(empty.second, "old", 3);
    assert(claw_utils_file_pair_publish(empty.first, NULL, 0, empty.second, "", 0) == ESP_OK);
    expect_bytes(empty.first, "", 0);
    expect_bytes(empty.second, "", 0);
    expect_absent(empty.dir);

    /* Both targets absent is also supported. */
    fixture_t created;
    fixture_init(&created, "created");
    assert(claw_utils_file_pair_publish(created.first, "one", 3,
                                        created.second, "two", 3) == ESP_OK);
    expect_bytes(created.first, "one", 3);
    expect_bytes(created.second, "two", 3);
    expect_absent(created.dir);

    puts("PASS: pair staging hides both names, commit publishes both, abort restores prior pair");
}

static void test_invalid_inputs(void)
{
    claw_utils_file_pair_txn_t txn = NULL;
    assert(claw_utils_file_pair_txn_begin(NULL, "b", &txn) == ESP_ERR_INVALID_ARG);
    assert(claw_utils_file_pair_txn_begin("a", NULL, &txn) == ESP_ERR_INVALID_ARG);
    assert(claw_utils_file_pair_txn_begin("a", "a", &txn) == ESP_ERR_INVALID_ARG);
    assert(claw_utils_file_pair_txn_begin("/one/a", "/two/b", &txn) == ESP_ERR_INVALID_ARG);
    assert(claw_utils_file_pair_txn_begin("dir/", "dir/", &txn) == ESP_ERR_INVALID_ARG);
    assert(claw_utils_file_pair_publish("a", NULL, 1, "b", "x", 1) == ESP_ERR_INVALID_ARG);
    assert(claw_utils_file_pair_publish("a", "x", 1, "b", NULL, 1) == ESP_ERR_INVALID_ARG);
    claw_utils_file_pair_recovery_t action = CLAW_UTILS_FILE_PAIR_RETAINED;
    assert(claw_utils_file_pair_txn_recover(NULL, "b", &action) == ESP_ERR_INVALID_ARG);
    puts("PASS: invalid pair names and buffers are rejected before filesystem access");
}

static void test_stage_faults(void)
{
    fixture_t fixture;

    prepare_pair(&fixture, "stage-write");
    fault_reset();
    s_fail_fwrite_mask = 1u << 0;  /* first staged write */
    assert(publish_pair(&fixture) != ESP_OK);
    expect_old_pair(&fixture);
    expect_absent(fixture.dir);

    prepare_pair(&fixture, "stage-sync");
    fault_reset();
    s_fail_fsync_mask = 1u << 1;  /* first stage close sync (journal create is call 1) */
    assert(publish_pair(&fixture) != ESP_OK);
    expect_old_pair(&fixture);
    expect_absent(fixture.dir);

    prepare_pair(&fixture, "journal-create");
    fault_reset();
    s_fail_open_mask = 1u << 0;  /* exclusive journal creation */
    assert(publish_pair(&fixture) != ESP_OK);
    expect_old_pair(&fixture);
    expect_absent(fixture.dir);

    prepare_pair(&fixture, "stage-open");
    fault_reset();
    s_fail_open_mask = 1u << 1;  /* first stage creation */
    assert(publish_pair(&fixture) != ESP_OK);
    expect_old_pair(&fixture);
    expect_absent(fixture.dir);

    prepare_pair(&fixture, "retained-acquire");
    fault_reset();
    assert(publish_pair(&fixture) == ESP_OK);
    claw_utils_file_pair_txn_t blocked = NULL;
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.journal, "foreign", 7);
    assert(claw_utils_file_pair_txn_begin(fixture.first, fixture.second, &blocked) ==
           ESP_ERR_INVALID_STATE);
    expect_new_pair(&fixture);
    expect_directory(fixture.dir);

    puts("PASS: stage write/sync/open and journal-creation faults retain the prior pair");
}

static void stage_pair(const fixture_t *fixture, claw_utils_file_pair_txn_t *txn)
{
    *txn = NULL;
    assert(claw_utils_file_pair_txn_begin(fixture->first, fixture->second, txn) == ESP_OK);
    assert(claw_utils_file_pair_txn_write(*txn, 0, s_new_first, sizeof(s_new_first)) == ESP_OK);
    assert(claw_utils_file_pair_txn_write(*txn, 1, s_new_second, sizeof(s_new_second)) == ESP_OK);
    fault_reset();
}

static void test_runtime_faults(void)
{
    fixture_t fixture;
    claw_utils_file_pair_txn_t txn = NULL;

    /* Commit rename order after the staging reset:
     *   1 target0 -> old.0, 2 new.0 -> target0,
     *   3 target1 -> old.1, 4 new.1 -> target1.
     * Journal open order: 1 PREPARED, 2 FIRST_BACKED_UP, 3 FIRST_PUBLISHED,
     *   4 SECOND_BACKED_UP, 5 COMMITTED.
     * Cleanup unlink order: 1 old.0, 2 old.1, 3 journal. */
    struct {
        const char *name;
        uint32_t rename_mask;
        uint32_t open_mask;
        uint32_t unlink_mask;
        bool expected_ok;
        bool retained;
    } cases[] = {
        {"backup0-rename", 1u << 0, 0, 0, false, false},
        {"publish0-rename", 1u << 1, 0, 0, false, false},
        {"backup1-rename", 1u << 2, 0, 0, false, false},
        {"publish1-rename", 1u << 3, 0, 0, false, false},
        {"prepared-journal", 0, 1u << 0, 0, false, false},
        {"backedup0-journal", 0, 1u << 1, 0, false, false},
        {"published0-journal", 0, 1u << 2, 0, false, false},
        {"backedup1-journal", 0, 1u << 3, 0, false, false},
        {"committed-journal", 0, 1u << 4, 0, true, true},
        {"cleanup-backup0", 0, 0, 1u << 0, true, true},
        {"cleanup-journal", 0, 0, 1u << 2, true, true},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        prepare_pair(&fixture, cases[i].name);
        stage_pair(&fixture, &txn);
        s_fail_rename_mask = cases[i].rename_mask;
        s_fail_open_mask = cases[i].open_mask;
        s_fail_unlink_mask = cases[i].unlink_mask;
        const esp_err_t err = claw_utils_file_pair_txn_commit(txn);
        if (cases[i].expected_ok) {
            assert(err == ESP_OK);
            expect_new_pair(&fixture);
        } else {
            assert(err != ESP_OK);
            expect_old_pair(&fixture);
        }
        if (cases[i].retained) {
            expect_directory(fixture.dir);
        } else {
            expect_absent(fixture.dir);
        }
    }

    /* A second fault while rolling back leaves an unresolved state, but the
     * live pair is never reported as successfully published. */
    prepare_pair(&fixture, "rollback-fault");
    stage_pair(&fixture, &txn);
    s_fail_rename_mask = (1u << 1) | (1u << 2);  /* publish0 and its restore */
    assert(claw_utils_file_pair_txn_commit(txn) == ESP_ERR_INVALID_STATE);
    expect_regular(fixture.backup[0]);
    expect_absent(fixture.first);
    expect_regular(fixture.second);
    fault_reset();
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) == ESP_OK);
    expect_old_pair(&fixture);
    expect_absent(fixture.dir);

    /* Cleanup failures after a verified publication are not reported as a
     * failed write; recovery keeps the verified new pair. */
    prepare_pair(&fixture, "cleanup-recover");
    stage_pair(&fixture, &txn);
    s_fail_unlink_mask = 1u << 1;  /* old.1 removal */
    assert(claw_utils_file_pair_txn_commit(txn) == ESP_OK);
    expect_new_pair(&fixture);
    expect_directory(fixture.dir);
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_CLEANED_COMMITTED);
    expect_new_pair(&fixture);

    puts("PASS: rename/journal/remove faults either restore the prior pair or retain evidence");
}

static void test_restart_states(void)
{
    /* Crash at each rename boundary in a child process; the parent then runs
     * the production recovery exactly as a reboot would. */
    struct {
        const char *name;
        uint32_t exit_after;
        bool keep_old;
    } cases[] = {
        {"crash-after-backup0", 1u << 0, true},
        {"crash-after-publish0", 1u << 1, true},
        {"crash-after-backup1", 1u << 2, true},
        {"crash-after-publish1", 1u << 3, false},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        fixture_t fixture;
        prepare_pair(&fixture, cases[i].name);
        const pid_t pid = fork();
        assert(pid >= 0);
        if (pid == 0) {
            fault_reset();
            s_exit_after_rename_mask = cases[i].exit_after;
            (void)publish_pair(&fixture);
            _exit(0);
        }
        int status = 0;
        assert(waitpid(pid, &status, 0) == pid);
        assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        expect_directory(fixture.dir);
        claw_utils_file_pair_recovery_t action = CLAW_UTILS_FILE_PAIR_RETAINED;
        assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, &action) == ESP_OK);
        assert(action == (cases[i].keep_old ? CLAW_UTILS_FILE_PAIR_RESTORED
                                            : CLAW_UTILS_FILE_PAIR_CLEANED_COMMITTED));
        if (cases[i].keep_old) {
            expect_old_pair(&fixture);
        } else {
            expect_new_pair(&fixture);
        }
        expect_absent(fixture.dir);
    }

    /* Crash before the first publish rename: backup moved, first name absent. */
    {
        fixture_t fixture;
        prepare_pair(&fixture, "crash-before-publish0");
        const pid_t pid = fork();
        assert(pid >= 0);
        if (pid == 0) {
            fault_reset();
            s_exit_before_rename_mask = 1u << 1;
            (void)publish_pair(&fixture);
            _exit(0);
        }
        int status = 0;
        assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status));
        expect_absent(fixture.first);
        expect_regular(fixture.backup[0]);
        expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_RESTORED);
        expect_old_pair(&fixture);
    }

    /* Crash between moving the second target and publishing it. */
    {
        fixture_t fixture;
        prepare_pair(&fixture, "crash-before-publish1");
        const pid_t pid = fork();
        assert(pid >= 0);
        if (pid == 0) {
            fault_reset();
            s_exit_before_rename_mask = 1u << 3;
            (void)publish_pair(&fixture);
            _exit(0);
        }
        int status = 0;
        assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status));
        expect_bytes(fixture.first, s_new_first, sizeof(s_new_first));
        expect_absent(fixture.second);
        expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_RESTORED);
        expect_old_pair(&fixture);
    }

    puts("PASS: restart at every rename boundary resolves to the prior or the verified new pair");
}

static void test_recovery_matrix(void)
{
    fixture_t fixture;

    /* PREPARED: both stages written, no rename yet. */
    fixture_init(&fixture, "recover-prepared");
    write_bytes(fixture.first, s_old_first, sizeof(s_old_first));
    write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.stage[0], s_new_first, sizeof(s_new_first));
    write_bytes(fixture.stage[1], s_new_second, sizeof(s_new_second));
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_PREPARED, s_flags_both,
                s_old_first, sizeof(s_old_first), s_new_first, sizeof(s_new_first),
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_CLEANED_ABORTED);
    expect_old_pair(&fixture);

    /* FIRST_BACKED_UP: first target moved aside, nothing published. */
    fixture_init(&fixture, "recover-backup0");
    write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], s_old_first, sizeof(s_old_first));
    write_bytes(fixture.stage[0], s_new_first, sizeof(s_new_first));
    write_bytes(fixture.stage[1], s_new_second, sizeof(s_new_second));
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_BACKED_UP, s_flags_both,
                s_old_first, sizeof(s_old_first), s_new_first, sizeof(s_new_first),
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_RESTORED);
    expect_old_pair(&fixture);

    /* FIRST_PUBLISHED: first replacement live, second target still old. */
    fixture_init(&fixture, "recover-publish0");
    write_bytes(fixture.first, s_new_first, sizeof(s_new_first));
    write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], s_old_first, sizeof(s_old_first));
    write_bytes(fixture.stage[1], s_new_second, sizeof(s_new_second));
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED, s_flags_both,
                s_old_first, sizeof(s_old_first), s_new_first, sizeof(s_new_first),
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_RESTORED);
    expect_old_pair(&fixture);

    /* SECOND_BACKED_UP: both prior names moved aside, second not live. */
    fixture_init(&fixture, "recover-backup1");
    write_bytes(fixture.first, s_new_first, sizeof(s_new_first));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], s_old_first, sizeof(s_old_first));
    write_bytes(fixture.backup[1], s_old_second, sizeof(s_old_second));
    write_bytes(fixture.stage[1], s_new_second, sizeof(s_new_second));
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_SECOND_BACKED_UP, s_flags_both,
                s_old_first, sizeof(s_old_first), s_new_first, sizeof(s_new_first),
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_RESTORED);
    expect_old_pair(&fixture);

    /* Crash after the second publish but before COMMITTED: verified new pair. */
    fixture_init(&fixture, "recover-both-published");
    write_bytes(fixture.first, s_new_first, sizeof(s_new_first));
    write_bytes(fixture.second, s_new_second, sizeof(s_new_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], s_old_first, sizeof(s_old_first));
    write_bytes(fixture.backup[1], s_old_second, sizeof(s_old_second));
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_SECOND_BACKED_UP, s_flags_both,
                s_old_first, sizeof(s_old_first), s_new_first, sizeof(s_new_first),
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_CLEANED_COMMITTED);
    expect_new_pair(&fixture);

    /* COMMITTED with interrupted cleanup (no backups left). */
    fixture_init(&fixture, "recover-committed-clean");
    write_bytes(fixture.first, s_new_first, sizeof(s_new_first));
    write_bytes(fixture.second, s_new_second, sizeof(s_new_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_COMMITTED, s_flags_both,
                s_old_first, sizeof(s_old_first), s_new_first, sizeof(s_new_first),
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_CLEANED_COMMITTED);
    expect_new_pair(&fixture);

    /* Prior pair already restored, only metadata/stage leftover. */
    fixture_init(&fixture, "recover-old-leftover");
    write_bytes(fixture.first, s_old_first, sizeof(s_old_first));
    write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.stage[1], s_new_second, sizeof(s_new_second));
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED, s_flags_both,
                s_old_first, sizeof(s_old_first), s_new_first, sizeof(s_new_first),
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_CLEANED_ABORTED);
    expect_old_pair(&fixture);

    puts("PASS: recovery resolves prepared/backed-up/published/committed states");
}

static void test_same_size_content(void)
{
    /* Equal lengths force recovery to compare content, not just size. */
    static const char old_first[] = "AAAAAAAAAAAAAAAA";
    static const char new_first[] = "BBBBBBBBBBBBBBBB";
    fixture_t fixture;

    fixture_init(&fixture, "same-size-publish0");
    write_bytes(fixture.first, new_first, sizeof(new_first) - 1);
    write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], old_first, sizeof(old_first) - 1);
    write_bytes(fixture.stage[1], s_new_second, sizeof(s_new_second));
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED, s_flags_both,
                old_first, sizeof(old_first) - 1, new_first, sizeof(new_first) - 1,
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_RESTORED);
    expect_bytes(fixture.first, old_first, sizeof(old_first) - 1);
    expect_bytes(fixture.second, s_old_second, sizeof(s_old_second));

    fixture_init(&fixture, "same-size-committed");
    write_bytes(fixture.first, new_first, sizeof(new_first) - 1);
    write_bytes(fixture.second, s_new_second, sizeof(s_new_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], old_first, sizeof(old_first) - 1);
    write_bytes(fixture.backup[1], s_old_second, sizeof(s_old_second));
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_SECOND_BACKED_UP, s_flags_both,
                old_first, sizeof(old_first) - 1, new_first, sizeof(new_first) - 1,
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_CLEANED_COMMITTED);
    expect_bytes(fixture.first, new_first, sizeof(new_first) - 1);
    expect_bytes(fixture.second, s_new_second, sizeof(s_new_second));

    puts("PASS: equal-size old/new content is distinguished by the staged CRC");
}

static void test_created_pair_recovery(void)
{
    fixture_t fixture;

    /* Neither target existed before publication; a crash after the first
     * publish must remove that orphan and keep both names absent. */
    fixture_init(&fixture, "created-partial");
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.stage[1], "second", 6);
    write_bytes(fixture.first, "first", 5);
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_BACKED_UP, 0,
                NULL, 0, "first", 5, NULL, 0, "second", 6);
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_RESTORED);
    expect_absent(fixture.first);
    expect_absent(fixture.second);

    /* Crash after both publishes but before COMMITTED: both names were new,
     * so no backup is required and the verified pair is kept. */
    fixture_init(&fixture, "created-both");
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.first, "first", 5);
    write_bytes(fixture.second, "second", 6);
    write_bytes(fixture.backup[0], "x", 1);  /* unexpected for a create-only pair */
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_SECOND_BACKED_UP, 0,
                NULL, 0, "first", 5, NULL, 0, "second", 6);
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_bytes(fixture.first, "first", 5);
    expect_regular(fixture.journal);

    puts("PASS: created (absent-before) pairs restore or retain without inventing old bytes");
}

static void test_stale_metadata(void)
{
    fixture_t fixture;

    /* A cleanup that removed the journal last but could not rmdir leaves an
     * empty directory; removing it must not touch either live target. */
    prepare_pair(&fixture, "stale-empty");
    assert(mkdir(fixture.dir, 0775) == 0);
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_CLEANED_STALE);
    expect_old_pair(&fixture);

    /* Journal-only acquisition (crash before either stage) is aborted. */
    fixture_init(&fixture, "stale-journal-only");
    write_bytes(fixture.first, s_old_first, sizeof(s_old_first));
    write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_STAGING, 0, NULL, 0, "", 0, NULL, 0, "", 0);
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_CLEANED_ABORTED);
    expect_old_pair(&fixture);

    puts("PASS: empty leftover metadata is removed without touching the live pair");
}

static void test_recovery_retains(void)
{
    fixture_t fixture;
    uint8_t record[CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE];

    /* Corrupt CRC. */
    fixture_init(&fixture, "retain-crc");
    write_bytes(fixture.first, s_new_first, sizeof(s_new_first));
    write_bytes(fixture.second, s_new_second, sizeof(s_new_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_COMMITTED, s_flags_both,
                s_old_first, sizeof(s_old_first), s_new_first, sizeof(s_new_first),
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    {
        const int fd = open(fixture.journal, O_RDONLY);
        assert(fd >= 0 && read(fd, record, sizeof(record)) == (ssize_t)sizeof(record));
        assert(close(fd) == 0);
    }
    record[CLAW_UTILS_PAIR_JOURNAL_OFF_SECOND_NAME] ^= 0x5a;
    write_bytes(fixture.journal, record, sizeof(record));
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_regular(fixture.journal);
    expect_new_pair(&fixture);

    /* Foreign entry. */
    fixture_init(&fixture, "retain-foreign");
    write_bytes(fixture.first, s_new_first, sizeof(s_new_first));
    write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.stage[1], s_new_second, sizeof(s_new_second));
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED, s_flags_both,
                s_old_first, sizeof(s_old_first), s_new_first, sizeof(s_new_first),
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    {
        char foreign[PATH_CAP];
        const int n = snprintf(foreign, sizeof(foreign), "%s/foreign", fixture.dir);
        assert(n > 0 && (size_t)n < sizeof(foreign));
        write_bytes(foreign, "x", 1);
    }
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_regular(fixture.journal);
    expect_regular(fixture.stage[1]);
    expect_bytes(fixture.first, s_new_first, sizeof(s_new_first));

    /* Journal names a different partner. */
    fixture_init(&fixture, "retain-name");
    write_bytes(fixture.first, s_old_first, sizeof(s_old_first));
    write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    assert(claw_utils_file_pair_journal_encode(
        CLAW_UTILS_PAIR_PHASE_PREPARED, s_flags_both,
        "memory_index.json", "other.md",
        sizeof(s_old_first), claw_utils_pair_crc32(s_old_first, sizeof(s_old_first)),
        sizeof(s_new_first), claw_utils_pair_crc32(s_new_first, sizeof(s_new_first)),
        sizeof(s_old_second), claw_utils_pair_crc32(s_old_second, sizeof(s_old_second)),
        sizeof(s_new_second), claw_utils_pair_crc32(s_new_second, sizeof(s_new_second)),
        record, sizeof(record)));
    write_bytes(fixture.journal, record, sizeof(record));
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_regular(fixture.journal);
    expect_old_pair(&fixture);

    /* First target is a directory: ambiguous, nothing touched. */
    fixture_init(&fixture, "retain-target-dir");
    assert(mkdir(fixture.first, 0775) == 0);
    write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.stage[1], s_new_second, sizeof(s_new_second));
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED, s_flags_both,
                s_old_first, sizeof(s_old_first), s_new_first, sizeof(s_new_first),
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_directory(fixture.first);
    expect_regular(fixture.journal);

    /* Backup does not match the recorded prior size. */
    fixture_init(&fixture, "retain-backup-size");
    write_bytes(fixture.first, s_new_first, sizeof(s_new_first));
    write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], "short", 5);
    write_bytes(fixture.stage[1], s_new_second, sizeof(s_new_second));
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED, s_flags_both,
                s_old_first, sizeof(s_old_first), s_new_first, sizeof(s_new_first),
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_bytes(fixture.backup[0], "short", 5);
    expect_regular(fixture.journal);

    /* Missing journal. */
    fixture_init(&fixture, "retain-no-journal");
    write_bytes(fixture.first, s_old_first, sizeof(s_old_first));
    write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.stage[0], s_new_first, sizeof(s_new_first));
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_regular(fixture.stage[0]);
    expect_old_pair(&fixture);

    /* A target that cannot be read must not be mistaken for old bytes: with
     * equal sizes that would discard the backup and leave a mixed pair. */
    if (geteuid() != 0) {
        static const char old_first[] = "AAAAAAAAAAAAAAAA";
        static const char new_first[] = "BBBBBBBBBBBBBBBB";
        fixture_init(&fixture, "retain-unreadable");
        write_bytes(fixture.first, new_first, sizeof(new_first) - 1);
        write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
        assert(mkdir(fixture.dir, 0775) == 0);
        write_bytes(fixture.backup[0], old_first, sizeof(old_first) - 1);
        write_bytes(fixture.stage[1], s_new_second, sizeof(s_new_second));
        put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED, s_flags_both,
                    old_first, sizeof(old_first) - 1, new_first, sizeof(new_first) - 1,
                    s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
        assert(chmod(fixture.first, 0) == 0);
        assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
               ESP_ERR_INVALID_STATE);
        assert(chmod(fixture.first, 0600) == 0);
        expect_bytes(fixture.first, new_first, sizeof(new_first) - 1);
        expect_bytes(fixture.backup[0], old_first, sizeof(old_first) - 1);
        expect_regular(fixture.journal);
    }

    puts("PASS: corrupt/foreign/mismatched pair transactions are retained untouched");
}

/* A same-size backup is accepted only when its prior CRC matches.  A stale or
 * corrupt same-size file must never be restored or deleted as prior bytes. */
static void test_same_size_old_crc(void)
{
    static const char old_first[] = "AAAAAAAAAAAAAAAA";
    static const char new_first[] = "BBBBBBBBBBBBBBBB";
    static const char corrupt_first[] = "CCCCCCCCCCCCCCCC";
    fixture_t fixture;

    /* Corrupt same-size backup while the first target holds the replacement. */
    prepare_pair(&fixture, "oldcrc-corrupt-backup");
    write_bytes(fixture.first, new_first, sizeof(new_first) - 1);
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], corrupt_first, sizeof(corrupt_first) - 1);
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED, s_flags_both,
                old_first, sizeof(old_first) - 1, new_first, sizeof(new_first) - 1,
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_bytes(fixture.first, new_first, sizeof(new_first) - 1);
    expect_bytes(fixture.backup[0], corrupt_first, sizeof(corrupt_first) - 1);
    expect_regular(fixture.journal);

    /* A same-size third state is neither prior nor replacement: retain. */
    fixture_init(&fixture, "oldcrc-unknown-target");
    write_bytes(fixture.first, corrupt_first, sizeof(corrupt_first) - 1);
    write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], old_first, sizeof(old_first) - 1);
    write_bytes(fixture.stage[1], s_new_second, sizeof(s_new_second));
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED, s_flags_both,
                old_first, sizeof(old_first) - 1, new_first, sizeof(new_first) - 1,
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_bytes(fixture.first, corrupt_first, sizeof(corrupt_first) - 1);
    expect_bytes(fixture.backup[0], old_first, sizeof(old_first) - 1);
    expect_regular(fixture.journal);

    /* Interrupted cleanup must not delete a same-size corrupt backup. */
    fixture_init(&fixture, "oldcrc-cleanup-corrupt");
    write_bytes(fixture.first, new_first, sizeof(new_first) - 1);
    write_bytes(fixture.second, s_new_second, sizeof(s_new_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], corrupt_first, sizeof(corrupt_first) - 1);
    write_bytes(fixture.backup[1], s_old_second, sizeof(s_old_second));
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_COMMITTED, s_flags_both,
                old_first, sizeof(old_first) - 1, new_first, sizeof(new_first) - 1,
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_bytes(fixture.first, new_first, sizeof(new_first) - 1);
    expect_bytes(fixture.second, s_new_second, sizeof(s_new_second));
    expect_bytes(fixture.backup[0], corrupt_first, sizeof(corrupt_first) - 1);
    expect_regular(fixture.journal);

    puts("PASS: prior CRC rejects same-size corrupt backups before restore/cleanup");
}

/* Wire-format corruption: wrong length for the recorded version, padding, and
 * an unreadable journal are all retained without touching the pair. */
static void test_journal_format_errors(void)
{
    fixture_t fixture;
    uint8_t v1[CLAW_UTILS_PAIR_JOURNAL_V1_RECORD_SIZE];
    uint8_t v2[CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE];
    uint8_t padded[CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE];

    assert(claw_utils_file_pair_journal_encode_v1(
        CLAW_UTILS_PAIR_PHASE_PREPARED, s_flags_both,
        "memory_index.json", "MEMORY.md",
        sizeof(s_old_first), sizeof(s_new_first),
        claw_utils_pair_crc32(s_new_first, sizeof(s_new_first)),
        sizeof(s_old_second), sizeof(s_new_second),
        claw_utils_pair_crc32(s_new_second, sizeof(s_new_second)),
        v1, sizeof(v1)));
    assert(claw_utils_file_pair_journal_encode(
        CLAW_UTILS_PAIR_PHASE_PREPARED, s_flags_both,
        "memory_index.json", "MEMORY.md",
        sizeof(s_old_first), claw_utils_pair_crc32(s_old_first, sizeof(s_old_first)),
        sizeof(s_new_first), claw_utils_pair_crc32(s_new_first, sizeof(s_new_first)),
        sizeof(s_old_second), claw_utils_pair_crc32(s_old_second, sizeof(s_old_second)),
        sizeof(s_new_second), claw_utils_pair_crc32(s_new_second, sizeof(s_new_second)),
        v2, sizeof(v2)));

    /* v2 record truncated by one byte. */
    prepare_pair(&fixture, "format-v2-truncated");
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.journal, v2, sizeof(v2) - 1);
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_old_pair(&fixture);
    expect_regular(fixture.journal);

    /* A v2 record cut down to the v1 length is not a v1 record. */
    prepare_pair(&fixture, "format-v2-at-v1-length");
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.journal, v2, sizeof(v1));
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_old_pair(&fixture);
    expect_regular(fixture.journal);

    /* A v1 record padded to the v2 length is corrupt, not a newer record. */
    prepare_pair(&fixture, "format-v1-padded");
    assert(mkdir(fixture.dir, 0775) == 0);
    memset(padded, 0, sizeof(padded));
    memcpy(padded, v1, sizeof(v1));
    write_bytes(fixture.journal, padded, sizeof(padded));
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_old_pair(&fixture);
    expect_regular(fixture.journal);

    if (geteuid() != 0) {
        /* An unreadable journal is a read error, not an empty/old state. */
        prepare_pair(&fixture, "format-journal-unreadable");
        assert(mkdir(fixture.dir, 0775) == 0);
        write_bytes(fixture.journal, v2, sizeof(v2));
        assert(chmod(fixture.journal, 0) == 0);
        assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
               ESP_ERR_INVALID_STATE);
        assert(chmod(fixture.journal, 0600) == 0);
        expect_old_pair(&fixture);
        expect_regular(fixture.journal);
    }

    puts("PASS: wrong-length, padded and unreadable journals are retained");
}

/* Legacy v1 journals are still readable, but they never prove prior bytes:
 * only states that need no old-content proof are resolved, and no v1 backup
 * is restored or deleted. */
static void test_v1_journal_policy(void)
{
    static const char old_first[] = "AAAAAAAAAAAAAAAA";
    static const char new_first[] = "BBBBBBBBBBBBBBBB";
    fixture_t fixture;

    /* PREPARED is written before the first rename, but a later journal-update
     * failure can leave it stale after a backup rename.  v1 cannot prove the
     * live names, so this state is retained rather than cleaned by phase. */
    prepare_pair(&fixture, "v1-prepared");
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.stage[0], s_new_first, sizeof(s_new_first));
    write_bytes(fixture.stage[1], s_new_second, sizeof(s_new_second));
    put_journal_v1(&fixture, CLAW_UTILS_PAIR_PHASE_PREPARED, s_flags_both,
                   s_old_first, sizeof(s_old_first), s_new_first, sizeof(s_new_first),
                   s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_old_pair(&fixture);
    expect_regular(fixture.stage[0]);
    expect_regular(fixture.journal);

    /* STAGING: same, even with partially written stages. */
    fixture_init(&fixture, "v1-staging");
    write_bytes(fixture.first, s_old_first, sizeof(s_old_first));
    write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.stage[0], s_new_first, sizeof(s_new_first));
    put_journal_v1(&fixture, CLAW_UTILS_PAIR_PHASE_STAGING, s_flags_both,
                   s_old_first, sizeof(s_old_first), s_new_first, sizeof(s_new_first),
                   s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_CLEANED_ABORTED);
    expect_old_pair(&fixture);

    /* FIRST_BACKED_UP with a same-size old backup: size is not proof, so the
     * target stays absent and every artifact is left in place. */
    fixture_init(&fixture, "v1-backup-same-size");
    write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], old_first, sizeof(old_first) - 1);
    write_bytes(fixture.stage[0], new_first, sizeof(new_first) - 1);
    write_bytes(fixture.stage[1], s_new_second, sizeof(s_new_second));
    put_journal_v1(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_BACKED_UP, s_flags_both,
                   old_first, sizeof(old_first) - 1, new_first, sizeof(new_first) - 1,
                   s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_absent(fixture.first);
    expect_bytes(fixture.backup[0], old_first, sizeof(old_first) - 1);
    expect_regular(fixture.stage[0]);
    expect_regular(fixture.journal);

    /* FIRST_PUBLISHED: the new content is provable but the prior backup is
     * not; restore would guess, so retain both. */
    fixture_init(&fixture, "v1-published0");
    write_bytes(fixture.first, new_first, sizeof(new_first) - 1);
    write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], old_first, sizeof(old_first) - 1);
    write_bytes(fixture.stage[1], s_new_second, sizeof(s_new_second));
    put_journal_v1(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED, s_flags_both,
                   old_first, sizeof(old_first) - 1, new_first, sizeof(new_first) - 1,
                   s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_bytes(fixture.first, new_first, sizeof(new_first) - 1);
    expect_bytes(fixture.backup[0], old_first, sizeof(old_first) - 1);
    expect_regular(fixture.journal);

    /* COMMITTED new pair with no backups: the pair is provable by new CRC and
     * only our stage/journal are removed. */
    fixture_init(&fixture, "v1-committed");
    write_bytes(fixture.first, s_new_first, sizeof(s_new_first));
    write_bytes(fixture.second, s_new_second, sizeof(s_new_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    put_journal_v1(&fixture, CLAW_UTILS_PAIR_PHASE_COMMITTED, s_flags_both,
                   s_old_first, sizeof(s_old_first), s_new_first, sizeof(s_new_first),
                   s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_CLEANED_COMMITTED);
    expect_new_pair(&fixture);

    /* Both targets already prior plus a leftover v1 backup: v1 cannot prove
     * either side, so nothing is deleted. */
    fixture_init(&fixture, "v1-old-leftover");
    write_bytes(fixture.first, s_old_first, sizeof(s_old_first));
    write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], s_old_first, sizeof(s_old_first));
    write_bytes(fixture.stage[1], s_new_second, sizeof(s_new_second));
    put_journal_v1(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED, s_flags_both,
                   s_old_first, sizeof(s_old_first), s_new_first, sizeof(s_new_first),
                   s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_old_pair(&fixture);
    expect_regular(fixture.backup[0]);
    expect_regular(fixture.journal);

    puts("PASS: v1 journals resolve only proof-free states and never trust size");
}

/* Read failures are errors, never content states. */
static void test_read_errors(void)
{
    static const char old_first[] = "AAAAAAAAAAAAAAAA";
    static const char new_first[] = "BBBBBBBBBBBBBBBB";
    fixture_t fixture;

    if (geteuid() == 0) {
        puts("SKIP: read-error cases require a non-root owner");
        return;
    }

    /* Publication hashes each prior file before PREPARED.  A failed read
     * aborts before any rename. */
    prepare_pair(&fixture, "read-prior-commit");
    assert(chmod(fixture.first, 0) == 0);
    assert(publish_pair(&fixture) != ESP_OK);
    assert(chmod(fixture.first, 0600) == 0);
    expect_old_pair(&fixture);
    expect_absent(fixture.dir);

    /* An unreadable same-size backup cannot prove prior bytes. */
    fixture_init(&fixture, "read-backup");
    write_bytes(fixture.first, new_first, sizeof(new_first) - 1);
    write_bytes(fixture.second, s_old_second, sizeof(s_old_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], old_first, sizeof(old_first) - 1);
    write_bytes(fixture.stage[1], s_new_second, sizeof(s_new_second));
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED, s_flags_both,
                old_first, sizeof(old_first) - 1, new_first, sizeof(new_first) - 1,
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    assert(chmod(fixture.backup[0], 0) == 0);
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    assert(chmod(fixture.backup[0], 0600) == 0);
    expect_bytes(fixture.first, new_first, sizeof(new_first) - 1);
    expect_bytes(fixture.backup[0], old_first, sizeof(old_first) - 1);
    expect_regular(fixture.journal);

    puts("PASS: unreadable prior files/backups are retained, never treated as old bytes");
}

/* Interrupted cleanup leaves verified metadata; recovery resolves it and the
 * same names can be reused immediately.  A corrupt leftover is never deleted. */
static void test_cleanup_leftover_reuse(void)
{
    static const char old_first[] = "AAAAAAAAAAAAAAAA";
    static const char new_first[] = "BBBBBBBBBBBBBBBB";
    static const char corrupt_first[] = "CCCCCCCCCCCCCCCC";
    fixture_t fixture;
    claw_utils_file_pair_txn_t txn = NULL;

    prepare_pair(&fixture, "cleanup-reuse");
    stage_pair(&fixture, &txn);
    s_fail_unlink_mask = 1u << 0;  /* old.0 removal fails; journal is retained */
    assert(claw_utils_file_pair_txn_commit(txn) == ESP_OK);
    expect_new_pair(&fixture);
    expect_directory(fixture.dir);
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_CLEANED_COMMITTED);
    expect_new_pair(&fixture);

    fault_reset();
    assert(publish_pair(&fixture) == ESP_OK);
    expect_new_pair(&fixture);
    expect_absent(fixture.dir);

    /* COMMITTED cleanup with one corrupt same-size backup: retain everything
     * and keep the names blocked for a new publication. */
    fixture_init(&fixture, "cleanup-corrupt-leftover");
    write_bytes(fixture.first, new_first, sizeof(new_first) - 1);
    write_bytes(fixture.second, s_new_second, sizeof(s_new_second));
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], corrupt_first, sizeof(corrupt_first) - 1);
    write_bytes(fixture.backup[1], s_old_second, sizeof(s_old_second));
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_COMMITTED, s_flags_both,
                old_first, sizeof(old_first) - 1, new_first, sizeof(new_first) - 1,
                s_old_second, sizeof(s_old_second), s_new_second, sizeof(s_new_second));
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_INVALID_STATE);
    expect_bytes(fixture.backup[0], corrupt_first, sizeof(corrupt_first) - 1);
    expect_regular(fixture.journal);
    assert(claw_utils_file_pair_txn_begin(fixture.first, fixture.second, &txn) ==
           ESP_ERR_INVALID_STATE);

    puts("PASS: interrupted cleanup is recoverable and reusable; corrupt leftovers stay");
}

/* Static wire/struct sizes and the v1/v2 round trip. */
static void test_footprint(void)
{
    uint8_t v1[CLAW_UTILS_PAIR_JOURNAL_V1_RECORD_SIZE];
    uint8_t v2[CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE];
    claw_utils_file_pair_journal_t parsed;

    assert(CLAW_UTILS_PAIR_JOURNAL_V1_RECORD_SIZE == 570);
    assert(CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE == 578);
    assert(CLAW_UTILS_PAIR_CRC_CHUNK_SIZE == 256);
    assert(CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE - CLAW_UTILS_PAIR_JOURNAL_V1_RECORD_SIZE == 8);
    assert(sizeof(claw_utils_file_pair_journal_t) == 568);
    assert(sizeof(claw_utils_file_pair_journal_t) - 2 * sizeof(uint32_t) == 560);

    assert(claw_utils_file_pair_journal_encode_v1(
        CLAW_UTILS_PAIR_PHASE_PREPARED, s_flags_both,
        "memory_index.json", "MEMORY.md",
        sizeof(s_old_first), sizeof(s_new_first),
        claw_utils_pair_crc32(s_new_first, sizeof(s_new_first)),
        sizeof(s_old_second), sizeof(s_new_second),
        claw_utils_pair_crc32(s_new_second, sizeof(s_new_second)),
        v1, sizeof(v1)));
    assert(claw_utils_file_pair_journal_decode(v1, sizeof(v1), &parsed));
    assert(parsed.version == 1);
    assert(!claw_utils_file_pair_journal_has_old_crc(&parsed));
    assert(parsed.old_crc[0] == 0 && parsed.old_crc[1] == 0);

    assert(claw_utils_file_pair_journal_encode(
        CLAW_UTILS_PAIR_PHASE_PREPARED, s_flags_both,
        "memory_index.json", "MEMORY.md",
        sizeof(s_old_first), claw_utils_pair_crc32(s_old_first, sizeof(s_old_first)),
        sizeof(s_new_first), claw_utils_pair_crc32(s_new_first, sizeof(s_new_first)),
        sizeof(s_old_second), claw_utils_pair_crc32(s_old_second, sizeof(s_old_second)),
        sizeof(s_new_second), claw_utils_pair_crc32(s_new_second, sizeof(s_new_second)),
        v2, sizeof(v2)));
    assert(claw_utils_file_pair_journal_decode(v2, sizeof(v2), &parsed));
    assert(parsed.version == 2);
    assert(claw_utils_file_pair_journal_has_old_crc(&parsed));
    assert(parsed.old_crc[0] == claw_utils_pair_crc32(s_old_first, sizeof(s_old_first)));
    assert(parsed.old_crc[1] == claw_utils_pair_crc32(s_old_second, sizeof(s_old_second)));

    printf("INFO: pair journal v1->v2 %d->%d B (+8); parsed state %zu B (+8); "
           "CRC leaf stack buffer %d B (no heap/content-sized allocation)\n",
           (int)CLAW_UTILS_PAIR_JOURNAL_V1_RECORD_SIZE,
           (int)CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE,
           sizeof(parsed), (int)CLAW_UTILS_PAIR_CRC_CHUNK_SIZE);

    puts("PASS: journal sizes are pinned and v1/v2 decode round-trips");
}

int main(void)
{
    char template[] = "/tmp/claw-pair-txn-XXXXXX";
    assert(mkdtemp(template) != NULL);
    snprintf(s_base, sizeof(s_base), "%s", template);

    fault_reset();
    test_footprint();
    test_publication_lifecycle();
    test_invalid_inputs();
    test_stage_faults();
    test_runtime_faults();
    test_restart_states();
    test_recovery_matrix();
    test_same_size_content();
    test_same_size_old_crc();
    test_created_pair_recovery();
    test_stale_metadata();
    test_recovery_retains();
    test_journal_format_errors();
    test_v1_journal_policy();
    test_read_errors();
    test_cleanup_leftover_reuse();

    puts("ALL PASS: bounded pair publication, rollback and fail-closed recovery");
    return 0;
}
