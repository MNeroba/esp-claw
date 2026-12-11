/* Host fault-injection and restart tests for automation definition/instruction
 * publication. The production pair helper, its recovery code and the
 * automation store save/recovery seams are compiled from source; only libc
 * seams (open/rename/unlink/fsync/fwrite) are redirected. */
#define _DARWIN_C_SOURCE
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cJSON.h"
#include "claw_automation.h"
#include "claw_utils_file.h"
#include "claw_utils_file_pair_journal.h"
#include "esp_err.h"
#include "esp_log.h"

#define PATH_CAP 1024
#define AUTOMATION_ID "pairtest"
#define AUTOMATION_JSON AUTOMATION_ID ".json"
#define AUTOMATION_TXT AUTOMATION_ID ".txt"

void test_store_set_root(const char *root);
esp_err_t test_store_init(const char *root);
bool test_store_initialized(void);
esp_err_t test_store_load_def(const char *id, claw_automation_def_t *out,
                              char **instruction);
esp_err_t test_store_save_def(const claw_automation_def_t *def, const char *instruction);
esp_err_t test_publish_pair(const char *id, const char *json, const char *instruction);
esp_err_t test_recover_pending(void);
esp_err_t test_read_instruction(const char *id, char **out);
esp_err_t test_recover_legacy_dir(const char *dir);
bool test_recovery_name_is_safe(const char *name);
struct dirent *test_readdir(DIR *dir);

static const char s_old_json[] = "{\"id\":\"pairtest\",\"revision\":1}";
static const char s_new_json[] = "{\"id\":\"pairtest\",\"revision\":2}";
static const char s_old_instr[] = "old instruction\n";
static const char s_new_instr[] = "new instruction with a different length\n";

typedef struct {
    char root[PATH_CAP];
    char defs[PATH_CAP];
    char instructions[PATH_CAP];
    char drafts[PATH_CAP];
    char first[PATH_CAP];
    char second[PATH_CAP];
    char legacy[PATH_CAP];
    char dir[PATH_CAP];
    char stage[2][PATH_CAP];
    char backup[2][PATH_CAP];
    char journal[PATH_CAP];
} fixture_t;

