/* Native regression for staged publication journals and boot reconciliation.
 * Uses real disposable filesystem state and stub ESP headers; deliberately no
 * linker wrapping so the same suite runs on macOS and Linux. */
#define _DARWIN_C_SOURCE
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
#include <unistd.h>

#include "esp_log.h"
#include "claw_utils_file.h"
#include "claw_utils_file_txn_journal.h"

#define TEST_PATH 1024

static char s_root[TEST_PATH];

typedef struct {
    char name[128];
    char target[TEST_PATH];
    char dir[TEST_PATH];
    char stage[TEST_PATH];
    char backup[TEST_PATH];
    char journal[TEST_PATH];
} fixture_t;

static void make_path(char *out, size_t cap, const char *fmt, const char *a, const char *b)
{
    const int n = snprintf(out, cap, fmt, a, b);
    assert(n > 0 && (size_t)n < cap);
}

static void make_dir(const char *path)
{
    if (mkdir(path, 0775) != 0) {
        assert(errno == EEXIST);
    }
}

static void fixture_init(fixture_t *fixture, const char *parent, const char *name)
{
    const int n = snprintf(fixture->name, sizeof(fixture->name), "%s", name);
    assert(n > 0 && (size_t)n < sizeof(fixture->name));
    make_path(fixture->target, sizeof(fixture->target), "%s/%s", parent, name);
    make_path(fixture->dir, sizeof(fixture->dir), "%s.claw-txn", fixture->target, "");
    make_path(fixture->stage, sizeof(fixture->stage), "%s/new", fixture->dir, "");
    make_path(fixture->backup, sizeof(fixture->backup), "%s/old", fixture->dir, "");
    make_path(fixture->journal, sizeof(fixture->journal), "%s/journal", fixture->dir, "");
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
    const int fd = open(path, O_RDONLY);
    assert(fd >= 0);
    unsigned char buffer[256];
    size_t offset = 0;
    for (;;) {
        const ssize_t got = read(fd, buffer, sizeof(buffer));
        assert(got >= 0);
        if (got == 0) break;
        assert((size_t)got <= size - offset);
        assert(memcmp(buffer, (const unsigned char *)data + offset, (size_t)got) == 0);
        offset += (size_t)got;
    }
    assert(offset == size);
    assert(close(fd) == 0);
}

static void expect_absent(const char *path)
{
    struct stat st;
    if (stat(path, &st) == 0) fprintf(stderr, "expected absent: %s\n", path);
    assert(stat(path, &st) != 0 && errno == ENOENT);
}

static void expect_directory(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
        fprintf(stderr, "expected directory: %s\n", path);
    }
    assert(stat(path, &st) == 0 && S_ISDIR(st.st_mode));
}

static void expect_regular(const char *path)
{
    struct stat st;
    assert(stat(path, &st) == 0 && S_ISREG(st.st_mode));
}

static void put_journal(const fixture_t *fixture, uint8_t phase, uint8_t flags,
                        uint64_t old_size, uint64_t new_size)
{
    uint8_t record[CLAW_UTILS_TXN_JOURNAL_RECORD_SIZE];
    assert(claw_utils_file_txn_journal_encode(phase, flags, fixture->name,
                                              old_size, new_size, record, sizeof(record)));
    write_bytes(fixture->journal, record, sizeof(record));
}

static void expect_recover(const fixture_t *fixture, claw_utils_file_txn_recovery_t expected)
{
    claw_utils_file_txn_recovery_t action = CLAW_UTILS_FILE_TXN_RECOVER_RETAINED;
    assert(claw_utils_file_txn_recover_dir(fixture->dir, &action) == ESP_OK);
    assert(action == expected);
}

static char *new_case(const char *name)
{
    static char path[TEST_PATH];
    make_path(path, sizeof(path), "%s/%s", s_root, name);
    make_dir(path);
    return path;
}

static const char old_data[] = "original-data";
static const char new_data[] = "replacement-data";

