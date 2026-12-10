/*
 * Host regression for the durable attachment identity/ownership manifest.
 *
 * Compiles the real claw_utils_attachment_manifest.c and the real staged file
 * publication helper. Files live in a private temporary DATA root; only the
 * ESP-IDF error/log shims and the mbedtls SHA-256 surface are host adapters.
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

#include <openssl/sha.h>

#include "claw_utils_attachment_manifest.h"
#include "esp_log.h"

static char s_root[400];
static char s_webim[480];
static char s_manifest[480];

void host_log_noop(const char *tag, const char *format, ...)
{
    (void)tag;
    (void)format;
}

const char *esp_err_to_name(esp_err_t err)
{
    return err == ESP_OK ? "ESP_OK" : "ESP_ERROR";
}

static void join_webim(char *out, size_t size, const char *name)
{
    int written = snprintf(out, size, "%s/%s", s_webim, name);
    assert(written > 0 && (size_t)written < size);
}

static void put_bytes(const char *path, const void *bytes, size_t size)
{
    FILE *file = fopen(path, "wb");
    assert(file);
    assert(fwrite(bytes, 1, size, file) == size);
    assert(fclose(file) == 0);
}

static void put_webim(const char *name, const void *bytes, size_t size)
{
    char path[512];
    join_webim(path, sizeof(path), name);
    put_bytes(path, bytes, size);
}

static bool file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

static bool file_contains(const char *path, const char *needle)
{
    char buffer[4096];
    FILE *file = fopen(path, "rb");
    size_t read;

    assert(file);
    read = fread(buffer, 1, sizeof(buffer) - 1, file);
    assert(!ferror(file));
    assert(fclose(file) == 0);
    buffer[read] = '\0';
    return strstr(buffer, needle) != NULL;
}

static void path_of_webim(char *out, size_t size, const char *name)
{
    char full[512];
    join_webim(full, sizeof(full), name);
    snprintf(out, size, "/inbox/webim/%s", name);
}

static void make_record(claw_attachment_manifest_record_t *record,
                        const char *name, const void *bytes, size_t size,
                        const char *owner, bool temporary, bool referenced,
                        int64_t created_at_ms)
{
    char relative[CLAW_ATTACHMENT_MANIFEST_PATH_MAX];

    memset(record, 0, sizeof(*record));
    path_of_webim(relative, sizeof(relative), name);
    snprintf(record->path, sizeof(record->path), "%s", relative);
    record->size = size;
    assert(SHA256((const unsigned char *)bytes, size, record->sha256) != NULL);
    snprintf(record->owner, sizeof(record->owner), "%s", owner);
    snprintf(record->owner_ref, sizeof(record->owner_ref), "session-abcd");
    snprintf(record->message_ref, sizeof(record->message_ref), "message-%s", name);
    record->created_at_ms = created_at_ms;
    record->last_seen_ms = created_at_ms;
    record->temporary = temporary;
    record->referenced = referenced;
}

static claw_attachment_manifest_handle_t new_handle(void)
{
    claw_attachment_manifest_handle_t handle = NULL;
    claw_attachment_manifest_config_t config = {.data_root = s_root};

    assert(claw_attachment_manifest_create(&config, &handle) == ESP_OK);
    assert(handle);
    return handle;
}

static void reset_manifest(claw_attachment_manifest_handle_t handle)
{
    assert(unlink(s_manifest) == 0 || errno == ENOENT);
    assert(claw_attachment_manifest_reload(handle) == ESP_OK);
    assert(claw_attachment_manifest_count(handle) == 0);
}

static void add_file_record(claw_attachment_manifest_handle_t handle,
                            const char *name, const void *bytes, size_t size,
                            const char *owner, bool temporary, bool referenced,
                            int64_t created_at_ms)
{
    claw_attachment_manifest_record_t record;

    put_webim(name, bytes, size);
    make_record(&record, name, bytes, size, owner, temporary, referenced,
                created_at_ms);
    assert(claw_attachment_manifest_add(handle, &record) == ESP_OK);
}

static void expect_manifest_empty(claw_attachment_manifest_handle_t handle)
{
    assert(claw_attachment_manifest_count(handle) == 0);
}

static void test_atomic_save_load(void)
{
    claw_attachment_manifest_handle_t handle = new_handle();
    claw_attachment_manifest_handle_t reloaded = new_handle();
    claw_attachment_manifest_record_t record;
    const char payload[] = "atomic manifest payload";
    char txn_dir[520];

    assert(claw_attachment_manifest_load(handle) == ESP_OK);
    expect_manifest_empty(handle);
    assert(!file_exists(s_manifest));

    put_webim("atomic.png", payload, sizeof(payload) - 1);
    make_record(&record, "atomic.png", payload, sizeof(payload) - 1,
                CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, true, true, 1000);
    assert(claw_attachment_manifest_add(handle, &record) == ESP_OK);
    assert(claw_attachment_manifest_save(handle) == ESP_OK);
    assert(file_exists(s_manifest));
    assert(file_contains(s_manifest, "CLAW-ATTACH-MANIFEST/1"));
    assert(file_contains(s_manifest, "generation=1"));
    assert(file_contains(s_manifest, "records=1"));
    snprintf(txn_dir, sizeof(txn_dir), "%s.claw-txn", s_manifest);
    assert(!file_exists(txn_dir));

    assert(claw_attachment_manifest_load(reloaded) == ESP_OK);
    assert(claw_attachment_manifest_count(reloaded) == 1);
    assert(strcmp(claw_attachment_manifest_get(reloaded, 0)->path,
                  record.path) == 0);
    assert(claw_attachment_manifest_get(reloaded, 0)->size == record.size);
    assert(memcmp(claw_attachment_manifest_get(reloaded, 0)->sha256,
                  record.sha256, 32) == 0);

    /* A stale unresolved transaction must block the replacement and leave the
     * previously published manifest readable. */
    assert(mkdir(txn_dir, 0775) == 0);
    const char other[] = "other";
    put_webim("other.png", other, sizeof(other) - 1);
    make_record(&record, "other.png", other, sizeof(other) - 1,
                CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, true, true, 2000);
    assert(claw_attachment_manifest_add(handle, &record) == ESP_OK);
    assert(claw_attachment_manifest_save(handle) == ESP_ERR_INVALID_STATE);
    assert(claw_attachment_manifest_reload(handle) == ESP_OK);
    assert(claw_attachment_manifest_count(handle) == 1);
    assert(rmdir(txn_dir) == 0);
    assert(claw_attachment_manifest_save(handle) == ESP_OK);
    assert(file_contains(s_manifest, "generation=2"));

    claw_attachment_manifest_delete(reloaded);
    claw_attachment_manifest_delete(handle);
    puts("PASS: atomic save/load, generation and interrupted-publication guard");
}