/* Fault seams. Counters are reset immediately before the operation under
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
static bool s_fail_readdir;
static bool s_slow_publish;
static unsigned s_readdir_calls;

static bool mask_hit(uint32_t mask, unsigned call)
{
    return call > 0 && call <= 32 && (mask & (1u << (call - 1))) != 0;
}

struct dirent *test_readdir(DIR *dir)
{
    ++s_readdir_calls;
    if (s_fail_readdir) {
        errno = EIO;
        return NULL;
    }
    return readdir(dir);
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
    if (s_slow_publish && result == 0) {
        usleep(2000);
    }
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
    s_fail_readdir = false;
    s_slow_publish = false;
    s_readdir_calls = 0;
}

static char s_base[PATH_CAP];

static void make_dir(const char *path)
{
    assert(mkdir(path, 0775) == 0 || errno == EEXIST);
}

static void join(char *out, size_t size, const char *dir, const char *name)
{
    const int written = snprintf(out, size, "%s/%s", dir, name);
    assert(written > 0 && (size_t)written < size);
}

static void fixture_init(fixture_t *fixture, const char *name)
{
    join(fixture->root, sizeof(fixture->root), s_base, name);
    make_dir(fixture->root);
    join(fixture->defs, sizeof(fixture->defs), fixture->root, "defs");
    join(fixture->instructions, sizeof(fixture->instructions), fixture->root, "instructions");
    join(fixture->drafts, sizeof(fixture->drafts), fixture->root, "drafts");
    make_dir(fixture->defs);
    make_dir(fixture->instructions);
    make_dir(fixture->drafts);
    test_store_set_root(fixture->root);

    join(fixture->first, sizeof(fixture->first), fixture->defs, AUTOMATION_JSON);
    join(fixture->second, sizeof(fixture->second), fixture->defs, AUTOMATION_TXT);
    join(fixture->legacy, sizeof(fixture->legacy), fixture->instructions, AUTOMATION_TXT);
    int written = snprintf(fixture->dir, sizeof(fixture->dir), "%s%s",
                                 fixture->first, CLAW_UTILS_FILE_PAIR_TXN_SUFFIX);
    assert(written > 0 && (size_t)written < sizeof(fixture->dir));
    for (unsigned i = 0; i < 2; ++i) {
        written = snprintf(fixture->stage[i], sizeof(fixture->stage[i]), "%s/%s",
                           fixture->dir,
                           i == 0 ? CLAW_UTILS_PAIR_TXN_STAGE0_NAME
                                  : CLAW_UTILS_PAIR_TXN_STAGE1_NAME);
        assert(written > 0 && (size_t)written < sizeof(fixture->stage[i]));
        written = snprintf(fixture->backup[i], sizeof(fixture->backup[i]), "%s/%s",
                           fixture->dir,
                           i == 0 ? CLAW_UTILS_PAIR_TXN_BACKUP0_NAME
                                  : CLAW_UTILS_PAIR_TXN_BACKUP1_NAME);
        assert(written > 0 && (size_t)written < sizeof(fixture->backup[i]));
    }
    written = snprintf(fixture->journal, sizeof(fixture->journal), "%s/%s",
                       fixture->dir, CLAW_UTILS_PAIR_TXN_JOURNAL_NAME);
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

static bool read_bytes(const char *path, char *buffer, size_t capacity, size_t *out_size)
{
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    size_t offset = 0;
    for (;;) {
        const ssize_t got = read(fd, buffer + offset, capacity - offset);
        assert(got >= 0);
        if (got == 0) break;
        offset += (size_t)got;
        assert(offset <= capacity);
    }
    assert(close(fd) == 0);
    *out_size = offset;
    return true;
}

static void expect_bytes(const char *path, const void *data, size_t size)
{
    char buffer[65536];
    size_t got = 0;
    assert(size <= sizeof(buffer));
    if (!read_bytes(path, buffer, sizeof(buffer), &got)) {
        fprintf(stderr, "missing file: %s\n", path);
        assert(0);
    }
    if (got != size) fprintf(stderr, "size mismatch %s: got=%zu want=%zu\n", path, got, size);
    assert(got == size);
    assert(memcmp(buffer, data, size) == 0);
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
    expect_bytes(fixture->first, s_old_json, sizeof(s_old_json) - 1);
    expect_bytes(fixture->second, s_old_instr, sizeof(s_old_instr) - 1);
}

static void expect_new_pair(const fixture_t *fixture)
{
    expect_bytes(fixture->first, s_new_json, sizeof(s_new_json) - 1);
    expect_bytes(fixture->second, s_new_instr, sizeof(s_new_instr) - 1);
}

static void prepare_pair(fixture_t *fixture, const char *name)
{
    fixture_init(fixture, name);
    write_bytes(fixture->first, s_old_json, sizeof(s_old_json) - 1);
    write_bytes(fixture->second, s_old_instr, sizeof(s_old_instr) - 1);
}

static esp_err_t publish_pair(const fixture_t *fixture)
{
    (void)fixture;
    return test_publish_pair(AUTOMATION_ID, s_new_json, s_new_instr);
}

static void expect_resolved(const fixture_t *fixture,
                            claw_utils_file_pair_recovery_t expected)
{
    claw_utils_file_pair_recovery_t action = CLAW_UTILS_FILE_PAIR_RETAINED;
    const esp_err_t err =
        claw_utils_file_pair_txn_recover(fixture->first, fixture->second, &action);
    if (err != ESP_OK || action != expected) {
        fprintf(stderr, "recover %s: err=%d action=%d expected=%d\n",
                fixture->root, err, (int)action, (int)expected);
    }
    assert(err == ESP_OK);
    assert(action == expected);
    expect_absent(fixture->dir);
}

static void put_journal(const fixture_t *fixture, uint8_t phase, uint8_t flags,
                        uint64_t old0, const void *new0, size_t new0_size,
                        uint64_t old1, const void *new1, size_t new1_size)
{
    uint8_t record[CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE];
    const uint32_t old0_crc = old0 ?
        claw_utils_pair_crc32(s_old_json, sizeof(s_old_json) - 1) : 0;
    const uint32_t old1_crc = old1 ?
        claw_utils_pair_crc32(s_old_instr, sizeof(s_old_instr) - 1) : 0;

    assert(claw_utils_file_pair_journal_encode(
        phase, flags, AUTOMATION_JSON, AUTOMATION_TXT,
        old0, old0_crc, new0_size, claw_utils_pair_crc32(new0, new0_size),
        old1, old1_crc, new1_size, claw_utils_pair_crc32(new1, new1_size),
        record, sizeof(record)));
    write_bytes(fixture->journal, record, sizeof(record));
}

static const uint8_t s_flags_both =
    CLAW_UTILS_PAIR_FLAG_FIRST_EXISTED | CLAW_UTILS_PAIR_FLAG_SECOND_EXISTED;

static void test_publication_lifecycle(void)
{
    fixture_t fixture;

    prepare_pair(&fixture, "lifecycle");
    write_bytes(fixture.legacy, "legacy instruction\n", 19);
    fault_reset();
    assert(publish_pair(&fixture) == ESP_OK);
    expect_new_pair(&fixture);
    expect_absent(fixture.legacy);
    expect_absent(fixture.dir);
    assert(claw_utils_file_pair_txn_recover(fixture.first, fixture.second, NULL) ==
           ESP_ERR_NOT_FOUND);

    char *instruction = NULL;
    assert(test_read_instruction(AUTOMATION_ID, &instruction) == ESP_OK);
    assert(strcmp(instruction, s_new_instr) == 0);
    free(instruction);

    /* The pair member wins over a stale legacy file. */
    write_bytes(fixture.legacy, "stale legacy\n", 13);
    instruction = NULL;
    assert(test_read_instruction(AUTOMATION_ID, &instruction) == ESP_OK);
    assert(strcmp(instruction, s_new_instr) == 0);
    free(instruction);
    expect_absent(fixture.dir);

    /* Missing pair member falls back to the pre-pair layout. */
    assert(remove(fixture.second) == 0);
    instruction = NULL;
    assert(test_read_instruction(AUTOMATION_ID, &instruction) == ESP_OK);
    assert(strcmp(instruction, "stale legacy\n") == 0);
    free(instruction);
    write_bytes(fixture.second, s_new_instr, sizeof(s_new_instr) - 1);

    /* Missing everywhere is the empty instruction contract. */
    fixture_t empty;
    fixture_init(&empty, "read-empty");
    instruction = NULL;
    assert(test_read_instruction(AUTOMATION_ID, &instruction) == ESP_OK);
    assert(strcmp(instruction, "") == 0);
    free(instruction);

    /* An oversized pair member is an error, never a silent fallback. */
    char oversized[CLAW_AUTOMATION_INSTRUCTION_MAX + 2];
    memset(oversized, 'x', sizeof(oversized) - 1);
    oversized[sizeof(oversized) - 1] = '\0';
    write_bytes(empty.second, oversized, sizeof(oversized) - 1);
    write_bytes(empty.legacy, "legacy\n", 7);
    instruction = NULL;
    assert(test_read_instruction(AUTOMATION_ID, &instruction) ==
           ESP_ERR_INVALID_SIZE);
    assert(instruction == NULL);

    /* Zero-length instruction is a real pair member. */
    fixture_t zero;
    fixture_init(&zero, "zero");
    assert(test_publish_pair(AUTOMATION_ID, "{\"id\":\"pairtest\"}", "") == ESP_OK);
    expect_bytes(zero.first, "{\"id\":\"pairtest\"}",
                 sizeof("{\"id\":\"pairtest\"}") - 1);
    expect_bytes(zero.second, "", 0);
    expect_absent(zero.dir);

    /* Both names absent is supported for create. */
    fixture_t created;
    fixture_init(&created, "created");
    assert(publish_pair(&created) == ESP_OK);
    expect_new_pair(&created);
    expect_absent(created.dir);

    puts("PASS: definition/instruction pair lifecycle, legacy fallback and empty instruction");
}

