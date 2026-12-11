/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* Host regression for the P0 long-term memory JSONL reader and compaction.
 *
 * The complete production storage/text-buffer/utils/extract/paired-helper
 * sources are compiled by run_tests.py, with allocation and libc I/O entry
 * points redirected to host_faults.c.  This file only drives those objects and
 * inspects the resulting files. */
#define _DARWIN_C_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "claw_memory_internal.h"
#include "esp_err.h"
#include "esp_log.h"
#include "host_faults.h"

#define PATH_CAP 512
#define INITIAL_CHANGES 5
#define PRIOR_INDEX "{\"version\":3,\"summaries\":[],\"keyword_index\":{},\"test_generation\":\"GEN0\"}"
#define PRIOR_MARKDOWN "# Long-term Memory\n\nGEN0-MARKDOWN\n"

static unsigned s_failures;
static unsigned s_checks;
static unsigned s_compactions;
static unsigned s_io_cases;
static unsigned s_oom_cases;

#define CHECK(cond)                                                              \
    do {                                                                         \
        ++s_checks;                                                              \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++s_failures;                                                        \
        }                                                                        \
    } while (0)

typedef struct {
    char dir[PATH_CAP];
    char records[PATH_CAP];
    char index[PATH_CAP];
    char markdown[PATH_CAP];
    char digest[PATH_CAP];
} fixture_t;

static char s_base[PATH_CAP];
static fixture_t s_fx;

/* ------------------------------------------------------------------------- */
/* Plain-libc fixture helpers (not redirected)                                */
/* ------------------------------------------------------------------------- */

static esp_err_t run_compact(void)
{
    ++s_compactions;
    return claw_memory_compact_internal(false);
}

static void *xmalloc(size_t size)
{
    void *ptr = malloc(size ? size : 1);

    if (!ptr) {
        fprintf(stderr, "out of memory in test fixture\n");
        exit(2);
    }
    return ptr;
}

static bool path_exists(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0;
}

static void put_bytes(const char *path, const void *data, size_t size)
{
    FILE *file = fopen(path, "wb");

    if (!file) {
        fprintf(stderr, "cannot create %s: %s\n", path, strerror(errno));
        exit(2);
    }
    if (size && fwrite(data, 1, size, file) != size) {
        fprintf(stderr, "cannot write %s\n", path);
        exit(2);
    }
    if (fclose(file) != 0) {
        fprintf(stderr, "cannot close %s\n", path);
        exit(2);
    }
}

static void put_text(const char *path, const char *text)
{
    put_bytes(path, text, strlen(text));
}

static unsigned char *read_all(const char *path, size_t *out_size)
{
    FILE *file = fopen(path, "rb");
    long size;
    unsigned char *buffer;

    if (!file) {
        return NULL;
    }
    if (fseek(file, 0, SEEK_END) != 0 || (size = ftell(file)) < 0 ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    buffer = xmalloc((size_t)size + 1);
    if (size > 0 && fread(buffer, 1, (size_t)size, file) != (size_t)size) {
        free(buffer);
        fclose(file);
        return NULL;
    }
    fclose(file);
    buffer[size] = '\0';
    *out_size = (size_t)size;
    return buffer;
}

static void remove_tree(const char *path)
{
    DIR *dir = opendir(path);
    struct dirent *entry;

    if (!dir) {
        return;
    }
    while ((entry = readdir(dir)) != NULL) {
        char child[PATH_CAP];
        struct stat st;

        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode)) {
            remove_tree(child);
        } else {
            unlink(child);
        }
    }
    closedir(dir);
    rmdir(path);
}

static void path_join(char *dst, size_t size, const char *dir, const char *name)
{
    int written = snprintf(dst, size, "%s/%s", dir, name);

    if (written < 0 || (size_t)written >= size) {
        fprintf(stderr, "path too long: %s/%s\n", dir, name);
        exit(2);
    }
}