static void write_manifest_text(const char *text)
{
    put_bytes(s_manifest, text, strlen(text));
}

static void test_corrupt_and_partial(void)
{
    claw_attachment_manifest_handle_t handle = new_handle();
    char first_quarantine[520];
    char second_quarantine[520];
    char truncated[1024];
    claw_attachment_manifest_record_t record;

    snprintf(first_quarantine, sizeof(first_quarantine), "%s.corrupt", s_manifest);
    snprintf(second_quarantine, sizeof(second_quarantine), "%s.corrupt.1", s_manifest);
    (void)unlink(first_quarantine);
    (void)unlink(second_quarantine);

    write_manifest_text("this is not a manifest\n");
    assert(claw_attachment_manifest_load(handle) == ESP_ERR_INVALID_STATE);
    assert(claw_attachment_manifest_is_degraded(handle));
    expect_manifest_empty(handle);
    assert(file_exists(first_quarantine));
    assert(file_contains(first_quarantine, "this is not a manifest"));
    assert(!file_exists(s_manifest));

    /* The handle may publish a fresh manifest after quarantine. */
    const char payload[] = "fresh";
    put_webim("fresh.png", payload, sizeof(payload) - 1);
    make_record(&record, "fresh.png", payload, sizeof(payload) - 1,
                CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, true, true, 3000);
    assert(claw_attachment_manifest_add(handle, &record) == ESP_OK);
    assert(claw_attachment_manifest_save(handle) == ESP_OK);
    assert(file_exists(s_manifest));

    /* A partial record is rejected as a whole, not adopted field by field. */
    snprintf(truncated, sizeof(truncated),
             "CLAW-ATTACH-MANIFEST/1\n"
             "generation=7\n"
             "records=1\n"
             "record\n"
             "path=/inbox/webim/partial.png\n"
             "size=5\n"
             "sha256=%064d\n"
             "owner=webim\n",
             0);
    write_manifest_text(truncated);
    assert(claw_attachment_manifest_load(handle) == ESP_ERR_INVALID_STATE);
    expect_manifest_empty(handle);
    assert(file_exists(second_quarantine));
    assert(file_contains(second_quarantine, "partial.png"));
    assert(!file_exists(s_manifest));

    write_manifest_text("CLAW-ATTACH-MANIFEST/1\ngeneration=1\nrecords=0\nendmanifest\n");
    assert(claw_attachment_manifest_load(handle) == ESP_OK);
    expect_manifest_empty(handle);

    claw_attachment_manifest_delete(handle);
    puts("PASS: corrupt and partial manifests are quarantined, never partially adopted");
}