static void test_journal_lifecycle(void)
{
    assert(claw_utils_txn_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u);

    char *parent = new_case("lifecycle");
    fixture_t fixture;
    fixture_init(&fixture, parent, "file");
    expect_absent(fixture.target);

    claw_utils_file_txn_t txn = NULL;
    assert(claw_utils_file_txn_begin(fixture.target, &txn) == ESP_OK);
    expect_absent(fixture.target);
    expect_directory(fixture.dir);
    expect_bytes(fixture.stage, "", 0);

    uint8_t record[CLAW_UTILS_TXN_JOURNAL_RECORD_SIZE];
    const int fd = open(fixture.journal, O_RDONLY);
    assert(fd >= 0 && read(fd, record, sizeof(record)) == (ssize_t)sizeof(record));
    assert(close(fd) == 0);
    claw_utils_file_txn_journal_t journal;
    assert(claw_utils_file_txn_journal_decode(record, sizeof(record), &journal));
    assert(journal.phase == CLAW_UTILS_TXN_PHASE_STAGING);
    assert(journal.flags == 0);
    assert(journal.old_size == 0 && journal.new_size == 0);
    assert(strcmp(journal.target_name, fixture.name) == 0);

    assert(claw_utils_file_txn_write(txn, new_data, sizeof(new_data)) == ESP_OK);
    expect_absent(fixture.target);  /* staging never publishes */
    assert(claw_utils_file_txn_commit(txn) == ESP_OK);
    expect_bytes(fixture.target, new_data, sizeof(new_data));
    expect_absent(fixture.dir);

    fixture_init(&fixture, parent, "created");
    assert(claw_utils_file_txn_begin_new(fixture.target, &txn) == ESP_OK);
    const int cfd = open(fixture.journal, O_RDONLY);
    assert(cfd >= 0 && read(cfd, record, sizeof(record)) == (ssize_t)sizeof(record));
    assert(close(cfd) == 0);
    assert(claw_utils_file_txn_journal_decode(record, sizeof(record), &journal));
    assert(journal.flags == CLAW_UTILS_TXN_FLAG_CREATE_ONLY);
    assert(claw_utils_file_txn_write(txn, "new", 3) == ESP_OK);
    assert(claw_utils_file_txn_commit(txn) == ESP_OK);
    expect_bytes(fixture.target, "new", 3);
    expect_absent(fixture.dir);

    fixture_init(&fixture, parent, "empty");
    assert(claw_utils_file_write_atomic(fixture.target, NULL, 0) == ESP_OK);
    expect_bytes(fixture.target, "", 0);
    expect_absent(fixture.dir);

    char too_long[300];
    memset(too_long, 'a', sizeof(too_long) - 1);
    too_long[sizeof(too_long) - 1] = '\0';
    char too_long_path[TEST_PATH];
    const int too_long_len = snprintf(too_long_path, sizeof(too_long_path), "%s/%s", parent, too_long);
    assert(too_long_len > 0 && (size_t)too_long_len < sizeof(too_long_path));
    assert(claw_utils_file_txn_begin(too_long_path, &txn) == ESP_ERR_INVALID_SIZE);

    puts("PASS: journal created before stage, target hidden during staging, commit/abort cleanup");
}

static void test_no_publish_without_journal(void)
{
    char *parent = new_case("no-publish");
    fixture_t fixture;
    fixture_init(&fixture, parent, "replace");
    write_bytes(fixture.target, old_data, sizeof(old_data));

    claw_utils_file_txn_t txn = NULL;
    assert(claw_utils_file_txn_begin(fixture.target, &txn) == ESP_OK);
    assert(claw_utils_file_txn_write(txn, new_data, sizeof(new_data)) == ESP_OK);
    assert(unlink(fixture.journal) == 0);
    assert(claw_utils_file_txn_commit(txn) != ESP_OK);
    expect_bytes(fixture.target, old_data, sizeof(old_data));
    expect_absent(fixture.dir);

    if (geteuid() != 0) {
        fixture_init(&fixture, parent, "readonly-journal");
        write_bytes(fixture.target, old_data, sizeof(old_data));
        assert(claw_utils_file_txn_begin(fixture.target, &txn) == ESP_OK);
        assert(claw_utils_file_txn_write(txn, new_data, sizeof(new_data)) == ESP_OK);
        assert(chmod(fixture.journal, 0444) == 0);
        assert(claw_utils_file_txn_commit(txn) != ESP_OK);
        expect_bytes(fixture.target, old_data, sizeof(old_data));
        expect_absent(fixture.dir);

        fixture_init(&fixture, parent, "readonly-create");
        assert(claw_utils_file_txn_begin_new(fixture.target, &txn) == ESP_OK);
        assert(claw_utils_file_txn_write(txn, new_data, sizeof(new_data)) == ESP_OK);
        assert(chmod(fixture.journal, 0444) == 0);
        assert(claw_utils_file_txn_commit(txn) != ESP_OK);
        expect_absent(fixture.target);
        expect_absent(fixture.dir);
    }

    puts("PASS: missing/read-only journal aborts staging and never publishes");
}