/* Point s_memory at a fresh directory and configure the counters. */
static void fixture_bind(const char *name)
{
    if (mkdir(s_base, 0775) != 0 && errno != EEXIST) {
        fprintf(stderr, "cannot create base %s\n", s_base);
        exit(2);
    }
    path_join(s_fx.dir, sizeof(s_fx.dir), s_base, name);
    if (path_exists(s_fx.dir)) {
        remove_tree(s_fx.dir);
    }
    if (mkdir(s_fx.dir, 0775) != 0) {
        fprintf(stderr, "cannot create fixture %s\n", s_fx.dir);
        exit(2);
    }
    path_join(s_fx.records, sizeof(s_fx.records), s_fx.dir, CLAW_MEMORY_RECORDS_FILE);
    path_join(s_fx.index, sizeof(s_fx.index), s_fx.dir, CLAW_MEMORY_INDEX_FILE);
    path_join(s_fx.markdown, sizeof(s_fx.markdown), s_fx.dir, CLAW_MEMORY_MARKDOWN_FILE);
    path_join(s_fx.digest, sizeof(s_fx.digest), s_fx.dir, CLAW_MEMORY_DIGEST_FILE);

    memset(&s_memory, 0, sizeof(s_memory));
    snprintf(s_memory.session_root_dir, sizeof(s_memory.session_root_dir), "%s", s_fx.dir);
    snprintf(s_memory.memory_root_dir, sizeof(s_memory.memory_root_dir), "%s", s_fx.dir);
    snprintf(s_memory.records_path, sizeof(s_memory.records_path), "%s", s_fx.records);
    snprintf(s_memory.index_path, sizeof(s_memory.index_path), "%s", s_fx.index);
    snprintf(s_memory.markdown_path, sizeof(s_memory.markdown_path), "%s", s_fx.markdown);
    snprintf(s_memory.digest_path, sizeof(s_memory.digest_path), "%s", s_fx.digest);
    s_memory.write_changes_since_compact = INITIAL_CHANGES;
    s_memory.auto_compaction = true;
}

static const char *const s_record_m1 =
    "{\"id\":\"m1\",\"source\":\"user\",\"content\":\"Loves green tea\","
    "\"tags\":\"preference\",\"keywords\":\"tea\",\"created_at\":100,"
    "\"updated_at\":200,\"access_count\":2,\"deleted\":false,"
    "\"summary_ids\":[]}\n";
static const char *const s_record_m2 =
    "{\"id\":\"m2\",\"source\":\"agent\",\"content\":\"loves green tea!\","
    "\"tags\":\"preference;drink\",\"keywords\":\"matcha\",\"created_at\":90,"
    "\"updated_at\":100,\"access_count\":7,\"deleted\":false,"
    "\"summary_ids\":[]}\n";
static const char *const s_record_m3 =
    "{\"id\":\"m3\",\"source\":\"user\",\"content\":\"Follows espresso brewing\","
    "\"tags\":\"preference;hobby\",\"keywords\":\"coffee\",\"created_at\":110,"
    "\"updated_at\":300,\"access_count\":1,\"deleted\":false,"
    "\"summary_ids\":[]}\n";

static void fixture_main(const char *name)
{
    fixture_bind(name);
    put_text(s_fx.index, PRIOR_INDEX);
    put_text(s_fx.markdown, PRIOR_MARKDOWN);
    put_text(s_fx.records, s_record_m1);
    {
        FILE *file = fopen(s_fx.records, "ab");
        if (!file) {
            exit(2);
        }
        fputs(s_record_m2, file);
        fputs(s_record_m3, file);
        fclose(file);
    }
}

/* ------------------------------------------------------------------------- */
/* Production read helpers                                                    */
/* ------------------------------------------------------------------------- */

static esp_err_t load_items(claw_memory_item_list_t *list)
{
    memset(list, 0, sizeof(*list));
    return claw_memory_load_current_items(list);
}

static const claw_memory_item_t *find_item(const claw_memory_item_list_t *list,
                                           const char *id)
{
    int index = claw_memory_find_item_index(list, id);

    return index >= 0 ? &list->items[index] : NULL;
}

static unsigned count_lines(const unsigned char *text, size_t size)
{
    unsigned lines = 0;
    size_t i;

    for (i = 0; i < size; ++i) {
        if (text[i] == '\n') {
            ++lines;
        }
    }
    return lines;
}