static void test_reconcile_and_verify(void)
{
    claw_attachment_manifest_handle_t handle = new_handle();
    claw_attachment_manifest_reconcile_report_t report;
    claw_attachment_manifest_status_t status;
    claw_attachment_manifest_record_t record;
    char changed_path[512];
    const char ok[] = "okay";
    const char changed_record_bytes[] = "abcde";
    const char changed_actual_bytes[] = "xyz";

    reset_manifest(handle);
    add_file_record(handle, "ok.png", ok, sizeof(ok) - 1,
                    CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, false, true, 1000);

    make_record(&record, "missing.png", "gone", 4,
                CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, false, true, 1000);
    assert(claw_attachment_manifest_add(handle, &record) == ESP_OK);

    make_record(&record, "changed.png", changed_record_bytes,
                sizeof(changed_record_bytes) - 1,
                CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, false, true, 1000);
    assert(claw_attachment_manifest_add(handle, &record) == ESP_OK);
    join_webim(changed_path, sizeof(changed_path), "changed.png");
    put_bytes(changed_path, changed_actual_bytes, sizeof(changed_actual_bytes) - 1);

    add_file_record(handle, "unknown-owner.png", "mystery", 7, "mystery",
                    false, true, 1000);

    assert(claw_attachment_manifest_save(handle) == ESP_OK);
    assert(claw_attachment_manifest_load(handle) == ESP_OK);
    assert(claw_attachment_manifest_count(handle) == 4);

    memset(&report, 0, sizeof(report));
    assert(claw_attachment_manifest_reconcile(handle, &report) == ESP_OK);
    assert(report.found == 4);
    assert(report.available == 2);
    assert(report.missing == 1);
    assert(report.changed == 1);
    assert(report.owner_unknown == 1);
    assert(report.invalid == 0);
    /* Reconciliation retains every record, including missing and changed. */
    assert(claw_attachment_manifest_count(handle) == 4);

    assert(claw_attachment_manifest_verify_path(
               handle, "/inbox/webim/ok.png", &status, NULL) == ESP_OK);
    assert(status == CLAW_ATTACHMENT_MANIFEST_OK);
    assert(claw_attachment_manifest_verify_path(
               handle, "/inbox/webim/missing.png", &status, NULL) == ESP_OK);
    assert(status == CLAW_ATTACHMENT_MANIFEST_MISSING);
    assert(claw_attachment_manifest_verify_path(
               handle, "/inbox/webim/changed.png", &status, NULL) == ESP_OK);
    assert(status == CLAW_ATTACHMENT_MANIFEST_CHANGED);
    assert(claw_attachment_manifest_verify_path(
               handle, "/inbox/webim/not-recorded.png", &status, NULL) == ESP_OK);
    assert(status == CLAW_ATTACHMENT_MANIFEST_NOT_TRACKED);

    claw_attachment_manifest_delete(handle);
    puts("PASS: reboot reconciliation retains missing/changed/unknown records");
}