static void test_recovery_actions(void)
{
    char *parent = new_case("recovery-actions");
    fixture_t fixture;

    fixture_init(&fixture, parent, "committed-backup");
    make_dir(fixture.dir);
    write_bytes(fixture.target, new_data, sizeof(new_data));
    write_bytes(fixture.backup, old_data, sizeof(old_data));
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_COMMITTED, 0, sizeof(old_data), sizeof(new_data));
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_COMMITTED);
    expect_bytes(fixture.target, new_data, sizeof(new_data));
    expect_absent(fixture.dir);

    fixture_init(&fixture, parent, "committed-nobackup");
    make_dir(fixture.dir);
    write_bytes(fixture.target, new_data, sizeof(new_data));
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_COMMITTED, 0, 0, sizeof(new_data));
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_COMMITTED);
    expect_bytes(fixture.target, new_data, sizeof(new_data));
    expect_absent(fixture.dir);

    fixture_init(&fixture, parent, "restore");
    make_dir(fixture.dir);
    write_bytes(fixture.backup, old_data, sizeof(old_data));
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_BACKED_UP, 0, sizeof(old_data), sizeof(new_data));
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_RESTORED);
    expect_bytes(fixture.target, old_data, sizeof(old_data));
    expect_absent(fixture.dir);

    fixture_init(&fixture, parent, "abort-pending");
    make_dir(fixture.dir);
    write_bytes(fixture.target, old_data, sizeof(old_data));
    write_bytes(fixture.stage, new_data, sizeof(new_data));
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_PREPARED, 0, sizeof(old_data), sizeof(new_data));
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_ABORTED);
    expect_bytes(fixture.target, old_data, sizeof(old_data));
    expect_absent(fixture.dir);

    fixture_init(&fixture, parent, "abort-create");
    make_dir(fixture.dir);
    write_bytes(fixture.stage, new_data, sizeof(new_data));
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_PREPARED, CLAW_UTILS_TXN_FLAG_CREATE_ONLY,
                0, sizeof(new_data));
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_ABORTED);
    expect_absent(fixture.target);
    expect_absent(fixture.dir);

    fixture_init(&fixture, parent, "abort-staging-partial");
    make_dir(fixture.dir);
    write_bytes(fixture.target, old_data, sizeof(old_data));
    write_bytes(fixture.stage, "partial", 7);
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_STAGING, 0, 0, 0);
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_ABORTED);
    expect_bytes(fixture.target, old_data, sizeof(old_data));
    expect_absent(fixture.dir);

    fixture_init(&fixture, parent, "abort-target-only");
    make_dir(fixture.dir);
    write_bytes(fixture.target, old_data, sizeof(old_data));
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_PREPARED, 0, sizeof(old_data), sizeof(new_data));
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_ABORTED);
    expect_bytes(fixture.target, old_data, sizeof(old_data));
    expect_absent(fixture.dir);

    fixture_init(&fixture, parent, "abort-duplicate");
    make_dir(fixture.dir);
    write_bytes(fixture.target, old_data, sizeof(old_data));
    write_bytes(fixture.backup, old_data, sizeof(old_data));
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_PREPARED, 0, sizeof(old_data), sizeof(new_data));
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_ABORTED);
    expect_bytes(fixture.target, old_data, sizeof(old_data));
    expect_absent(fixture.dir);

    fixture_init(&fixture, parent, "empty-meta");
    make_dir(fixture.dir);
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_STAGING, 0, 0, 0);
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_ABORTED);
    expect_absent(fixture.dir);

    puts("PASS: committed/restored/aborted states only; target bytes preserved");
}