static unsigned count_occurrences(const unsigned char *text, size_t size, const char *needle)
{
    unsigned count = 0;
    size_t needle_len = strlen(needle);
    size_t i;

    if (needle_len == 0 || size < needle_len) {
        return 0;
    }
    for (i = 0; i + needle_len <= size; ++i) {
        if (memcmp(text + i, needle, needle_len) == 0) {
            ++count;
        }
    }
    return count;
}

static bool file_contains(const char *path, const char *needle)
{
    size_t size = 0;
    unsigned char *data = read_all(path, &size);
    bool found;

    if (!data) {
        return false;
    }
    found = memmem(data, size, needle, strlen(needle)) != NULL;
    free(data);
    return found;
}

/* ------------------------------------------------------------------------- */
/* Invariant checks                                                           */
/* ------------------------------------------------------------------------- */

static void check_pair_state(const char *old_index, const char *old_markdown)
{
    size_t index_size = 0, markdown_size = 0;
    unsigned char *index_data = read_all(s_fx.index, &index_size);
    unsigned char *markdown_data = read_all(s_fx.markdown, &markdown_size);
    bool index_changed = !index_data || index_size != strlen(old_index) ||
                         memcmp(index_data, old_index, index_size) != 0;
    bool markdown_changed = !markdown_data || markdown_size != strlen(old_markdown) ||
                            memcmp(markdown_data, old_markdown, markdown_size) != 0;
    free(index_data);
    free(markdown_data);

    /* A failed compaction may leave the complete new pair or the complete
     * prior pair, but never a mixed pair. */
    CHECK(index_changed == markdown_changed);
}

static void check_failed_compaction(const unsigned char *snapshot,
                                    size_t snapshot_size,
                                    const char *old_index,
                                    const char *old_markdown)
{
    size_t size = 0;
    unsigned char *data = read_all(s_fx.records, &size);

    CHECK(data != NULL);
    if (data) {
        CHECK(size == snapshot_size);
        CHECK(size == snapshot_size && memcmp(data, snapshot, size) == 0);
        free(data);
    }
    CHECK(s_memory.write_changes_since_compact == INITIAL_CHANGES);
    check_pair_state(old_index, old_markdown);
}

static void check_success_files(unsigned expected_count)
{
    claw_memory_item_list_t list;
    unsigned char *records;
    unsigned char *index_text;
    size_t records_size = 0;
    size_t index_size = 0;
    cJSON *index_json;

    CHECK(s_memory.write_changes_since_compact == 0);
    CHECK(path_exists(s_fx.markdown));
    CHECK(file_contains(s_fx.markdown, "# Long-term Memory"));
    CHECK(path_exists(s_fx.records));

    records = read_all(s_fx.records, &records_size);
    CHECK(records != NULL);
    if (records) {
        CHECK(records_size > 0 && records[records_size - 1] == '\n');
        CHECK(count_lines(records, records_size) == expected_count);
        CHECK(count_occurrences(records, records_size, "\"id\":\"m1\"") == 1);
        CHECK(count_occurrences(records, records_size, "\"id\":\"m2\"") == 0);
        CHECK(count_occurrences(records, records_size, "\"id\":\"m3\"") == 1);
        free(records);
    }

    CHECK(load_items(&list) == ESP_OK);
    CHECK(list.count == expected_count);
    claw_memory_item_list_free(&list);

    index_text = read_all(s_fx.index, &index_size);
    CHECK(index_text != NULL);
    if (index_text) {
        index_json = cJSON_Parse((const char *)index_text);
        CHECK(index_json != NULL);
        if (index_json) {
            cJSON *summaries = cJSON_GetObjectItem(index_json, "summaries");
            cJSON *keyword_index = cJSON_GetObjectItem(index_json, "keyword_index");

            CHECK(cJSON_IsArray(summaries));
            CHECK(cJSON_GetArraySize(summaries) == 2);
            CHECK(cJSON_IsObject(keyword_index));
            CHECK(cJSON_GetObjectItem(keyword_index, "tea") != NULL);
            CHECK(cJSON_GetObjectItem(keyword_index, "coffee") != NULL);
            cJSON_Delete(index_json);
        }
        free(index_text);
    }
}