static void test_pair_faults(void)
{
    fixture_t fixture;
    claw_utils_file_pair_txn_t txn = NULL;

    /* Commit rename order after staging:
     *   1 target0 -> old.0, 2 new.0 -> target0,
     *   3 target1 -> old.1, 4 new.1 -> target1.
     * Journal open order starts at PREPARED = 1; cleanup unlink order is
     * old.0, old.1, journal. */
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
        {"cleanup-backup1", 0, 0, 1u << 1, true, true},
        {"cleanup-journal", 0, 0, 1u << 2, true, true},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        prepare_pair(&fixture, cases[i].name);
        fault_reset();
        assert(claw_utils_file_pair_txn_begin(fixture.first, fixture.second, &txn) == ESP_OK);
        assert(claw_utils_file_pair_txn_write(txn, 0, s_new_json,
                                              sizeof(s_new_json) - 1) == ESP_OK);
        assert(claw_utils_file_pair_txn_write(txn, 1, s_new_instr,
                                              sizeof(s_new_instr) - 1) == ESP_OK);
        fault_reset();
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
        fault_reset();
        if (cases[i].retained) {
            /* The production boot seam resolves the retained metadata without
             * exposing a mixed pair. */
            assert(test_recover_pending() == ESP_OK);
            expect_new_pair(&fixture);
            expect_absent(fixture.dir);
        }
    }

    puts("PASS: every pair rename/journal/cleanup fault restores old or reports retained new");
}

static void test_restart_renames(void)
{
    struct {
        const char *name;
        bool before;
        unsigned rename_call;
        bool keep_old;
    } cases[] = {
        {"before-backup0", true, 1, true},
        {"after-backup0", false, 1, true},
        {"before-publish0", true, 2, true},
        {"after-publish0", false, 2, true},
        {"before-backup1", true, 3, true},
        {"after-backup1", false, 3, true},
        {"before-publish1", true, 4, true},
        {"after-publish1", false, 4, false},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        fixture_t fixture;
        prepare_pair(&fixture, cases[i].name);
        const pid_t pid = fork();
        assert(pid >= 0);
        if (pid == 0) {
            fault_reset();
            if (cases[i].before) {
                s_exit_before_rename_mask = 1u << (cases[i].rename_call - 1);
            } else {
                s_exit_after_rename_mask = 1u << (cases[i].rename_call - 1);
            }
            (void)publish_pair(&fixture);
            _exit(0);
        }
        int status = 0;
        assert(waitpid(pid, &status, 0) == pid);
        assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        expect_directory(fixture.dir);
        fault_reset();
        assert(test_recover_pending() == ESP_OK);
        if (cases[i].keep_old) {
            expect_old_pair(&fixture);
        } else {
            expect_new_pair(&fixture);
        }
        expect_absent(fixture.dir);
    }

    puts("PASS: crash before/after every pair rename resolves to old or verified new");
}