static void test_same_path_replacement(void)
{
    claw_attachment_manifest_handle_t handle = new_handle();
    claw_attachment_manifest_status_t status;
    claw_attachment_manifest_record_t replacement;
    claw_attachment_manifest_record_t original;
    const char before[] = "abc";
    const char after[] = "abd";

    reset_manifest(handle);
    add_file_record(handle, "replace.png", before, sizeof(before) - 1,
                    CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, false, true, 1000);
    assert(claw_attachment_manifest_find(handle, "/inbox/webim/replace.png"));
    original = *claw_attachment_manifest_find(handle, "/inbox/webim/replace.png");
    assert(claw_attachment_manifest_save(handle) == ESP_OK);

    put_webim("replace.png", after, sizeof(after) - 1);
    assert(claw_attachment_manifest_verify_path(
               handle, "/inbox/webim/replace.png", &status, NULL) == ESP_OK);
    assert(status == CLAW_ATTACHMENT_MANIFEST_CHANGED);

    make_record(&replacement, "replace.png", after, sizeof(after) - 1,
                CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, false, true, 2000);
    assert(claw_attachment_manifest_add(handle, &replacement) ==
           ESP_ERR_INVALID_STATE);
    assert(memcmp(claw_attachment_manifest_find(
                      handle, "/inbox/webim/replace.png")->sha256,
                  original.sha256, 32) == 0);
    assert(claw_attachment_manifest_load(handle) == ESP_OK);
    assert(memcmp(claw_attachment_manifest_find(
                      handle, "/inbox/webim/replace.png")->sha256,
                  original.sha256, 32) == 0);
    assert(claw_attachment_manifest_verify_path(
               handle, "/inbox/webim/replace.png", &status, NULL) == ESP_OK);
    assert(status == CLAW_ATTACHMENT_MANIFEST_CHANGED);

    put_webim("replace.png", before, sizeof(before) - 1);
    assert(claw_attachment_manifest_verify_path(
               handle, "/inbox/webim/replace.png", &status, NULL) == ESP_OK);
    assert(status == CLAW_ATTACHMENT_MANIFEST_OK);

    /* A second positive owner must not silently take over the same path. */
    make_record(&replacement, "replace.png", before, sizeof(before) - 1,
                "telegram", false, true, 4000);
    assert(claw_attachment_manifest_add(handle, &replacement) ==
           ESP_ERR_INVALID_STATE);

    claw_attachment_manifest_delete(handle);
    puts("PASS: same-path replacement conflicts and is never adopted");
}