/* ------------------------------------------------------------------------- */
/* 1. JSONL reader                                                            */
/* ------------------------------------------------------------------------- */

static void write_binary(const char *path, const void *data, size_t size)
{
    put_bytes(path, data, size);
}

static void test_reader(void)
{
    claw_memory_item_list_t list;

    puts("[reader] missing file yields an empty list");
    fixture_bind("reader-missing");
    CHECK(load_items(&list) == ESP_OK);
    CHECK(list.count == 0);
    claw_memory_item_list_free(&list);

    puts("[reader] multiple records load in order");
    fixture_bind("reader-multiple");
    put_text(s_fx.records, s_record_m1);
    {
        FILE *file = fopen(s_fx.records, "ab");
        fputs(s_record_m2, file);
        fputs(s_record_m3, file);
        fclose(file);
    }
    CHECK(load_items(&list) == ESP_OK);
    CHECK(list.count == 3);
    CHECK(list.items[0].id[0] && strcmp(list.items[0].id, "m1") == 0);
    CHECK(strcmp(list.items[1].id, "m2") == 0);
    CHECK(strcmp(list.items[2].id, "m3") == 0);
    CHECK(list.items[1].access_count == 7);
    CHECK(list.items[1].created_at == 90 && list.items[1].updated_at == 100);
    CHECK(strcmp(list.items[2].content, "Follows espresso brewing") == 0);
    claw_memory_item_list_free(&list);

    puts("[reader] duplicate id keeps the last record");
    fixture_bind("reader-duplicate");
    put_text(s_fx.records,
             "{\"id\":\"dup\",\"content\":\"first\",\"access_count\":1}\n"
             "{\"id\":\"other\",\"content\":\"middle\"}\n"
             "{\"id\":\"dup\",\"content\":\"last\",\"access_count\":9,"
             "\"summary_ids\":[2]}\n");
    CHECK(load_items(&list) == ESP_OK);
    CHECK(list.count == 2);
    CHECK(strcmp(find_item(&list, "dup")->content, "last") == 0);
    CHECK(find_item(&list, "dup")->access_count == 9);
    CHECK(find_item(&list, "dup")->summary_id_count == 1);
    CHECK(find_item(&list, "dup")->summary_ids[0] == 2);
    claw_memory_item_list_free(&list);

    puts("[reader] >1024-byte Unicode/quotes/backslash/control record loads exactly");
    fixture_bind("reader-long");
    {
        char line[4096];
        size_t offset = 0;
        char content[1024];
        size_t content_len = 0;
        size_t i;
        int written;

        offset += (size_t)snprintf(line + offset, sizeof(line) - offset,
                                   "{\"id\":\"long\",\"content\":\"");
        for (i = 0; i < 200; ++i) {
            offset += (size_t)snprintf(line + offset, sizeof(line) - offset, "\\u0001");
            content[content_len++] = '\x01';
        }
        /* quotes, backslash and multi-byte UTF-8 stay literal in the file. */
        written = snprintf(line + offset, sizeof(line) - offset,
                           "quote:\\\" backslash:\\\\ cafe:\xC3\xA9");
        offset += (size_t)written;
        memcpy(content + content_len, "quote:\" backslash:\\ cafe:\xC3\xA9",
               strlen("quote:\" backslash:\\ cafe:\xC3\xA9"));
        content_len += strlen("quote:\" backslash:\\ cafe:\xC3\xA9");
        offset += (size_t)snprintf(line + offset, sizeof(line) - offset,
                                   "\",\"tags\":\"");
        for (i = 0; i < 20; ++i) {
            offset += (size_t)snprintf(line + offset, sizeof(line) - offset, "\\u0002");
        }
        offset += (size_t)snprintf(line + offset, sizeof(line) - offset,
                                   "\",\"access_count\":4}\n");
        CHECK(offset > 1024);
        CHECK(offset < CLAW_MEMORY_RECORD_LINE_MAX);
        CHECK(content_len < sizeof(((claw_memory_item_t *)0)->content));
        write_binary(s_fx.records, line, offset);
        CHECK(load_items(&list) == ESP_OK);
        CHECK(list.count == 1);
        CHECK(list.items[0].content[0] == '\x01');
        CHECK(strlen(list.items[0].content) == content_len);
        CHECK(memcmp(list.items[0].content, content, content_len) == 0);
        CHECK(list.items[0].tags[0] == '\x02');
        CHECK(strlen(list.items[0].tags) == 20);
        CHECK(list.items[0].access_count == 4);
        claw_memory_item_list_free(&list);
    }

    puts("[reader] corrupt JSON fails closed with an empty list");
    fixture_bind("reader-corrupt");
    put_text(s_fx.records, s_record_m1);
    {
        FILE *file = fopen(s_fx.records, "ab");
        fputs("{\"id\":\"broken\",\"content\":\n", file);
        fclose(file);
    }
    CHECK(load_items(&list) != ESP_OK);
    CHECK(list.count == 0 && list.items == NULL);
    claw_memory_item_list_free(&list);

    puts("[reader] blank line fails closed");
    fixture_bind("reader-blank");
    put_text(s_fx.records, "{\"id\":\"a\"}\n\n{\"id\":\"b\"}\n");
    CHECK(load_items(&list) == ESP_ERR_INVALID_STATE);
    CHECK(list.count == 0 && list.items == NULL);
    claw_memory_item_list_free(&list);

    puts("[reader] partial final line fails closed");
    fixture_bind("reader-partial");
    put_text(s_fx.records, "{\"id\":\"a\"}\n{\"id\":\"b\"}");
    CHECK(load_items(&list) == ESP_ERR_INVALID_STATE);
    CHECK(list.count == 0 && list.items == NULL);
    claw_memory_item_list_free(&list);

    puts("[reader] embedded NUL fails closed");
    fixture_bind("reader-nul");
    {
        static const unsigned char nul_record[] =
            "{\"id\":\"a\"}\n{\"id\":\"b\",\"content\":\"x\0y\"}\n";
        write_binary(s_fx.records, nul_record, sizeof(nul_record) - 1);
    }
    CHECK(load_items(&list) == ESP_ERR_INVALID_STATE);
    CHECK(list.count == 0 && list.items == NULL);
    claw_memory_item_list_free(&list);

    puts("[reader] over-long line is rejected without truncation");
    fixture_bind("reader-toolong");
    {
        size_t size = CLAW_MEMORY_RECORD_LINE_MAX + 64;
        unsigned char *line = xmalloc(size + 1);

        static const char prefix[] = "{\"id\":\"a\",\"content\":\"";
        size_t prefix_len = strlen(prefix);

        memset(line, 'x', size);
        memcpy(line, prefix, prefix_len);
        line[size] = '\0';
        memcpy(line + size - 3, "\"}\n", 3);
        write_binary(s_fx.records, line, size);
        free(line);
    }
    {
        esp_err_t long_err = load_items(&list);
        if (long_err == ESP_OK) {
            fprintf(stderr, "overlong line was accepted\n");
        }
        CHECK(long_err != ESP_OK);
    }
    CHECK(list.count == 0 && list.items == NULL);
    claw_memory_item_list_free(&list);

    puts("[reader] read error fails closed");
    fixture_bind("reader-error");
    put_text(s_fx.records, s_record_m1);
    host_io_clear();
    host_io_fail(HOST_IO_FREAD, 1, s_fx.records, EIO);
    CHECK(load_items(&list) != ESP_OK);
    host_io_clear();
    CHECK(list.count == 0 && list.items == NULL);
    claw_memory_item_list_free(&list);
}