static void test_recovery_matrix(void)
{
    fixture_t fixture;

    /* STAGING: nothing renamed yet; discard only the stages. */
    fixture_init(&fixture, "staging");
    write_bytes(fixture.first, s_old_json, sizeof(s_old_json) - 1);
    write_bytes(fixture.second, s_old_instr, sizeof(s_old_instr) - 1);
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.stage[0], s_new_json, sizeof(s_new_json) - 1);
    write_bytes(fixture.stage[1], s_new_instr, sizeof(s_new_instr) - 1);
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_STAGING, s_flags_both,
                sizeof(s_old_json) - 1, s_new_json, sizeof(s_new_json) - 1,
                sizeof(s_old_instr) - 1, s_new_instr, sizeof(s_new_instr) - 1);
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_CLEANED_ABORTED);
    expect_old_pair(&fixture);

    /* PREPARED: both stages and old targets, still no rename. */
    fixture_init(&fixture, "prepared");
    write_bytes(fixture.first, s_old_json, sizeof(s_old_json) - 1);
    write_bytes(fixture.second, s_old_instr, sizeof(s_old_instr) - 1);
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.stage[0], s_new_json, sizeof(s_new_json) - 1);
    write_bytes(fixture.stage[1], s_new_instr, sizeof(s_new_instr) - 1);
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_PREPARED, s_flags_both,
                sizeof(s_old_json) - 1, s_new_json, sizeof(s_new_json) - 1,
                sizeof(s_old_instr) - 1, s_new_instr, sizeof(s_new_instr) - 1);
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_CLEANED_ABORTED);
    expect_old_pair(&fixture);

    /* FIRST_BACKED_UP: first target moved aside, nothing published. */
    fixture_init(&fixture, "backup0");
    write_bytes(fixture.second, s_old_instr, sizeof(s_old_instr) - 1);
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], s_old_json, sizeof(s_old_json) - 1);
    write_bytes(fixture.stage[0], s_new_json, sizeof(s_new_json) - 1);
    write_bytes(fixture.stage[1], s_new_instr, sizeof(s_new_instr) - 1);
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_BACKED_UP, s_flags_both,
                sizeof(s_old_json) - 1, s_new_json, sizeof(s_new_json) - 1,
                sizeof(s_old_instr) - 1, s_new_instr, sizeof(s_new_instr) - 1);
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_RESTORED);
    expect_old_pair(&fixture);

    /* FIRST_PUBLISHED: first replacement live, second target still old. */
    fixture_init(&fixture, "publish0");
    write_bytes(fixture.first, s_new_json, sizeof(s_new_json) - 1);
    write_bytes(fixture.second, s_old_instr, sizeof(s_old_instr) - 1);
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], s_old_json, sizeof(s_old_json) - 1);
    write_bytes(fixture.stage[1], s_new_instr, sizeof(s_new_instr) - 1);
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED, s_flags_both,
                sizeof(s_old_json) - 1, s_new_json, sizeof(s_new_json) - 1,
                sizeof(s_old_instr) - 1, s_new_instr, sizeof(s_new_instr) - 1);
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_RESTORED);
    expect_old_pair(&fixture);

    /* SECOND_BACKED_UP: both prior names moved aside, second not live. */
    fixture_init(&fixture, "backup1");
    write_bytes(fixture.first, s_new_json, sizeof(s_new_json) - 1);
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], s_old_json, sizeof(s_old_json) - 1);
    write_bytes(fixture.backup[1], s_old_instr, sizeof(s_old_instr) - 1);
    write_bytes(fixture.stage[1], s_new_instr, sizeof(s_new_instr) - 1);
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_SECOND_BACKED_UP, s_flags_both,
                sizeof(s_old_json) - 1, s_new_json, sizeof(s_new_json) - 1,
                sizeof(s_old_instr) - 1, s_new_instr, sizeof(s_new_instr) - 1);
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_RESTORED);
    expect_old_pair(&fixture);

    /* Both names published before COMMITTED: keep the verified new pair. */
    fixture_init(&fixture, "both-published");
    write_bytes(fixture.first, s_new_json, sizeof(s_new_json) - 1);
    write_bytes(fixture.second, s_new_instr, sizeof(s_new_instr) - 1);
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], s_old_json, sizeof(s_old_json) - 1);
    write_bytes(fixture.backup[1], s_old_instr, sizeof(s_old_instr) - 1);
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_SECOND_BACKED_UP, s_flags_both,
                sizeof(s_old_json) - 1, s_new_json, sizeof(s_new_json) - 1,
                sizeof(s_old_instr) - 1, s_new_instr, sizeof(s_new_instr) - 1);
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_CLEANED_COMMITTED);
    expect_new_pair(&fixture);

    /* COMMITTED with interrupted cleanup (backups already gone). */
    fixture_init(&fixture, "committed-clean");
    write_bytes(fixture.first, s_new_json, sizeof(s_new_json) - 1);
    write_bytes(fixture.second, s_new_instr, sizeof(s_new_instr) - 1);
    assert(mkdir(fixture.dir, 0775) == 0);
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_COMMITTED, s_flags_both,
                sizeof(s_old_json) - 1, s_new_json, sizeof(s_new_json) - 1,
                sizeof(s_old_instr) - 1, s_new_instr, sizeof(s_new_instr) - 1);
    expect_resolved(&fixture, CLAW_UTILS_FILE_PAIR_CLEANED_COMMITTED);
    expect_new_pair(&fixture);

    /* Production boot seam sees the same journal and resolves it. */
    fixture_init(&fixture, "boot-seam");
    write_bytes(fixture.first, s_new_json, sizeof(s_new_json) - 1);
    write_bytes(fixture.second, s_old_instr, sizeof(s_old_instr) - 1);
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], s_old_json, sizeof(s_old_json) - 1);
    write_bytes(fixture.stage[1], s_new_instr, sizeof(s_new_instr) - 1);
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED, s_flags_both,
                sizeof(s_old_json) - 1, s_new_json, sizeof(s_new_json) - 1,
                sizeof(s_old_instr) - 1, s_new_instr, sizeof(s_new_instr) - 1);
    fault_reset();
    assert(test_recover_pending() == ESP_OK);
    expect_old_pair(&fixture);
    expect_absent(fixture.dir);

    puts("PASS: staging/prepared/backed-up/published/committed pair states resolve");
}