static void test_recovery_retains(void)
{
    char *parent = new_case("recovery-retains");
    fixture_t fixture;

    fixture_init(&fixture, parent, "ambiguous-old-stage");
    make_dir(fixture.dir);
    write_bytes(fixture.stage, new_data, sizeof(new_data));
    write_bytes(fixture.backup, old_data, sizeof(old_data));
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_BACKED_UP, 0, sizeof(old_data), sizeof(new_data));
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_RETAINED);
    expect_bytes(fixture.stage, new_data, sizeof(new_data));
    expect_bytes(fixture.backup, old_data, sizeof(old_data));
    expect_absent(fixture.target);

    fixture_init(&fixture, parent, "committed-target-lost");
    make_dir(fixture.dir);
    write_bytes(fixture.backup, old_data, sizeof(old_data));
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_COMMITTED, 0, sizeof(old_data), sizeof(new_data));
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_RETAINED);
    expect_bytes(fixture.backup, old_data, sizeof(old_data));
    expect_absent(fixture.target);

    fixture_init(&fixture, parent, "committed-size-mismatch");
    make_dir(fixture.dir);
    write_bytes(fixture.target, "short", 5);
    write_bytes(fixture.backup, old_data, sizeof(old_data));
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_COMMITTED, 0, sizeof(old_data), sizeof(new_data));
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_RETAINED);
    expect_bytes(fixture.target, "short", 5);
    expect_bytes(fixture.backup, old_data, sizeof(old_data));

    fixture_init(&fixture, parent, "stage-size-mismatch");
    make_dir(fixture.dir);
    write_bytes(fixture.stage, "short", 5);
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_PREPARED, 0, 0, sizeof(new_data));
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_RETAINED);
    expect_bytes(fixture.stage, "short", 5);
    expect_absent(fixture.target);

    fixture_init(&fixture, parent, "journal-only-loss");
    make_dir(fixture.dir);
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_PREPARED, 0, 0, sizeof(new_data));
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_RETAINED);
    expect_regular(fixture.journal);

    fixture_init(&fixture, parent, "restore-old-wrong-size");
    make_dir(fixture.dir);
    write_bytes(fixture.backup, "short", 5);
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_BACKED_UP, 0, sizeof(old_data), sizeof(new_data));
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_RETAINED);
    expect_bytes(fixture.backup, "short", 5);
    expect_absent(fixture.target);

    fixture_init(&fixture, parent, "missing-journal");
    make_dir(fixture.dir);
    write_bytes(fixture.stage, new_data, sizeof(new_data));
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_RETAINED);
    expect_bytes(fixture.stage, new_data, sizeof(new_data));
    expect_absent(fixture.journal);

    fixture_init(&fixture, parent, "foreign-entry");
    make_dir(fixture.dir);
    write_bytes(fixture.stage, new_data, sizeof(new_data));
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_PREPARED, 0, 0, sizeof(new_data));
    char foreign[TEST_PATH];
    make_path(foreign, sizeof(foreign), "%s/foreign", fixture.dir, "");
    write_bytes(foreign, "x", 1);
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_RETAINED);
    expect_bytes(foreign, "x", 1);
    expect_bytes(fixture.stage, new_data, sizeof(new_data));

    fixture_init(&fixture, parent, "stage-is-dir");
    make_dir(fixture.dir);
    make_dir(fixture.stage);
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_PREPARED, 0, 0, sizeof(new_data));
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_RETAINED);
    expect_directory(fixture.stage);

    fixture_init(&fixture, parent, "journal-is-dir");
    make_dir(fixture.dir);
    make_dir(fixture.journal);
    expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_RETAINED);
    expect_directory(fixture.journal);

    puts("PASS: ambiguous states and foreign entries are retained untouched");
}