static void test_unknown_owner_retention(int64_t now_ms)
{
    claw_attachment_manifest_handle_t handle = new_handle();
    claw_attachment_manifest_cleanup_report_t report;
    claw_attachment_manifest_record_t record;
    const char payload[] = "unknown";
    char path[512];

    reset_manifest(handle);
    add_file_record(handle, "unknown-retain.png", payload, sizeof(payload) - 1,
                    "mystery", true, false, now_ms - 7200 * 1000);
    /* A later positive claim for the same bytes must not overwrite an
     * unknown/ambiguous owner; the record stays exempt from cleanup. */
    make_record(&record, "unknown-retain.png", payload, sizeof(payload) - 1,
                CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, true, true,
                now_ms - 7200 * 1000);
    assert(claw_attachment_manifest_add(handle, &record) == ESP_OK);
    assert(strcmp(claw_attachment_manifest_find(
                      handle, "/inbox/webim/unknown-retain.png")->owner,
                  "mystery") == 0);
    assert(claw_attachment_manifest_mark_unreferenced(
               handle, "/inbox/webim/unknown-retain.png", now_ms) == ESP_OK);
    assert(claw_attachment_manifest_save(handle) == ESP_OK);

    memset(&report, 0, sizeof(report));
    assert(claw_attachment_manifest_cleanup(handle, now_ms, 3600, 8, true,
                                            &report) == ESP_OK);
    assert(report.deleted == 0);
    assert(report.retained_unknown_owner == 1);
    assert(report.eligible == 0);

    memset(&report, 0, sizeof(report));
    assert(claw_attachment_manifest_cleanup(handle, now_ms, 3600, 8, false,
                                            &report) == ESP_OK);
    assert(report.deleted == 0);
    assert(report.retained_unknown_owner == 1);
    join_webim(path, sizeof(path), "unknown-retain.png");
    assert(file_exists(path));
    assert(claw_attachment_manifest_count(handle) == 1);
    assert(strcmp(claw_attachment_manifest_get(handle, 0)->owner, "mystery") == 0);
    assert(claw_attachment_manifest_load(handle) == ESP_OK);
    assert(claw_attachment_manifest_count(handle) == 1);
    assert(strcmp(claw_attachment_manifest_get(handle, 0)->owner, "mystery") == 0);

    claw_attachment_manifest_delete(handle);
    puts("PASS: unknown owners are retained and never cleanup candidates");
}

static void test_ttl_only_owned_unreferenced(int64_t now_ms)
{
    claw_attachment_manifest_handle_t handle = new_handle();
    claw_attachment_manifest_cleanup_report_t report;
    claw_attachment_manifest_record_t record;
    char path[512];
    const int64_t old = now_ms - 7200 * 1000;

    reset_manifest(handle);
    add_file_record(handle, "ttl-delete.png", "del", 3,
                    CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, true, false, old);
    add_file_record(handle, "ttl-referenced.png", "ref", 3,
                    CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, true, true, old);
    add_file_record(handle, "ttl-permanent.png", "per", 4,
                    CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, false, false, old);
    add_file_record(handle, "ttl-unknown.png", "mys", 3,
                    "mystery", true, false, old);
    add_file_record(handle, "ttl-changed.png", "old", 3,
                    CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, true, false, old);
    put_webim("ttl-changed.png", "new", 3);
    make_record(&record, "ttl-missing.png", "mis", 3,
                CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, true, false, old);
    assert(claw_attachment_manifest_add(handle, &record) == ESP_OK);
    /* Not in the manifest: never an orphan deletion candidate by name or age. */
    put_webim("ttl-orphan.png", "orp", 3);
    assert(claw_attachment_manifest_save(handle) == ESP_OK);

    memset(&report, 0, sizeof(report));
    assert(claw_attachment_manifest_cleanup(handle, now_ms, 3600, 8, true,
                                            &report) == ESP_OK);
    assert(report.examined == 6);
    assert(report.eligible == 3);          /* delete + changed + missing */
    assert(report.deleted == 0);
    assert(report.retained_referenced == 1);
    assert(report.retained_unknown_owner == 1);
    assert(!report.limited);

    memset(&report, 0, sizeof(report));
    assert(claw_attachment_manifest_cleanup(handle, now_ms, 3600, 8, false,
                                            &report) == ESP_OK);
    assert(report.deleted == 1);
    assert(report.retained_unverified == 2);
    assert(report.retained_referenced == 1);
    assert(report.retained_unknown_owner == 1);
    assert(!report.limited);               /* max_deletes was not reached */
    join_webim(path, sizeof(path), "ttl-delete.png");
    assert(!file_exists(path));
    join_webim(path, sizeof(path), "ttl-referenced.png");
    assert(file_exists(path));
    join_webim(path, sizeof(path), "ttl-permanent.png");
    assert(file_exists(path));
    join_webim(path, sizeof(path), "ttl-unknown.png");
    assert(file_exists(path));
    join_webim(path, sizeof(path), "ttl-changed.png");
    assert(file_exists(path));
    join_webim(path, sizeof(path), "ttl-orphan.png");
    assert(file_exists(path));
    assert(!claw_attachment_manifest_find(handle, "/inbox/webim/ttl-delete.png"));
    assert(claw_attachment_manifest_find(handle, "/inbox/webim/ttl-missing.png"));

    assert(claw_attachment_manifest_load(handle) == ESP_OK);
    assert(claw_attachment_manifest_count(handle) == 5);
    assert(!claw_attachment_manifest_find(handle, "/inbox/webim/ttl-delete.png"));

    claw_attachment_manifest_delete(handle);
    puts("PASS: TTL removes only positively owned, unreferenced, verified temporaries");
}