static void test_recovery_retains(void)
{
    fixture_t fixture;

    /* Corrupt journal. */
    prepare_pair(&fixture, "retain-journal");
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.journal, "not-a-journal", 13);
    fault_reset();
    assert(test_recover_pending() == ESP_ERR_INVALID_STATE);
    expect_old_pair(&fixture);
    expect_directory(fixture.dir);
    assert(remove(fixture.journal) == 0);

    /* Foreign entry inside an otherwise valid pair directory. */
    prepare_pair(&fixture, "retain-foreign-entry");
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.stage[0], s_new_json, sizeof(s_new_json) - 1);
    write_bytes(fixture.stage[1], s_new_instr, sizeof(s_new_instr) - 1);
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_PREPARED, s_flags_both,
                sizeof(s_old_json) - 1, s_new_json, sizeof(s_new_json) - 1,
                sizeof(s_old_instr) - 1, s_new_instr, sizeof(s_new_instr) - 1);
    write_bytes(fixture.stage[0], s_new_json, sizeof(s_new_json) - 1);
    const char foreign[] = "foreign";
    char extra[PATH_CAP];
    join(extra, sizeof(extra), fixture.dir, "foreign");
    write_bytes(extra, foreign, sizeof(foreign) - 1);
    fault_reset();
    assert(test_recover_pending() == ESP_ERR_INVALID_STATE);
    expect_old_pair(&fixture);
    expect_directory(fixture.dir);

    /* A backup that does not prove the recorded prior size is ambiguous;
     * recovery must not delete the live replacement or guess the pair. */
    fixture_init(&fixture, "retain-size");
    write_bytes(fixture.first, s_new_json, sizeof(s_new_json) - 1);
    write_bytes(fixture.second, s_old_instr, sizeof(s_old_instr) - 1);
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.backup[0], "short", 5);
    write_bytes(fixture.stage[1], s_new_instr, sizeof(s_new_instr) - 1);
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED, s_flags_both,
                sizeof(s_old_json) - 1, s_new_json, sizeof(s_new_json) - 1,
                sizeof(s_old_instr) - 1, s_new_instr, sizeof(s_new_instr) - 1);
    fault_reset();
    assert(test_recover_pending() == ESP_ERR_INVALID_STATE);
    expect_bytes(fixture.first, s_new_json, sizeof(s_new_json) - 1);
    expect_bytes(fixture.second, s_old_instr, sizeof(s_old_instr) - 1);
    expect_directory(fixture.dir);

    /* Journal names another pair. */
    prepare_pair(&fixture, "retain-name-mismatch");
    assert(mkdir(fixture.dir, 0775) == 0);
    uint8_t record[CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE];
    assert(claw_utils_file_pair_journal_encode(
        CLAW_UTILS_PAIR_PHASE_PREPARED, s_flags_both,
        "other.json", "other.txt",
        sizeof(s_old_json) - 1, claw_utils_pair_crc32(s_old_json, sizeof(s_old_json) - 1),
        sizeof(s_new_json) - 1, claw_utils_pair_crc32(s_new_json, sizeof(s_new_json) - 1),
        sizeof(s_old_instr) - 1, claw_utils_pair_crc32(s_old_instr, sizeof(s_old_instr) - 1),
        sizeof(s_new_instr) - 1, claw_utils_pair_crc32(s_new_instr, sizeof(s_new_instr) - 1),
        record, sizeof(record)));
    write_bytes(fixture.journal, record, sizeof(record));
    write_bytes(fixture.stage[0], s_new_json, sizeof(s_new_json) - 1);
    write_bytes(fixture.stage[1], s_new_instr, sizeof(s_new_instr) - 1);
    fault_reset();
    assert(test_recover_pending() == ESP_ERR_INVALID_STATE);
    expect_old_pair(&fixture);
    expect_directory(fixture.dir);

    /* Foreign directory name in defs/ is not adopted. */
    fixture_init(&fixture, "retain-foreign-dir");
    char foreign_dir[PATH_CAP];
    join(foreign_dir, sizeof(foreign_dir), fixture.defs, "not-an-automation.claw-pair");
    make_dir(foreign_dir);
    fault_reset();
    assert(test_recover_pending() == ESP_ERR_INVALID_STATE);
    expect_directory(foreign_dir);

    /* A regular file named like a pair directory is retained, never used. */
    fixture_init(&fixture, "retain-file-dir");
    prepare_pair(&fixture, "retain-file-pair");
    write_bytes(fixture.dir, "x", 1);
    fault_reset();
    assert(test_recover_pending() == ESP_ERR_INVALID_STATE);
    expect_old_pair(&fixture);
    expect_regular(fixture.dir);

    puts("PASS: ambiguous/foreign pair state fails closed and keeps prior bytes");
}

static void test_legacy_recovery(void)
{
    fixture_t fixture;

    fixture_init(&fixture, "legacy-new");
    char path[PATH_CAP];
    join(path, sizeof(path), fixture.defs, "one.json.new");
    write_bytes(path, "recovered-new", 13);
    test_recover_legacy_dir(fixture.defs);
    join(path, sizeof(path), fixture.defs, "one.json");
    expect_bytes(path, "recovered-new", 13);

    fixture_init(&fixture, "legacy-bak");
    join(path, sizeof(path), fixture.defs, "two.json.bak");
    write_bytes(path, "recovered-bak", 13);
    test_recover_legacy_dir(fixture.defs);
    join(path, sizeof(path), fixture.defs, "two.json");
    expect_bytes(path, "recovered-bak", 13);

    fixture_init(&fixture, "legacy-discard");
    join(path, sizeof(path), fixture.defs, "three.json");
    write_bytes(path, "live", 4);
    join(path, sizeof(path), fixture.defs, "three.json.new");
    write_bytes(path, "unpublished", 11);
    join(path, sizeof(path), fixture.defs, "three.json.bak");
    write_bytes(path, "stale-backup", 12);
    test_recover_legacy_dir(fixture.defs);
    join(path, sizeof(path), fixture.defs, "three.json");
    expect_bytes(path, "live", 4);
    join(path, sizeof(path), fixture.defs, "three.json.new");
    expect_absent(path);
    join(path, sizeof(path), fixture.defs, "three.json.bak");
    expect_absent(path);

    fixture_init(&fixture, "legacy-used");
    join(path, sizeof(path), fixture.drafts, "claim.used");
    write_bytes(path, "claim", 5);
    test_recover_legacy_dir(fixture.drafts);
    expect_absent(path);

    /* Pair-owned directories are skipped by the legacy walker. */
    fixture_init(&fixture, "legacy-pair-skip");
    char pair_dir[PATH_CAP];
    join(pair_dir, sizeof(pair_dir), fixture.defs, "four.json.claw-pair");
    make_dir(pair_dir);
    join(path, sizeof(path), pair_dir, CLAW_UTILS_PAIR_TXN_STAGE0_NAME);
    write_bytes(path, "stage", 5);
    test_recover_legacy_dir(fixture.defs);
    expect_bytes(path, "stage", 5);
    expect_directory(pair_dir);

    puts("PASS: legacy .new/.bak/.used recovery remains and never enters pair directories");
}