static void test_invalid_journals(void)
{
    char *parent = new_case("invalid-journals");
    fixture_t fixture;
    uint8_t record[CLAW_UTILS_TXN_JOURNAL_RECORD_SIZE];

    const struct {
        const char *name;
        uint8_t phase;
        uint8_t flags;
        const char *journal_name;
        size_t length;
        int corrupt_at;
    } cases[] = {
        {"bad-crc", CLAW_UTILS_TXN_PHASE_COMMITTED, 0, "file", 291, 40},
        {"bad-magic", CLAW_UTILS_TXN_PHASE_COMMITTED, 0, "file", 291, 0},
        {"bad-phase", 0, 0, "file", 291, -1},
        {"bad-flags", CLAW_UTILS_TXN_PHASE_COMMITTED, 0x80, "file", 291, -1},
        {"wrong-target", CLAW_UTILS_TXN_PHASE_COMMITTED, 0, "other", 291, -1},
        {"short-record", CLAW_UTILS_TXN_PHASE_COMMITTED, 0, "file", 10, -1},
        {"long-record", CLAW_UTILS_TXN_PHASE_COMMITTED, 0, "file", 300, -1},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        fixture_init(&fixture, parent, cases[i].name);
        make_dir(fixture.dir);
        write_bytes(fixture.target, new_data, sizeof(new_data));
        const uint8_t phase = cases[i].phase ? cases[i].phase : CLAW_UTILS_TXN_PHASE_COMMITTED;
        const uint8_t flags = (cases[i].flags & ~CLAW_UTILS_TXN_FLAG_CREATE_ONLY)
                                  ? 0 : cases[i].flags;
        assert(claw_utils_file_txn_journal_encode(
            phase, flags, cases[i].journal_name,
            0, sizeof(new_data), record, sizeof(record)));
        if (cases[i].phase == 0) record[CLAW_UTILS_TXN_JOURNAL_OFF_PHASE] = 0;
        if (cases[i].flags & ~CLAW_UTILS_TXN_FLAG_CREATE_ONLY) {
            record[CLAW_UTILS_TXN_JOURNAL_OFF_FLAGS] = cases[i].flags;
        }
        if (cases[i].corrupt_at >= 0) record[cases[i].corrupt_at] ^= 0x5a;
        if (cases[i].length == sizeof(record)) {
            write_bytes(fixture.journal, record, sizeof(record));
        } else if (cases[i].length < sizeof(record)) {
            write_bytes(fixture.journal, record, cases[i].length);
        } else {
            write_bytes(fixture.journal, record, sizeof(record));
            const int fd = open(fixture.journal, O_WRONLY | O_APPEND);
            assert(fd >= 0 && write(fd, "x", 1) == 1 && close(fd) == 0);
        }
        expect_recover(&fixture, CLAW_UTILS_FILE_TXN_RECOVER_RETAINED);
        expect_bytes(fixture.target, new_data, sizeof(new_data));
        expect_directory(fixture.dir);
    }

    fixture_t not_txn;
    fixture_init(&not_txn, parent, "plain");
    char plain[TEST_PATH];
    make_path(plain, sizeof(plain), "%s/plain", parent, "");
    make_dir(plain);
    claw_utils_file_txn_recovery_t action = CLAW_UTILS_FILE_TXN_RECOVER_RETAINED;
    assert(claw_utils_file_txn_recover_dir(plain, &action) == ESP_ERR_INVALID_ARG);

    puts("PASS: corrupted, mismatched, truncated and non-transaction directories retained");
}

static void test_lazy_acquire(void)
{
    char *parent = new_case("lazy-acquire");
    fixture_t fixture;

    fixture_init(&fixture, parent, "committed-live");
    make_dir(fixture.dir);
    write_bytes(fixture.target, new_data, sizeof(new_data));
    write_bytes(fixture.backup, old_data, sizeof(old_data));
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_COMMITTED, 0, sizeof(old_data), sizeof(new_data));

    claw_utils_file_txn_t txn = NULL;
    assert(claw_utils_file_txn_begin(fixture.target, &txn) == ESP_ERR_INVALID_STATE);
    expect_bytes(fixture.target, new_data, sizeof(new_data));
    expect_bytes(fixture.backup, old_data, sizeof(old_data));
    expect_regular(fixture.journal);
    expect_absent(fixture.stage);

    fixture_init(&fixture, parent, "restorable");
    make_dir(fixture.dir);
    write_bytes(fixture.backup, old_data, sizeof(old_data));
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_BACKED_UP, 0, sizeof(old_data), sizeof(new_data));
    assert(claw_utils_file_txn_begin(fixture.target, &txn) == ESP_ERR_INVALID_STATE);
    expect_absent(fixture.target);  /* lazy acquisition never restores */
    expect_bytes(fixture.backup, old_data, sizeof(old_data));

    fixture_init(&fixture, parent, "foreign");
    make_dir(fixture.dir);
    write_bytes(fixture.stage, "foreign", 7);
    assert(claw_utils_file_txn_begin(fixture.target, &txn) == ESP_ERR_INVALID_STATE);
    expect_bytes(fixture.stage, "foreign", 7);
    expect_absent(fixture.target);

    puts("PASS: lazy acquisition refuses existing directories and never resurrects targets");
}