static void test_cleanup_limits(int64_t now_ms)
{
    claw_attachment_manifest_handle_t handle = new_handle();
    claw_attachment_manifest_cleanup_report_t report;
    const int64_t old = now_ms - 7200 * 1000;
    char path[512];

    reset_manifest(handle);
    add_file_record(handle, "limit-a.png", "aaa", 3,
                    CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, true, false, old);
    add_file_record(handle, "limit-b.png", "bbb", 3,
                    CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, true, false, old);
    add_file_record(handle, "limit-c.png", "ccc", 3,
                    CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, true, false, old);
    assert(claw_attachment_manifest_save(handle) == ESP_OK);
    assert(claw_attachment_manifest_count(handle) == 3);

    memset(&report, 0, sizeof(report));
    assert(claw_attachment_manifest_cleanup(handle, now_ms, 3600, 1, true,
                                            &report) == ESP_OK);
    assert(report.deleted == 0);
    assert(report.eligible == 3);
    assert(report.limited);

    memset(&report, 0, sizeof(report));
    assert(claw_attachment_manifest_cleanup(handle, now_ms, 3600, 1, false,
                                            &report) == ESP_OK);
    assert(report.deleted == 1);
    assert(report.limited);
    assert(claw_attachment_manifest_count(handle) == 2);

    memset(&report, 0, sizeof(report));
    assert(claw_attachment_manifest_cleanup(handle, now_ms, 3600, 1, false,
                                            &report) == ESP_OK);
    assert(report.deleted == 1);
    assert(report.limited);
    assert(claw_attachment_manifest_count(handle) == 1);

    memset(&report, 0, sizeof(report));
    assert(claw_attachment_manifest_cleanup(handle, now_ms, 3600, 4, false,
                                            &report) == ESP_OK);
    assert(report.deleted == 1);
    assert(!report.limited);
    assert(claw_attachment_manifest_count(handle) == 0);

    join_webim(path, sizeof(path), "limit-a.png");
    assert(!file_exists(path));
    join_webim(path, sizeof(path), "limit-b.png");
    assert(!file_exists(path));
    join_webim(path, sizeof(path), "limit-c.png");
    assert(!file_exists(path));
    assert(claw_attachment_manifest_load(handle) == ESP_OK);
    assert(claw_attachment_manifest_count(handle) == 0);

    claw_attachment_manifest_delete(handle);
    puts("PASS: cleanup honors bounded preview and deletion limits");
}

static void test_record_limit_and_owner_conflict(void)
{
    claw_attachment_manifest_handle_t handle = new_handle();
    claw_attachment_manifest_record_t record;
    char name[32];

    /* Unknown owners are never evicted, so a table full of them fails the new
     * positive record explicitly instead of silently discarding ownership. */
    reset_manifest(handle);
    for (size_t i = 0; i < CLAW_ATTACHMENT_MANIFEST_MAX_RECORDS; i++) {
        snprintf(name, sizeof(name), "bound-%u.png", (unsigned)i);
        make_record(&record, name, name, strlen(name), "mystery",
                    false, true, 1000 + (int64_t)i);
        assert(claw_attachment_manifest_add(handle, &record) == ESP_OK);
    }
    assert(claw_attachment_manifest_count(handle) ==
           CLAW_ATTACHMENT_MANIFEST_MAX_RECORDS);
    make_record(&record, "bound-overflow.png", "x", 1,
                CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, false, true, 2000);
    assert(claw_attachment_manifest_add(handle, &record) == ESP_ERR_NO_MEM);

    /* Refreshing an identical record does not consume another slot. */
    make_record(&record, "bound-0.png", "bound-0.png", strlen("bound-0.png"),
                "mystery", false, true, 3000);
    assert(claw_attachment_manifest_add(handle, &record) == ESP_OK);
    assert(claw_attachment_manifest_count(handle) ==
           CLAW_ATTACHMENT_MANIFEST_MAX_RECORDS);

    assert(claw_attachment_manifest_save(handle) == ESP_OK);
    assert(claw_attachment_manifest_load(handle) == ESP_OK);
    assert(claw_attachment_manifest_count(handle) ==
           CLAW_ATTACHMENT_MANIFEST_MAX_RECORDS);

    claw_attachment_manifest_delete(handle);
    puts("PASS: bounded record capacity, unknown-owner retention and owner conflicts");
}