static void init_def(claw_automation_def_t *def, uint32_t revision)
{
    memset(def, 0, sizeof(*def));
    snprintf(def->id, sizeof(def->id), "%s", AUTOMATION_ID);
    snprintf(def->name, sizeof(def->name), "Pair test");
    snprintf(def->description, sizeof(def->description), "definition/instruction pair");
    def->type = CLAW_AUTOMATION_TYPE_AGENT_TASK;
    def->enabled = true;
    def->paused = false;
    def->schedule_kind = CLAW_AUTOMATION_SCHEDULE_CRON;
    snprintf(def->time, sizeof(def->time), "08:00");
    snprintf(def->cron, sizeof(def->cron), "0 8 * * *");
    snprintf(def->capability, sizeof(def->capability), "time_now");
    def->channel = CLAW_AUTOMATION_DELIVERY_WEB;
    snprintf(def->chat_id, sizeof(def->chat_id), "web");
    def->policy = CLAW_AUTOMATION_POLICY_ALWAYS;
    def->timeout_ms = 300000;
    def->token_budget = 16384;
    def->max_output_tokens = 4096;
    def->max_tool_calls = 8;
    def->max_iterations = 8;
    def->retries = 0;
    def->misfire = CLAW_AUTOMATION_MISFIRE_SKIP;
    snprintf(def->tools_csv, sizeof(def->tools_csv), "time_now");
    def->revision = revision;
}

static uint32_t def_revision_from_file(const char *path)
{
    char buffer[32768];
    size_t size = 0;
    assert(read_bytes(path, buffer, sizeof(buffer) - 1, &size));
    buffer[size] = '\0';
    cJSON *root = cJSON_Parse(buffer);
    assert(cJSON_IsObject(root));
    cJSON *revision = cJSON_GetObjectItem(root, "revision");
    assert(cJSON_IsNumber(revision));
    const uint32_t value = (uint32_t)revision->valuedouble;
    cJSON_Delete(root);
    return value;
}

static void expect_saved_pair(const fixture_t *fixture, uint32_t revision,
                              const char *instruction)
{
    assert(def_revision_from_file(fixture->first) == revision);
    expect_bytes(fixture->second, instruction, strlen(instruction));
}

static void test_save_def_path(void)
{
    fixture_t fixture;
    claw_automation_def_t def;

    fixture_init(&fixture, "save-def");
    init_def(&def, 1);
    fault_reset();
    assert(test_store_save_def(&def, "instruction one\n") == ESP_OK);
    expect_bytes(fixture.second, "instruction one\n", 16);
    assert(def_revision_from_file(fixture.first) == 1);
    expect_absent(fixture.legacy);
    expect_absent(fixture.dir);

    /* A NULL instruction means "leave it unchanged"; the store reads the
     * legacy text and republishes it inside the pair. */
    write_bytes(fixture.legacy, "legacy instruction\n", 19);
    assert(remove(fixture.second) == 0);
    assert(test_store_save_def(&def, NULL) == ESP_OK);
    expect_bytes(fixture.second, "legacy instruction\n", 19);
    expect_absent(fixture.legacy);
    assert(def_revision_from_file(fixture.first) == 1);

    /* Normal update replaces both members together. */
    init_def(&def, 2);
    assert(test_store_save_def(&def, "instruction two, longer\n") == ESP_OK);
    expect_bytes(fixture.second, "instruction two, longer\n",
                 sizeof("instruction two, longer\n") - 1);
    assert(def_revision_from_file(fixture.first) == 2);
    expect_absent(fixture.dir);

    puts("PASS: save_def publishes definition and instruction together, preserving NULL");
}

static void test_save_def_faults(void)
{
    fixture_t fixture;
    claw_automation_def_t def;

    fixture_init(&fixture, "save-fault");
    init_def(&def, 1);
    assert(test_store_save_def(&def, s_old_instr) == ESP_OK);
    init_def(&def, 2);

    /* Publish-second rename failure must not leave a new definition. */
    fault_reset();
    s_fail_rename_mask = 1u << 3; /* publish1 */
    assert(test_store_save_def(&def, s_new_instr) != ESP_OK);
    expect_saved_pair(&fixture, 1, s_old_instr);
    expect_absent(fixture.dir);

    /* The COMMITTED journal update happens after both verified renames: the
     * helper reports success and retains metadata for the boot seam. */
    fault_reset();
    s_fail_open_mask = 1u << 7; /* journal open call 8 */
    assert(test_store_save_def(&def, s_new_instr) == ESP_OK);
    expect_saved_pair(&fixture, 2, s_new_instr);
    expect_directory(fixture.dir);
    /* Another write cannot adopt the retained transaction. */
    fault_reset();
    assert(test_store_save_def(&def, "third\n") == ESP_ERR_INVALID_STATE);
    expect_saved_pair(&fixture, 2, s_new_instr);
    assert(test_recover_pending() == ESP_OK);
    expect_saved_pair(&fixture, 2, s_new_instr);
    expect_absent(fixture.dir);
    assert(test_store_save_def(&def, "third\n") == ESP_OK);
    expect_bytes(fixture.second, "third\n", 6);

    /* Cleanup failure after verified publication is still success and is
     * resolved by the same boot seam. */
    fault_reset();
    s_fail_unlink_mask = 1u << 0; /* old.0 */
    assert(test_store_save_def(&def, "fourth\n") == ESP_OK);
    expect_bytes(fixture.second, "fourth\n", 7);
    expect_directory(fixture.dir);
    fault_reset();
    assert(test_recover_pending() == ESP_OK);
    expect_absent(fixture.dir);

    puts("PASS: save_def propagates rename faults, retains committed cleanup, then recovers");
}