static void test_scan(void)
{
    char *parent = new_case("scan");
    fixture_t root_fx, nested_fx, foreign_fx, fixture;
    claw_utils_file_txn_scan_report_t report;

    make_dir((char *)parent);
    char d1[TEST_PATH], d2[TEST_PATH];
    make_path(d1, sizeof(d1), "%s/d1", parent, "");
    make_path(d2, sizeof(d2), "%s/d2", d1, "");
    make_dir(d1);
    make_dir(d2);

    fixture_init(&root_fx, parent, "root");
    make_dir(root_fx.dir);
    write_bytes(root_fx.target, new_data, sizeof(new_data));
    put_journal(&root_fx, CLAW_UTILS_TXN_PHASE_COMMITTED, 0, 0, sizeof(new_data));

    fixture_init(&nested_fx, d2, "nested");
    make_dir(nested_fx.dir);
    write_bytes(nested_fx.backup, old_data, sizeof(old_data));
    put_journal(&nested_fx, CLAW_UTILS_TXN_PHASE_BACKED_UP, 0, sizeof(old_data), sizeof(new_data));

    fixture_init(&foreign_fx, d1, "foreign");
    make_dir(foreign_fx.dir);
    write_bytes(foreign_fx.stage, "x", 1);
    char foreign[TEST_PATH];
    make_path(foreign, sizeof(foreign), "%s/foreign", foreign_fx.dir, "");
    write_bytes(foreign, "x", 1);

    char broken[TEST_PATH];
    make_path(broken, sizeof(broken), "%s/broken", parent, "");
    assert(symlink("does-not-exist", broken) == 0);

    assert(claw_utils_file_txn_scan(NULL, &report) == ESP_ERR_INVALID_ARG);
    assert(claw_utils_file_txn_scan(parent, NULL) == ESP_ERR_INVALID_ARG);
    char missing_root[TEST_PATH];
    make_path(missing_root, sizeof(missing_root), "%s/missing", parent, "");
    assert(claw_utils_file_txn_scan(missing_root, &report) == ESP_ERR_NOT_FOUND);

    assert(claw_utils_file_txn_scan(parent, &report) == ESP_OK);
    assert(report.transactions_found == 3);
    assert(report.cleaned == 1);
    assert(report.restored == 1);
    assert(report.retained == 1);
    assert(report.errors == 1);
    expect_bytes(root_fx.target, new_data, sizeof(new_data));
    expect_bytes(nested_fx.target, old_data, sizeof(old_data));
    expect_bytes(foreign_fx.stage, "x", 1);
    expect_bytes(foreign, "x", 1);
    expect_absent(root_fx.dir);
    expect_absent(nested_fx.dir);
    expect_absent(foreign_fx.journal);

    /* Depth cap: a transaction below the configured limit is not visited. */
    char deep[TEST_PATH];
    snprintf(deep, sizeof(deep), "%s", parent);
    for (int i = 0; i < CLAW_UTILS_TXN_SCAN_DEPTH_MAX + 1; ++i) {
        char next[TEST_PATH];
        make_path(next, sizeof(next), "%s/deep", deep, "");
        make_dir(next);
        snprintf(deep, sizeof(deep), "%s", next);
    }
    fixture_init(&fixture, deep, "too-deep");
    make_dir(fixture.dir);
    put_journal(&fixture, CLAW_UTILS_TXN_PHASE_STAGING, 0, 0, 0);
    assert(claw_utils_file_txn_scan(parent, &report) == ESP_OK);
    assert(report.truncated);
    expect_directory(fixture.dir);

    /* Entry cap: stop after the configured number of entries. */
    char entries_case[TEST_PATH];
    make_path(entries_case, sizeof(entries_case), "%s/entries", parent, "");
    make_dir(entries_case);
    for (unsigned i = 0; i < CLAW_UTILS_TXN_SCAN_ENTRIES_MAX + 4; ++i) {
        char path[TEST_PATH];
        snprintf(path, sizeof(path), "%s/f%02u", entries_case, i);
        write_bytes(path, "x", 1);
    }
    assert(claw_utils_file_txn_scan(entries_case, &report) == ESP_OK);
    assert(report.entries == CLAW_UTILS_TXN_SCAN_ENTRIES_MAX);
    assert(report.truncated);

    /* Transaction cap: only the configured number of transaction dirs is acted on. */
    char txn_case[TEST_PATH];
    make_path(txn_case, sizeof(txn_case), "%s/txns", parent, "");
    make_dir(txn_case);
    fixture_t txns[CLAW_UTILS_TXN_SCAN_TXN_MAX + 2];
    for (unsigned i = 0; i < CLAW_UTILS_TXN_SCAN_TXN_MAX + 2; ++i) {
        char name[32];
        snprintf(name, sizeof(name), "t%u", i);
        fixture_init(&txns[i], txn_case, name);
        make_dir(txns[i].dir);
        put_journal(&txns[i], CLAW_UTILS_TXN_PHASE_STAGING, 0, 0, 0);
    }
    assert(claw_utils_file_txn_scan(txn_case, &report) == ESP_OK);
    assert(report.transactions_found == CLAW_UTILS_TXN_SCAN_TXN_MAX + 2);
    assert(report.cleaned == CLAW_UTILS_TXN_SCAN_TXN_MAX);
    assert(report.truncated);
    unsigned remaining = 0;
    for (unsigned i = 0; i < CLAW_UTILS_TXN_SCAN_TXN_MAX + 2; ++i) {
        struct stat st;
        if (stat(txns[i].dir, &st) == 0) {
            assert(S_ISDIR(st.st_mode));
            remaining++;
        } else {
            assert(errno == ENOENT);
        }
    }
    assert(remaining == 2);

    puts("PASS: bounded scan recovers valid states, aggregates errors and truncates on caps");
}