/* ------------------------------------------------------------------------- */
/* 2. Compaction success                                                      */
/* ------------------------------------------------------------------------- */

static void test_compaction_success(void)
{
    claw_memory_item_list_t list;

    puts("[compact] deduplicates, serializes once, publishes pair, clears counters");
    fixture_main("compact-success");
    host_alloc_clear();
    host_io_clear();
    CHECK(run_compact() == ESP_OK);
    CHECK(host_alloc_live() == 0);
    check_success_files(2);

    CHECK(load_items(&list) == ESP_OK);
    CHECK(list.count == 2);
    {
        const claw_memory_item_t *m1 = find_item(&list, "m1");
        const claw_memory_item_t *m3 = find_item(&list, "m3");

        CHECK(m1 != NULL && m3 != NULL);
        if (m1) {
            CHECK(strcmp(m1->content, "Loves green tea") == 0);
            CHECK(m1->access_count == 7); /* merged from the duplicate */
            CHECK(strcmp(m1->tags, "preference") == 0);
            CHECK(strcmp(m1->source, "user") == 0);
        }
        if (m3) {
            CHECK(m3->access_count == 1);
            CHECK(strcmp(m3->source, "user") == 0);
        }
    }
    claw_memory_item_list_free(&list);

    /* No transaction directories survive a successful compaction. */
    {
        char txn[PATH_CAP];
        snprintf(txn, sizeof(txn), "%s.claw-pair", s_fx.index);
        CHECK(!path_exists(txn));
        snprintf(txn, sizeof(txn), "%s.claw-txn", s_fx.records);
        CHECK(!path_exists(txn));
    }
}