static void prepare_publish0(fixture_t *fixture, const char *name)
{
    prepare_pair(fixture, name);
    assert(mkdir(fixture->dir, 0775) == 0);
    write_bytes(fixture->backup[0], s_old_json, sizeof(s_old_json) - 1);
    write_bytes(fixture->stage[1], s_new_instr, sizeof(s_new_instr) - 1);
    put_journal(fixture, CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED, s_flags_both,
                sizeof(s_old_json) - 1, s_new_json, sizeof(s_new_json) - 1,
                sizeof(s_old_instr) - 1, s_new_instr, sizeof(s_new_instr) - 1);
}

static void write_txn_json(const fixture_t *fixture, uint32_t revision,
                           const char *instruction)
{
    char dir[PATH_CAP];
    char path[PATH_CAP];
    char def_text[128];
    cJSON *root = cJSON_CreateObject();

    assert(root);
    join(dir, sizeof(dir), fixture->root, "txn");
    make_dir(dir);
    join(path, sizeof(path), dir, AUTOMATION_JSON);
    snprintf(def_text, sizeof(def_text), "{\"id\":\"%s\",\"revision\":%u}",
             AUTOMATION_ID, revision);
    cJSON *def = cJSON_Parse(def_text);

    assert(cJSON_IsObject(def));
    assert(cJSON_AddStringToObject(root, "id", AUTOMATION_ID));
    assert(cJSON_AddItemToObject(root, "def", def));
    assert(cJSON_AddStringToObject(root, "instruction",
                                   instruction ? instruction : ""));
    char *text = cJSON_PrintUnformatted(root);

    assert(text);
    write_bytes(path, text, strlen(text));
    free(text);
    cJSON_Delete(root);
}

static uint32_t read_txn_revision(const fixture_t *fixture)
{
    char dir[PATH_CAP];
    char path[PATH_CAP];
    char buffer[4096];
    size_t size = 0;

    join(dir, sizeof(dir), fixture->root, "txn");
    join(path, sizeof(path), dir, AUTOMATION_JSON);
    assert(read_bytes(path, buffer, sizeof(buffer) - 1, &size));
    buffer[size] = '\0';
    cJSON *root = cJSON_Parse(buffer);

    assert(cJSON_IsObject(root));
    cJSON *def = cJSON_GetObjectItem(root, "def");
    cJSON *revision = cJSON_GetObjectItem(def, "revision");

    assert(cJSON_IsNumber(revision));
    const uint32_t value = (uint32_t)revision->valuedouble;

    cJSON_Delete(root);
    return value;
}

static void expect_loaded_pair(uint32_t revision, const char *instruction)
{
    claw_automation_def_t def;
    char *loaded = NULL;

    assert(test_store_load_def(AUTOMATION_ID, &def, &loaded) == ESP_OK);
    if (def.revision != revision || !loaded || strcmp(loaded, instruction) != 0) {
        fprintf(stderr, "mixed definition/instruction: revision=%u want=%u "
                "instruction=%s want=%s\n", (unsigned)def.revision,
                (unsigned)revision, loaded ? loaded : "(null)", instruction);
        assert(0);
    }
    free(loaded);
}

static void test_readdir_failure_fails_closed(void)
{
    fixture_t fixture;
    char path[PATH_CAP];

    /* Pair recovery: a failed enumeration must not look like clean EOF. */
    prepare_publish0(&fixture, "readdir-pair");
    fault_reset();
    s_fail_readdir = true;
    assert(test_recover_pending() != ESP_OK);
    expect_directory(fixture.dir);
    s_fail_readdir = false;
    assert(test_recover_pending() == ESP_OK);
    expect_old_pair(&fixture);
    expect_absent(fixture.dir);

    /* Legacy .new/.bak walker: the unpublished sibling is left in place and
     * the error is propagated instead of silently completing. */
    fixture_init(&fixture, "readdir-legacy");
    join(path, sizeof(path), fixture.defs, "one.json.new");
    write_bytes(path, "recovered-new", 13);
    fault_reset();
    s_fail_readdir = true;
    assert(test_recover_legacy_dir(fixture.defs) != ESP_OK);
    expect_regular(path);
    s_fail_readdir = false;
    assert(test_recover_legacy_dir(fixture.defs) == ESP_OK);
    expect_absent(path);
    join(path, sizeof(path), fixture.defs, "one.json");
    expect_bytes(path, "recovered-new", 13);

    /* Whole store init: an enumeration error fails closed and leaves the
     * unresolved pair transaction for the next boot. */
    prepare_publish0(&fixture, "readdir-init");
    fault_reset();
    s_fail_readdir = true;
    assert(test_store_init(fixture.root) != ESP_OK);
    assert(!test_store_initialized());
    expect_directory(fixture.dir);
    s_fail_readdir = false;
    assert(test_store_init(fixture.root) == ESP_OK);
    assert(test_store_initialized());
    expect_old_pair(&fixture);
    expect_absent(fixture.dir);

    puts("PASS: readdir failure fails pair/legacy/store recovery closed");
}