static void test_move(void)
{
    char *parent = new_case("move");
    fixture_t source, destination;
    fixture_init(&source, parent, "source");
    fixture_init(&destination, parent, "destination");
    write_bytes(source.target, new_data, sizeof(new_data));
    write_bytes(destination.target, old_data, sizeof(old_data));
    assert(claw_utils_file_move_atomic(source.target, destination.target) == ESP_OK);
    expect_absent(source.target);
    expect_bytes(destination.target, new_data, sizeof(new_data));
    expect_absent(source.dir);
    expect_absent(destination.dir);

    fixture_init(&source, parent, "interrupted");
    write_bytes(source.target, old_data, sizeof(old_data));
    make_dir(source.dir);
    put_journal(&source, CLAW_UTILS_TXN_PHASE_STAGING, 0, 0, 0);
    expect_recover(&source, CLAW_UTILS_FILE_TXN_RECOVER_CLEANED_ABORTED);
    expect_bytes(source.target, old_data, sizeof(old_data));
    expect_absent(source.dir);

    puts("PASS: move cleans both leases; interrupted source lease never deletes its file");
}

int main(void)
{
    char template[] = "/tmp/claw-txn-journal-XXXXXX";
    assert(mkdtemp(template) != NULL);
    snprintf(s_root, sizeof(s_root), "%s", template);

    test_journal_lifecycle();
    test_no_publish_without_journal();
    test_recovery_actions();
    test_recovery_retains();
    test_invalid_journals();
    test_lazy_acquire();
    test_scan();
    test_move();
    puts("ALL PASS: staged transaction journal and bounded reconciliation");
    return 0;
}