/* ------------------------------------------------------------------------- */
/* 3. OOM sweep                                                               */
/* ------------------------------------------------------------------------- */

static void test_oom_sweep(void)
{
    unsigned bound;
    unsigned n;

    puts("[oom] baseline allocation count for one compaction");
    fixture_main("oom-baseline");
    host_alloc_clear();
    CHECK(run_compact() == ESP_OK);
    bound = (unsigned)host_alloc_attempts();
    CHECK(bound > 0);
    CHECK(host_alloc_live() == 0);
    printf("[oom] allocation points: %u\n", bound);

    for (n = 0; n <= bound; ++n) {
        char name[64];
        unsigned char *snapshot;
        size_t snapshot_size = 0;
        esp_err_t err;

        ++s_oom_cases;
        snprintf(name, sizeof(name), "oom-%04u", n);
        fixture_main(name);
        snapshot = read_all(s_fx.records, &snapshot_size);
        if (!snapshot) {
            CHECK(false);
            continue;
        }
        host_alloc_clear();
        host_io_clear();
        host_alloc_fail_after((int)n);
        err = run_compact();
        host_alloc_clear();
        host_io_clear();
        CHECK(host_alloc_live() == 0);
        if (err == ESP_OK) {
            check_success_files(2);
            CHECK(s_memory.write_changes_since_compact == 0);
        } else {
            check_failed_compaction(snapshot, snapshot_size,
                                    PRIOR_INDEX, PRIOR_MARKDOWN);
        }
        free(snapshot);
    }
}

/* ------------------------------------------------------------------------- */
/* 4. I/O fault sweep                                                         */
/* ------------------------------------------------------------------------- */

typedef struct {
    int op;
    const char *needle;
} io_target_t;

static void io_case(const char *label, int op, int nth, const char *needle,
                    int error_number)
{
    unsigned char *snapshot;
    size_t snapshot_size = 0;
    esp_err_t err;

    ++s_io_cases;
    fixture_main(label);
    snapshot = read_all(s_fx.records, &snapshot_size);
    if (!snapshot) {
        CHECK(false);
        return;
    }
    host_alloc_clear();
    host_io_clear();
    host_io_fail(op, nth, needle, error_number);
    err = run_compact();
    host_io_clear();
    host_alloc_clear();
    CHECK(host_alloc_live() == 0);
    if (err == ESP_OK) {
        check_success_files(2);
    } else {
        check_failed_compaction(snapshot, snapshot_size,
                                PRIOR_INDEX, PRIOR_MARKDOWN);
    }
    free(snapshot);
}