static void test_boot_pair_and_txn_recovery(void)
{
    fixture_t fixture;

    /* An interrupted definition publication leaves a mixed pair and the
     * AUTO-02 scheduler journal. Boot restores the old pair and keeps the
     * transaction for reconciliation; it does not commit the journal. */
    prepare_pair(&fixture, "boot-pair-txn");
    write_txn_json(&fixture, 2, s_new_instr);
    prepare_publish0(&fixture, "boot-pair-txn");
    assert(test_store_init(fixture.root) == ESP_OK);
    expect_old_pair(&fixture);
    expect_absent(fixture.dir);
    expect_loaded_pair(1, s_old_instr);
    assert(read_txn_revision(&fixture) == 2);

    /* Both pair members were published before the journal commit: the
     * verified new pair is kept, and the transaction is still present. */
    prepare_pair(&fixture, "boot-new-txn");
    write_txn_json(&fixture, 2, s_new_instr);
    assert(mkdir(fixture.dir, 0775) == 0);
    write_bytes(fixture.first, s_new_json, sizeof(s_new_json) - 1);
    write_bytes(fixture.second, s_new_instr, sizeof(s_new_instr) - 1);
    write_bytes(fixture.backup[0], s_old_json, sizeof(s_old_json) - 1);
    write_bytes(fixture.backup[1], s_old_instr, sizeof(s_old_instr) - 1);
    put_journal(&fixture, CLAW_UTILS_PAIR_PHASE_SECOND_BACKED_UP, s_flags_both,
                sizeof(s_old_json) - 1, s_new_json, sizeof(s_new_json) - 1,
                sizeof(s_old_instr) - 1, s_new_instr, sizeof(s_new_instr) - 1);
    assert(test_store_init(fixture.root) == ESP_OK);
    expect_new_pair(&fixture);
    expect_absent(fixture.dir);
    expect_loaded_pair(2, s_new_instr);
    assert(read_txn_revision(&fixture) == 2);

    puts("PASS: pair recovery and AUTO-02 txn journal coexist without committing each other");
}

static void test_legacy_instruction_upgrade(void)
{
    fixture_t fixture;
    claw_automation_def_t def;

    fixture_init(&fixture, "legacy-upgrade");
    write_bytes(fixture.first, "{\"id\":\"pairtest\",\"revision\":2}",
                sizeof("{\"id\":\"pairtest\",\"revision\":2}") - 1);
    write_bytes(fixture.legacy, "legacy instruction\n",
                sizeof("legacy instruction\n") - 1);
    assert(test_store_init(fixture.root) == ESP_OK);
    expect_loaded_pair(2, "legacy instruction\n");

    /* A definition-only save republishes the legacy text inside the pair and
     * removes the old location only after the new pair is verified. */
    init_def(&def, 2);
    assert(test_store_save_def(&def, NULL) == ESP_OK);
    expect_bytes(fixture.second, "legacy instruction\n",
                 sizeof("legacy instruction\n") - 1);
    expect_absent(fixture.legacy);
    expect_absent(fixture.dir);
    expect_loaded_pair(2, "legacy instruction\n");

    puts("PASS: legacy instruction is read at boot and migrated into the pair");
}

static void *concurrent_writer(void *arg)
{
    (void)arg;
    claw_automation_def_t def;

    init_def(&def, 1);
    for (unsigned i = 0; i < 40; ++i) {
        def.revision = 2 + (i % 2);
        char instruction[32];

        snprintf(instruction, sizeof(instruction), "revision-%u", def.revision);
        assert(test_store_save_def(&def, instruction) == ESP_OK);
    }
    return NULL;
}

static void *concurrent_reader(void *arg)
{
    (void)arg;
    for (unsigned i = 0; i < 400; ++i) {
        claw_automation_def_t def;
        char *instruction = NULL;

        assert(test_store_load_def(AUTOMATION_ID, &def, &instruction) == ESP_OK);
        char expected[32];

        snprintf(expected, sizeof(expected), "revision-%u", def.revision);
        if (!instruction || strcmp(instruction, expected) != 0) {
            fprintf(stderr, "concurrent read returned definition rev %u with "
                    "instruction %s\n", (unsigned)def.revision,
                    instruction ? instruction : "(null)");
            assert(0);
        }
        free(instruction);
    }
    return NULL;
}

static void test_concurrent_update_execution(void)
{
    fixture_t fixture;
    claw_automation_def_t def;
    pthread_t writer;
    pthread_t reader;

    fixture_init(&fixture, "concurrent");
    assert(test_store_init(fixture.root) == ESP_OK);
    init_def(&def, 1);
    assert(test_store_save_def(&def, "revision-1") == ESP_OK);
    fault_reset();
    /* Widen the publish window between the two renames so an unsynchronized
     * reader would observe a new definition with the old instruction. */
    s_slow_publish = true;
    assert(pthread_create(&writer, NULL, concurrent_writer, NULL) == 0);
    assert(pthread_create(&reader, NULL, concurrent_reader, NULL) == 0);
    assert(pthread_join(writer, NULL) == 0);
    assert(pthread_join(reader, NULL) == 0);
    s_slow_publish = false;
    expect_loaded_pair(2 + ((40 - 1) % 2), "revision-3");

    puts("PASS: concurrent definition publication and execution reads never mix members");
}

static void test_recovery_name_filter(void)
{
    assert(test_recovery_name_is_safe("def-1.json"));
    assert(test_recovery_name_is_safe("automation_2026"));
    assert(!test_recovery_name_is_safe("?"));
    assert(!test_recovery_name_is_safe("a?b"));
    assert(!test_recovery_name_is_safe("a:b"));
    assert(!test_recovery_name_is_safe("a\\b"));
    assert(!test_recovery_name_is_safe("a/b"));
    assert(!test_recovery_name_is_safe(""));
    puts("PASS: recovery skips names that cannot be used as a path");
}

int main(void)
{
    char template[] = "/tmp/claw-automation-pair-XXXXXX";
    assert(mkdtemp(template) != NULL);
    snprintf(s_base, sizeof(s_base), "%s", template);

    test_publication_lifecycle();
    test_pair_faults();
    test_restart_renames();
    test_recovery_matrix();
    test_recovery_retains();
    test_legacy_recovery();
    test_save_def_path();
    test_save_def_faults();
    test_readdir_failure_fails_closed();
    test_recovery_name_filter();
    test_boot_pair_and_txn_recovery();
    test_legacy_instruction_upgrade();
    test_concurrent_update_execution();

    puts("ALL PASS: automation definition/instruction pair publication and fail-closed recovery");
    return 0;
}