static void test_capacity_eviction_keeps_file(void)
{
    claw_attachment_manifest_handle_t handle = new_handle();
    claw_attachment_manifest_record_t record;
    char name[32];
    char oldest_path[512];

    reset_manifest(handle);
    for (size_t i = 0; i < CLAW_ATTACHMENT_MANIFEST_MAX_RECORDS; i++) {
        snprintf(name, sizeof(name), "evict-%u.png", (unsigned)i);
        add_file_record(handle, name, "x", 1,
                        CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, false, true,
                        1000 + (int64_t)i);
    }
    join_webim(oldest_path, sizeof(oldest_path), "evict-0.png");
    assert(file_exists(oldest_path));
    assert(claw_attachment_manifest_save(handle) == ESP_OK);

    make_record(&record, "evict-new.png", "n", 1,
                CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, true, true, 9000);
    assert(claw_attachment_manifest_add(handle, &record) == ESP_OK);
    assert(claw_attachment_manifest_count(handle) ==
           CLAW_ATTACHMENT_MANIFEST_MAX_RECORDS);
    assert(!claw_attachment_manifest_find(handle, "/inbox/webim/evict-0.png"));
    assert(claw_attachment_manifest_find(handle, "/inbox/webim/evict-new.png"));
    /* Bounded metadata eviction never removes the attachment file. */
    assert(file_exists(oldest_path));

    assert(claw_attachment_manifest_save(handle) == ESP_OK);
    assert(claw_attachment_manifest_load(handle) == ESP_OK);
    assert(claw_attachment_manifest_count(handle) ==
           CLAW_ATTACHMENT_MANIFEST_MAX_RECORDS);

    claw_attachment_manifest_delete(handle);
    puts("PASS: full manifest evicts oldest accepted metadata but keeps the file");
}

int main(void)
{
    char template[] = "/tmp/claw-attachment-manifest-XXXXXX";
    char *root = mkdtemp(template);
    int64_t now_ms = 100000000;  /* deterministic; API takes time explicitly */

    assert(root != NULL);
    assert(strlen(root) < sizeof(s_root));
    snprintf(s_root, sizeof(s_root), "%s", root);
    snprintf(s_webim, sizeof(s_webim), "%s/inbox/webim", s_root);
    snprintf(s_manifest, sizeof(s_manifest), "%s/attachment_manifest.txt", s_root);
    {
        char inbox[480];
        snprintf(inbox, sizeof(inbox), "%s/inbox", s_root);
        assert(mkdir(inbox, 0775) == 0 || errno == EEXIST);
    }
    assert(mkdir(s_webim, 0775) == 0 || errno == EEXIST);

    test_atomic_save_load();
    test_corrupt_and_partial();
    test_reconcile_and_verify();
    test_same_path_replacement();
    test_unknown_owner_retention(now_ms);
    test_ttl_only_owned_unreferenced(now_ms);
    test_cleanup_limits(now_ms);
    test_record_limit_and_owner_conflict();
    test_capacity_eviction_keeps_file();

    puts("PASS: attachment manifest save/load, quarantine, reconcile, TTL and limits");
    return 0;
}