static void test_io_sweep(void)
{
    static const int ops[] = {
        HOST_IO_OPEN, HOST_IO_MKDIR, HOST_IO_WRITE, HOST_IO_FWRITE,
        HOST_IO_FDOPEN, HOST_IO_FFLUSH, HOST_IO_FSYNC, HOST_IO_FCLOSE,
        HOST_IO_CLOSE, HOST_IO_RENAME,
    };
    static const int errors[] = {EIO, ENOSPC};
    static const io_target_t targets[] = {
        {HOST_IO_OPEN, "memory_index.json"},
        {HOST_IO_OPEN, "new.0"},
        {HOST_IO_MKDIR, "memory_index.json"},
        {HOST_IO_MKDIR, "memory_records.jsonl"},
        {HOST_IO_WRITE, "journal"},
        {HOST_IO_WRITE, "memory_records.jsonl"},
        {HOST_IO_FWRITE, "new.0"},
        {HOST_IO_FWRITE, "new.1"},
        {HOST_IO_FWRITE, "memory_records.jsonl"},
        {HOST_IO_FDOPEN, "new.0"},
        {HOST_IO_FDOPEN, "new.1"},
        {HOST_IO_FFLUSH, "new.0"},
        {HOST_IO_FFLUSH, "new.1"},
        {HOST_IO_FSYNC, "journal"},
        {HOST_IO_FSYNC, "new.0"},
        {HOST_IO_FCLOSE, "new.0"},
        {HOST_IO_FCLOSE, "new.1"},
        {HOST_IO_CLOSE, "journal"},
        {HOST_IO_RENAME, "new.0"},
        {HOST_IO_RENAME, "new.1"},
        {HOST_IO_RENAME, "memory_records.jsonl"},
        {HOST_IO_RENAME, "memory_index.json"},
        {HOST_IO_FOPEN, "memory_records.jsonl"},
        {HOST_IO_FREAD, "memory_records.jsonl"},
    };
    unsigned counts[HOST_IO_COUNT] = {0};
    size_t i;
    int op;
    unsigned calls;

    puts("[io] baseline call counts");
    fixture_main("io-baseline");
    host_io_clear();
    CHECK(run_compact() == ESP_OK);
    for (op = 0; op < HOST_IO_COUNT; ++op) {
        counts[op] = host_io_calls(op);
    }
    for (i = 0; i < sizeof(ops) / sizeof(ops[0]); ++i) {
        printf("[io] %s calls=%u\n", "entry", counts[ops[i]]);
    }

    puts("[io] one failure at every call of every publication entry point");
    for (i = 0; i < sizeof(ops) / sizeof(ops[0]); ++i) {
        op = ops[i];
        calls = counts[op] ? counts[op] : 2;
        for (unsigned nth = 1; nth <= calls; ++nth) {
            char label[96];

            snprintf(label, sizeof(label), "io-%d-%u", op, nth);
            io_case(label, op, (int)nth, NULL, EIO);
        }
    }

    puts("[io] targeted publication-stage failures");
    for (i = 0; i < sizeof(targets) / sizeof(targets[0]); ++i) {
        char label[128];
        unsigned nth;
        unsigned limit = counts[targets[i].op] ? counts[targets[i].op] : 1;

        for (nth = 1; nth <= limit; ++nth) {
            size_t e;

            for (e = 0; e < sizeof(errors) / sizeof(errors[0]); ++e) {
                snprintf(label, sizeof(label), "io-target-%d-%u-%d",
                         targets[i].op, nth, errors[e]);
                io_case(label, targets[i].op, (int)nth, targets[i].needle,
                        errors[e]);
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* 5. Retry after failure                                                     */
/* ------------------------------------------------------------------------- */

static void test_retry_after_failure(void)
{
    unsigned char *snapshot;
    size_t snapshot_size = 0;
    claw_memory_item_list_t list;

    puts("[retry] I/O failure then retry succeeds");
    fixture_main("retry-io");
    snapshot = read_all(s_fx.records, &snapshot_size);
    CHECK(snapshot != NULL);
    host_alloc_clear();
    host_io_clear();
    host_io_fail(HOST_IO_FOPEN, 1, s_fx.records, EIO);
    CHECK(run_compact() != ESP_OK);
    host_io_clear();
    CHECK(snapshot && s_memory.write_changes_since_compact == INITIAL_CHANGES);
    if (snapshot) {
        size_t size = 0;
        unsigned char *now = read_all(s_fx.records, &size);
        CHECK(now != NULL && size == snapshot_size &&
              memcmp(now, snapshot, size) == 0);
        free(now);
    }
    CHECK(run_compact() == ESP_OK);
    check_success_files(2);
    free(snapshot);

    puts("[retry] OOM failure then retry succeeds");
    fixture_main("retry-oom");
    host_alloc_clear();
    host_alloc_fail_after(4);
    CHECK(run_compact() != ESP_OK);
    host_alloc_clear();
    CHECK(host_alloc_live() == 0);
    CHECK(s_memory.write_changes_since_compact == INITIAL_CHANGES);
    CHECK(run_compact() == ESP_OK);
    check_success_files(2);
    CHECK(load_items(&list) == ESP_OK);
    CHECK(list.count == 2);
    claw_memory_item_list_free(&list);

    puts("[retry] recoverable publication failure then retry succeeds");
    fixture_main("retry-publish");
    snapshot = read_all(s_fx.records, &snapshot_size);
    CHECK(snapshot != NULL);
    host_alloc_clear();
    host_io_clear();
    host_io_fail(HOST_IO_FWRITE, 1, "new.0", ENOSPC);
    CHECK(run_compact() != ESP_OK);
    host_io_clear();
    CHECK(s_memory.write_changes_since_compact == INITIAL_CHANGES);
    CHECK(run_compact() == ESP_OK);
    check_success_files(2);
    free(snapshot);
}

/* ------------------------------------------------------------------------- */
/* 6. Full filesystem / short writes                                          */
/* ------------------------------------------------------------------------- */

static void test_full_fs(void)
{
    unsigned char *snapshot;
    size_t snapshot_size = 0;

    puts("[full-fs] bounded write budget fails cleanly");
    fixture_main("fullfs-write");
    snapshot = read_all(s_fx.records, &snapshot_size);
    CHECK(snapshot != NULL);
    host_alloc_clear();
    host_io_clear();
    host_io_short_write(HOST_IO_WRITE, 1, "journal", 16);
    CHECK(run_compact() != ESP_OK);
    host_io_clear();
    check_failed_compaction(snapshot, snapshot_size,
                            PRIOR_INDEX, PRIOR_MARKDOWN);
    free(snapshot);

    puts("[full-fs] short stage write fails cleanly");
    fixture_main("fullfs-fwrite");
    snapshot = read_all(s_fx.records, &snapshot_size);
    CHECK(snapshot != NULL);
    host_io_clear();
    host_io_short_write(HOST_IO_FWRITE, 1, "new.0", 5);
    CHECK(run_compact() != ESP_OK);
    host_io_clear();
    check_failed_compaction(snapshot, snapshot_size,
                            PRIOR_INDEX, PRIOR_MARKDOWN);
    free(snapshot);

    puts("[full-fs] generous budget still publishes");
    fixture_main("fullfs-ok");
    host_alloc_clear();
    host_io_clear();
    host_io_short_write(HOST_IO_WRITE, 1, "journal", 1u << 20);
    CHECK(run_compact() == ESP_OK);
    host_io_clear();
    check_success_files(2);
}

/* ------------------------------------------------------------------------- */

int main(void)
{
    char base_template[] = "/tmp/claw-memory-compaction-test-XXXXXX";

    if (!mkdtemp(base_template)) {
        fprintf(stderr, "mkdtemp failed\n");
        return 2;
    }
    snprintf(s_base, sizeof(s_base), "%s", base_template);

    test_reader();
    test_compaction_success();
    test_oom_sweep();
    test_io_sweep();
    test_retry_after_failure();
    test_full_fs();

    remove_tree(s_base);
    printf("SUMMARY: checks=%u compactions=%u oom_cases=%u io_cases=%u\n",
           s_checks, s_compactions, s_oom_cases, s_io_cases);
    if (s_failures) {
        fprintf(stderr, "FAILED: %u check(s)\n", s_failures);
        return 1;
    }
    puts("PASS: memory compaction host regression");
    return 0;
}
