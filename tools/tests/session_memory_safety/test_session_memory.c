/* Host-only fault injection around actual production session functions. */
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "cJSON.h"
#include "esp_err.h"

typedef struct { int unused; } claw_core_request_t;

#include "production_types.inc"

static struct {
    bool initialized;
    bool history_lock;
    uint32_t context_target_tokens;
    char session_root_dir[192];
    size_t max_message_chars;
    claw_memory_backend_format_t backend_format;
} s_memory;
static const char *TAG = "session_host";
#define ESP_LOGE(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag))
#define portMAX_DELAY 0
#define xSemaphoreTakeRecursive(lock, timeout) ((void)(lock), (void)(timeout))
#define xSemaphoreGiveRecursive(lock) ((void)(lock))

static size_t alloc_attempts, fail_alloc_at, live_allocations, largest_allocation;
static void *fault_malloc(size_t size)
{
    alloc_attempts++;
    if (fail_alloc_at && alloc_attempts == fail_alloc_at) return NULL;
    void *result = malloc(size);
    if (result) live_allocations++;
    if (size > largest_allocation) largest_allocation = size;
    return result;
}
static void *fault_calloc(size_t count, size_t size)
{
    assert(!size || count <= SIZE_MAX / size);
    void *result = fault_malloc(count * size);
    if (result) memset(result, 0, count * size);
    return result;
}
static void fault_free(void *pointer)
{
    if (pointer) {
        assert(live_allocations > 0);
        live_allocations--;
        free(pointer);
    }
}

enum io_kind { IO_NONE, IO_STAT, IO_FSTAT, IO_FOPEN, IO_OPEN, IO_FDOPEN,
               IO_FREAD, IO_FSEEK, IO_FTELL, IO_FCLOSE, IO_FWRITE, IO_FPUTC,
               IO_FFLUSH, IO_FSYNC, IO_FTRUNCATE, IO_UNLINK, IO_RENAME,
               IO_COUNT };
static size_t io_calls[IO_COUNT], before_first_write[IO_COUNT];
static enum io_kind fail_io_kind;
static size_t fail_io_at;
static bool first_write_seen, race_create_index;
static int stat_error = EIO;
static bool io_fail(enum io_kind kind)
{
    io_calls[kind]++;
    if (kind == fail_io_kind && io_calls[kind] == fail_io_at) {
        errno = kind == IO_STAT ? stat_error : EIO;
        return true;
    }
    return false;
}
static int fault_stat(const char *path, struct stat *info)
{
    return io_fail(IO_STAT) ? -1 : stat(path, info);
}
static int fault_fstat(int fd, struct stat *info)
{
    return io_fail(IO_FSTAT) ? -1 : fstat(fd, info);
}
static FILE *fault_fopen(const char *path, const char *mode)
{
    return io_fail(IO_FOPEN) ? NULL : fopen(path, mode);
}
static int fault_open(const char *path, int flags, ...)
{
    va_list ap;
    va_start(ap, flags);
    int mode = va_arg(ap, int);
    va_end(ap);
    if (io_fail(IO_OPEN)) return -1;
    if (race_create_index && io_calls[IO_OPEN] == 2) {
        FILE *file = fopen(path, "wb");
        assert(file);
        assert(fwrite("external-index", 1, 14, file) == 14);
        assert(fclose(file) == 0);
    }
    return open(path, flags, mode);
}
static FILE *fault_fdopen(int fd, const char *mode)
{
    return io_fail(IO_FDOPEN) ? NULL : fdopen(fd, mode);
}
static size_t fault_fread(void *data, size_t size, size_t count, FILE *file)
{
    return io_fail(IO_FREAD) ? 0 : fread(data, size, count, file);
}
static int fault_fseek(FILE *file, long offset, int whence)
{
    return io_fail(IO_FSEEK) ? -1 : fseek(file, offset, whence);
}
static long fault_ftell(FILE *file)
{
    return io_fail(IO_FTELL) ? -1L : ftell(file);
}
static int fault_fclose(FILE *file)
{
    bool fail = io_fail(IO_FCLOSE);
    int result = fclose(file);
    return fail ? EOF : result;
}
static size_t fault_fwrite(const void *data, size_t size, size_t count, FILE *file)
{
    if (!first_write_seen) {
        memcpy(before_first_write, io_calls, sizeof(io_calls));
        first_write_seen = true;
    }
    return io_fail(IO_FWRITE) ? 0 : fwrite(data, size, count, file);
}
static int fault_fputc(int character, FILE *file)
{
    return io_fail(IO_FPUTC) ? EOF : fputc(character, file);
}
static int fault_fflush(FILE *file)
{
    return io_fail(IO_FFLUSH) ? EOF : fflush(file);
}
static int fault_fsync(int fd)
{
    return io_fail(IO_FSYNC) ? -1 : fsync(fd);
}
static int fault_ftruncate(int fd, off_t length)
{
    return io_fail(IO_FTRUNCATE) ? -1 : ftruncate(fd, length);
}
static int fault_unlink(const char *path)
{
    return io_fail(IO_UNLINK) ? -1 : unlink(path);
}
static int fault_rename(const char *old_path, const char *new_path)
{
    return io_fail(IO_RENAME) ? -1 : rename(old_path, new_path);
}

/* Platform/metadata boundaries only. Storage parsing, validation, creation,
 * append, physical compaction and context assembly below are production code. */
static esp_err_t ensure_parent_dir(const char *path) { (void)path; return ESP_OK; }
static esp_err_t session_history_mark_blocked(const char *path) { (void)path; return ESP_OK; }
static void session_history_publish_size_warning(const claw_core_request_t *request,
                                                 const char *session_id)
{ (void)request; (void)session_id; }
static size_t compact_skip;
static const char *compact_summary = "";
static esp_err_t claw_memory_get_compaction(const char *session_id, size_t *skip,
                                            char *summary, size_t size)
{
    (void)session_id;
    *skip = compact_skip;
    snprintf(summary, size, "%s", compact_summary);
    return ESP_OK;
}

#define malloc fault_malloc
#define calloc fault_calloc
#define free fault_free
#define stat(path, info) fault_stat(path, info)
#define fstat fault_fstat
#define fopen fault_fopen
#define open fault_open
#define fdopen fault_fdopen
#define fread fault_fread
#define fseek fault_fseek
#define ftell fault_ftell
#define fclose fault_fclose
#define fwrite fault_fwrite
#define fputc fault_fputc
#define fflush fault_fflush
#define fsync fault_fsync
#define ftruncate fault_ftruncate
#define unlink fault_unlink
#define rename fault_rename
#include "production_functions.inc"
#undef malloc
#undef calloc
#undef free
#undef stat
#undef fstat
#undef fopen
#undef open
#undef fdopen
#undef fread
#undef fseek
#undef ftell
#undef fclose
#undef fwrite
#undef fputc
#undef fflush
#undef fsync
#undef ftruncate
#undef unlink
#undef rename

static char data_path[512], index_path[520];
static char journal_path[560], journal_tmp_path[580];
static size_t assertions;

static const char s_tool_assistant[] =
    "{\"role\":\"assistant\",\"content\":null,\"tool_calls\":[{\"id\":\"call-1\","
    "\"type\":\"function\",\"function\":{\"name\":\"led\",\"arguments\":\"{}\"}}]}";
static const char s_tool_results[] =
    "[{\"role\":\"tool\",\"tool_call_id\":\"call-1\",\"content\":\"output-1\"}]";
static const char s_two_call_assistant[] =
    "{\"role\":\"assistant\",\"content\":null,\"tool_calls\":["
    "{\"id\":\"call-a\",\"type\":\"function\",\"function\":{\"name\":\"a\",\"arguments\":\"{}\"}},"
    "{\"id\":\"call-b\",\"type\":\"function\",\"function\":{\"name\":\"b\",\"arguments\":\"{}\"}}]}";
static const char s_two_call_partial_results[] =
    "[{\"role\":\"tool\",\"tool_call_id\":\"call-a\",\"content\":\"partial-a\"}]";
static const char s_two_call_full_results[] =
    "[{\"role\":\"tool\",\"tool_call_id\":\"call-a\",\"content\":\"ok-a\"},"
    "{\"role\":\"tool\",\"tool_call_id\":\"call-b\",\"content\":\"ok-b\"}]";
static const char s_orphan_result[] =
    "[{\"role\":\"tool\",\"tool_call_id\":\"call-z\",\"content\":\"orphan\"}]";
static const char s_text_user[] =
    "{\"role\":\"user\",\"content\":\"batched user one\"}";
static const char s_text_final[] =
    "{\"role\":\"assistant\",\"content\":\"batched final one\"}";

static void journal_paths_init(void)
{
    snprintf(journal_path, sizeof(journal_path), "%s.round", data_path);
    snprintf(journal_tmp_path, sizeof(journal_tmp_path), "%s.round.tmp", data_path);
}

static size_t index_entry_count(void);
static void assert_pair_valid(const claw_memory_session_pair_t *pair);
static void reset_faults(void)
{
    assert(live_allocations == 0);
    alloc_attempts = fail_alloc_at = largest_allocation = 0;
    memset(io_calls, 0, sizeof(io_calls));
    memset(before_first_write, 0, sizeof(before_first_write));
    fail_io_kind = IO_NONE;
    fail_io_at = 0;
    first_write_seen = race_create_index = false;
    stat_error = EIO;
}

typedef struct { unsigned char *bytes; size_t length; bool exists; } snapshot_t;
static snapshot_t snapshot(const char *path)
{
    snapshot_t result = {0};
    FILE *file = fopen(path, "rb");
    if (!file) { assert(errno == ENOENT); return result; }
    result.exists = true;
    assert(fseek(file, 0, SEEK_END) == 0);
    long length = ftell(file);
    assert(length >= 0);
    result.length = (size_t)length;
    result.bytes = malloc(result.length ? result.length : 1);
    assert(result.bytes);
    rewind(file);
    assert(fread(result.bytes, 1, result.length, file) == result.length);
    assert(fclose(file) == 0);
    return result;
}
static void unchanged(const char *path, const snapshot_t *before)
{
    snapshot_t after = snapshot(path);
    assert(after.exists == before->exists);
    assert(after.length == before->length);
    if (after.length) assert(memcmp(after.bytes, before->bytes, after.length) == 0);
    free(after.bytes);
    assertions++;
}
static void fixture_clear(void)
{
    bool deleted = false;
    assert(claw_memory_session_gen_delete_artifacts(data_path, &deleted) == ESP_OK);
    assert(unlink(data_path) == 0 || errno == ENOENT);
    assert(unlink(index_path) == 0 || errno == ENOENT);
}
static void fixture_record(FILE *data, FILE *index, uint8_t type,
                            const char *role, const char *content, size_t padding)
{
    long start = ftell(data);
    assert(start >= 0);
    assert(fprintf(data, "{\"role\":\"%s\",\"content\":\"%s", role, content) > 0);
    for (size_t i = 0; i < padding; i++) assert(fputc('x', data) != EOF);
    assert(fputs("\"}\n", data) >= 0);
    long end = ftell(data);
    claw_memory_session_index_entry_t entry = {
        .offset = (uint32_t)start, .length = (uint32_t)(end - start),
        .record_type = type, .backend_format = CLAW_MEMORY_BACKEND_FORMAT_OPENAI,
    };
    assert(fwrite(&entry, sizeof(entry), 1, index) == 1);
}
/* Canonical stored tool round: assistant tool_calls followed by the array of
 * matching tool result messages, as the core persistence callback writes it. */
static void fixture_tool_pair(FILE *data, FILE *index, const char *label,
                              const char *result, size_t padding)
{
    long start = ftell(data);
    assert(start >= 0);
    assert(fprintf(data, "{\"role\":\"assistant\",\"content\":\"%s", label) > 0);
    for (size_t i = 0; i < padding; i++) assert(fputc('x', data) != EOF);
    assert(fprintf(data,
                   "\",\"tool_calls\":[{\"id\":\"call-%s\",\"type\":\"function\","
                   "\"function\":{\"name\":\"%s\",\"arguments\":\"{}\"}}]}\n",
                   label, label) > 0);
    long end = ftell(data);
    assert(end >= 0);
    claw_memory_session_index_entry_t entry = {
        .offset = (uint32_t)start, .length = (uint32_t)(end - start),
        .record_type = CLAW_CORE_CONTEXT_RECORD_ASSISTANT_TOOL,
        .backend_format = CLAW_MEMORY_BACKEND_FORMAT_OPENAI,
    };
    assert(fwrite(&entry, sizeof(entry), 1, index) == 1);

    start = ftell(data);
    assert(start >= 0);
    assert(fprintf(data,
                   "[{\"role\":\"tool\",\"tool_call_id\":\"call-%s\","
                   "\"content\":\"%s\"}]\n",
                   label, result) > 0);
    end = ftell(data);
    assert(end >= 0);
    entry.offset = (uint32_t)start;
    entry.length = (uint32_t)(end - start);
    entry.record_type = CLAW_CORE_CONTEXT_RECORD_TOOL_RESULT;
    assert(fwrite(&entry, sizeof(entry), 1, index) == 1);
}

enum fixture_kind {
    FIX_SMALL, FIX_COMPACT, FIX_RECENT, FIX_RECENT_OMIT,
    FIX_USER_CHAIN, FIX_TOOL_TURN, FIX_OVERSIZED_TURN,
    FIX_JSON_LIMIT_OK, FIX_JSON_LIMIT_OVER,
};
static void fixture(enum fixture_kind kind)
{
    fixture_clear();
    compact_skip = 0;
    compact_summary = "";
    FILE *data = fopen(data_path, "wb"), *index = fopen(index_path, "wb");
    assert(data && index);
    claw_memory_session_index_header_t header = {
        .magic = CLAW_MEMORY_SESSION_IDX_MAGIC, .version = CLAW_MEMORY_SESSION_IDX_VERSION,
        .entry_size = sizeof(claw_memory_session_index_entry_t),
    };
    assert(fwrite(&header, sizeof(header), 1, index) == 1);
    if (kind == FIX_RECENT || kind == FIX_RECENT_OMIT) {
        for (int i = 0; i < (kind == FIX_RECENT ? 3 : 4); i++) {
            fixture_record(data, index, CLAW_CORE_CONTEXT_RECORD_USER, "user", "RU: Привет ", 9000);
            fixture_record(data, index, CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL, "assistant", "EN: reply ", 9000);
        }
        compact_skip = 2;
        compact_summary = "Decisions / решения";
    } else if (kind == FIX_USER_CHAIN || kind == FIX_TOOL_TURN || kind == FIX_OVERSIZED_TURN) {
        fixture_record(data, index, CLAW_CORE_CONTEXT_RECORD_USER, "user", "OLD_USER", 30000);
        fixture_record(data, index, CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL, "assistant", "OLD_FINAL", 30000);
        fixture_record(data, index, CLAW_CORE_CONTEXT_RECORD_USER, "user", "NEW_USER", 4000);
        if (kind == FIX_TOOL_TURN) {
            fixture_tool_pair(data, index, "NEW_CALL", "NEW_RESULT", 4000);
        } else {
            fixture_record(data, index, CLAW_CORE_CONTEXT_RECORD_USER, "user", "FOLLOWUP",
                           kind == FIX_OVERSIZED_TURN ? 48000 : 4000);
        }
        fixture_record(data, index, CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL, "assistant", "NEW_FINAL", 4000);
    } else if (kind == FIX_JSON_LIMIT_OK || kind == FIX_JSON_LIMIT_OVER) {
        const char *user = "{\"role\":\"user\",\"content\":\"user\"}\n";
        const char *final = "{\"role\":\"assistant\",\"content\":\"final\"}\n";
        size_t padding = 48U * 1024U - strlen(user) - strlen(final);
        if (kind == FIX_JSON_LIMIT_OK) --padding;
        fixture_record(data, index, CLAW_CORE_CONTEXT_RECORD_USER, "user", "user", 0);
        fixture_record(data, index, CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL, "assistant", "final", padding);
    } else {
        fixture_record(data, index, CLAW_CORE_CONTEXT_RECORD_USER, "user", "first user", 0);
        if (kind == FIX_COMPACT) {
            fixture_tool_pair(data, index, "OLD_TOOL", "old result", 160 * 1024);
        }
        fixture_record(data, index, CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL, "assistant", "first final", 0);
        if (kind == FIX_COMPACT) {
            fixture_record(data, index, CLAW_CORE_CONTEXT_RECORD_USER, "user", "second user", 0);
            fixture_tool_pair(data, index, "LATEST_TOOL", "latest result", 0);
            fixture_record(data, index, CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL, "assistant", "second final", 0);
        }
    }
    assert(fclose(data) == 0);
    assert(fclose(index) == 0);
}

enum operation { OP_READ, OP_APPEND_OPEN, OP_APPEND_NORMALIZED, OP_COMPACT, OP_RECENT };
static enum fixture_kind operation_fixture(enum operation operation)
{
    return operation == OP_COMPACT ? FIX_COMPACT : operation == OP_RECENT ? FIX_RECENT : FIX_SMALL;
}
static esp_err_t execute(enum operation operation)
{
    char *json = NULL;
    FILE *data = NULL, *index = NULL;
    esp_err_t err;
    if (operation == OP_READ || operation == OP_RECENT) {
        err = operation == OP_READ ? session_load_json_unlocked("case", &json) :
              claw_memory_history_recent_json("case", 2, &json);
        assert(err == ESP_OK ? json != NULL : json == NULL);
        fault_free(json);
        return err;
    }
    if (operation == OP_COMPACT) {
        return session_history_compact_if_needed("case", NULL, data_path);
    }
    err = session_history_open_pair_for_append(data_path, index_path, &data, &index, NULL);
    if (err == ESP_OK && operation == OP_APPEND_NORMALIZED) {
        err = session_history_append_indexed_record(data, index, CLAW_CORE_CONTEXT_RECORD_USER,
                                                     NULL, "user", "Added Привет\n");
    }
    if (data && session_history_close_file(data) != ESP_OK) err = ESP_FAIL;
    if (index && session_history_close_file(index) != ESP_OK) err = ESP_FAIL;
    return err;
}

static void measurement_reset(void)
{
    alloc_attempts = 0;
    largest_allocation = 0;
    memset(io_calls, 0, sizeof(io_calls));
    first_write_seen = false;
}

static void allocation_failures(enum operation operation)
{
    reset_faults();
    fixture(operation_fixture(operation));
    measurement_reset();
    assert(execute(operation) == ESP_OK);
    size_t count = alloc_attempts;
    if (operation == OP_COMPACT) assert(largest_allocation < 2048);
    assert(live_allocations == 0 && count > 0);
    for (size_t failure = 1; failure <= count; failure++) {
        reset_faults();
        fixture(operation_fixture(operation));
        measurement_reset();
        snapshot_t data = snapshot(data_path), index = snapshot(index_path);
        fail_alloc_at = failure;
        assert(execute(operation) != ESP_OK);
        assert(live_allocations == 0);
        unchanged(data_path, &data); unchanged(index_path, &index);
        free(data.bytes); free(index.bytes);
    }
    printf("allocation failures operation=%d positions=%zu: PASS\n", operation, count);
}

static void io_failures(enum operation operation)
{
    reset_faults();
    fixture(operation_fixture(operation));
    measurement_reset();
    assert(execute(operation) == ESP_OK);
    size_t counts[IO_COUNT];
    memcpy(counts, operation == OP_COMPACT ? before_first_write : io_calls, sizeof(counts));
    for (enum io_kind kind = IO_STAT; kind < IO_COUNT; kind++) {
        /* Compaction: only failures before its first persistent write. */
        for (size_t failure = 1; failure <= counts[kind]; failure++) {
            reset_faults();
            fixture(operation_fixture(operation));
            measurement_reset();
            snapshot_t data = snapshot(data_path), index = snapshot(index_path);
            fail_io_kind = kind; fail_io_at = failure;
            assert(execute(operation) != ESP_OK);
            assert(live_allocations == 0);
            unchanged(data_path, &data); unchanged(index_path, &index);
            free(data.bytes); free(index.bytes);
        }
    }
    printf("pre-mutation I/O failures operation=%d: PASS\n", operation);
}

static void corrupt_or_missing(void)
{
    for (int defect = 0; defect < 8; defect++) {
        for (enum operation operation = OP_READ; operation <= OP_COMPACT; operation++) {
            reset_faults();
            fixture(operation_fixture(operation));
            if (defect == 0) {
                FILE *file = fopen(index_path, "r+b"); assert(file);
                assert(fputc('!', file) != EOF); assert(fclose(file) == 0);
            } else if (defect == 1) {
                assert(unlink(index_path) == 0);
            } else if (defect == 2) {
                assert(unlink(data_path) == 0);
            } else if (defect == 3) {
                FILE *file = fopen(index_path, "ab"); assert(file);
                assert(fputc('!', file) != EOF); assert(fclose(file) == 0);
            } else if (defect == 4) {
                FILE *file = fopen(data_path, "r+b"); assert(file);
                assert(ftruncate(fileno(file), 1) == 0); assert(fclose(file) == 0);
            } else if (defect == 5) {
                /* Malformed JSON is a read error, not permission to repair. */
                if (operation != OP_READ) continue;
                FILE *file = fopen(data_path, "r+b"); assert(file);
                assert(fputc('!', file) != EOF); assert(fclose(file) == 0);
            } else {
                /* Both entries still point to complete, valid JSON records.
                 * Aliasing/reordering them must fail the compaction invariant. */
                FILE *file = fopen(index_path, "r+b"); assert(file);
                claw_memory_session_index_entry_t entries[2];
                assert(fseek(file, (long)sizeof(claw_memory_session_index_header_t), SEEK_SET) == 0);
                assert(fread(entries, sizeof(entries), 1, file) == 1);
                if (defect == 6) entries[1] = entries[0];
                else {
                    claw_memory_session_index_entry_t first = entries[0];
                    entries[0] = entries[1]; entries[1] = first;
                }
                assert(fseek(file, (long)sizeof(claw_memory_session_index_header_t), SEEK_SET) == 0);
                assert(fwrite(entries, sizeof(entries), 1, file) == 1);
                assert(fclose(file) == 0);
            }
            snapshot_t data = snapshot(data_path), index = snapshot(index_path);
            esp_err_t err = execute(operation);
            if (defect == 3) {
                /* A torn final index entry is handled as an interrupted
                 * append: reads keep the prior history, appends repair it. */
                assert(err == ESP_OK);
                assert(live_allocations == 0);
                if (operation == OP_READ || operation == OP_RECENT) {
                    unchanged(data_path, &data);
                    unchanged(index_path, &index);
                } else if (operation == OP_COMPACT) {
                    /* The torn tail is carried as unindexed bytes and the
                     * compaction publishes a clean generation. */
                    claw_memory_session_pair_t pair = {0};
                    assert(claw_memory_session_pair_resolve(data_path, &pair) == ESP_OK);
                    assert_pair_valid(&pair);
                    claw_memory_session_pair_free(&pair);
                } else {
                    claw_memory_session_index_t validated = {0};
                    if (operation == OP_APPEND_OPEN) unchanged(data_path, &data);
                    assert(session_history_validate_pair(data_path, index_path,
                                                         &validated) == ESP_OK);
                    session_history_index_free(&validated);
                    assert(index_entry_count() ==
                           (size_t)(operation == OP_APPEND_OPEN ? 2 : 3));
                }
                free(data.bytes); free(index.bytes);
                continue;
            }
            /* A tiny file never enters compaction; it still must not change. */
            if (!(operation == OP_COMPACT && defect == 4)) assert(err != ESP_OK);
            assert(live_allocations == 0);
            unchanged(data_path, &data); unchanged(index_path, &index);
            free(data.bytes); free(index.bytes);
        }
    }
    puts("corrupt, overlapping, reordered, incomplete, missing and malformed histories: PASS");
}

static void initial_creation(void)
{
    reset_faults(); fixture_clear();
    assert(execute(OP_APPEND_OPEN) == ESP_OK);
    snapshot_t data = snapshot(data_path), index = snapshot(index_path);
    assert(data.length == 0 && index.length == sizeof(claw_memory_session_index_header_t));
    free(data.bytes); free(index.bytes);
    const enum io_kind cases[] = { IO_STAT, IO_OPEN, IO_FDOPEN, IO_FWRITE, IO_FCLOSE };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        reset_faults(); fixture_clear(); measurement_reset();
        fail_io_kind = cases[i]; fail_io_at = 1;
        assert(execute(OP_APPEND_OPEN) != ESP_OK);
        assert(access(data_path, F_OK) == -1 && errno == ENOENT);
        assert(access(index_path, F_OK) == -1 && errno == ENOENT);
    }
    reset_faults(); fixture_clear(); measurement_reset();
    fail_io_kind = IO_OPEN; fail_io_at = 2;
    assert(execute(OP_APPEND_OPEN) != ESP_OK);
    assert(access(data_path, F_OK) == -1 && access(index_path, F_OK) == -1);
    reset_faults(); fixture_clear(); measurement_reset(); race_create_index = true;
    assert(execute(OP_APPEND_OPEN) != ESP_OK);
    assert(access(data_path, F_OK) == -1);
    index = snapshot(index_path);
    assert(index.length == 14 && memcmp(index.bytes, "external-index", 14) == 0);
    free(index.bytes);
    reset_faults(); fixture_clear();
    assert(mkdir(data_path, 0700) == 0);
    assert(execute(OP_APPEND_OPEN) == ESP_ERR_INVALID_STATE);
    struct stat info;
    assert(stat(data_path, &info) == 0 && S_ISDIR(info.st_mode));
    assert(rmdir(data_path) == 0);
    assert(live_allocations == 0);
    puts("exclusive creation, rollback, stat failures and competing creator: PASS");
}

static void successful_semantics(void)
{
    reset_faults(); fixture(FIX_COMPACT);
    assert(execute(OP_COMPACT) == ESP_OK);
    char *json = NULL;
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert(!strstr(json, "OLD_TOOL") && strstr(json, "LATEST_TOOL"));
    cJSON *array = cJSON_Parse(json);
    assert(cJSON_GetArraySize(array) == 6);
    cJSON_Delete(array); fault_free(json);
    reset_faults(); fixture(FIX_RECENT);
    snapshot_t data = snapshot(data_path), index = snapshot(index_path);
    assert(claw_memory_history_recent_json("case", 2, &json) == ESP_OK);
    array = cJSON_Parse(json);
    /* The post-summary range fits even though the entire file exceeds 48 KiB. */
    assert(cJSON_GetArraySize(array) == 5);
    const char *first = cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(array, 0), "content"));
    const char *second = cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(array, 1), "content"));
    assert(strstr(first, "[Compacted earlier conversation]") && strstr(first, compact_summary));
    assert(strstr(second, "Привет") && !strstr(json, "[Older conversation omitted:"));
    cJSON_Delete(array); fault_free(json);
    unchanged(data_path, &data); unchanged(index_path, &index);
    free(data.bytes); free(index.bytes);

    array = cJSON_Parse("[{\"role\":\"user\",\"content\":\"unchanged\"}]");
    cJSON *original = array->child;
    assert(session_history_insert_context_note(array, 0, "first notice") == ESP_OK);
    assert(session_history_insert_context_note(array, 1, "second notice") == ESP_OK);
    assert(cJSON_GetArrayItem(array, 2) == original);
    cJSON_Delete(array);
    assert(live_allocations == 0);
    puts("normal compaction selection and complete context-notice ownership: PASS");
}

static void assert_pair_valid(const claw_memory_session_pair_t *pair)
{
    claw_memory_session_index_t index = {0};
    assert(session_history_validate_pair(pair->data_path, pair->idx_path, &index) == ESP_OK);
    session_history_index_free(&index);
}

static void append_json_record(claw_core_context_record_type_t type, const char *json)
{
    FILE *data = NULL, *index = NULL;
    assert(session_history_open_pair_for_append(data_path, index_path, &data, &index, NULL) == ESP_OK);
    assert(session_history_append_indexed_record(data, index, type, json, NULL, NULL) == ESP_OK);
    assert(session_history_close_file(data) == ESP_OK);
    assert(session_history_close_file(index) == ESP_OK);
}

static char *large_assistant_tool_json(size_t padding)
{
    static const char prefix[] = "{\"role\":\"assistant\",\"content\":\"";
    static const char suffix[] =
        "\",\"tool_calls\":[{\"id\":\"call-big\",\"type\":\"function\","
        "\"function\":{\"name\":\"big\",\"arguments\":\"{}\"}}]}";
    size_t length = sizeof(prefix) - 1 + padding + sizeof(suffix);
    char *json = malloc(length);
    assert(json);
    size_t offset = sizeof(prefix) - 1;
    memcpy(json, prefix, offset);
    memset(json + offset, 'x', padding);
    offset += padding;
    memcpy(json + offset, suffix, sizeof(suffix));
    return json;
}

/* Independent checker: the loaded sequence must never pair an assistant tool
 * call with a missing/extra/mismatched tool result, and no tool message may be
 * orphaned. This does not reuse the production quarantine helper. */
static void assert_no_dangling_tool_messages(const char *json)
{
    cJSON *array = cJSON_Parse(json);
    int index = 0;

    assert(cJSON_IsArray(array));
    while (index < cJSON_GetArraySize(array)) {
        cJSON *message = cJSON_GetArrayItem(array, index);
        cJSON *role = cJSON_GetObjectItem(message, "role");
        const char *role_text = cJSON_IsString(role) ? role->valuestring : NULL;
        cJSON *calls = cJSON_GetObjectItem(message, "tool_calls");

        if (role_text && strcmp(role_text, "assistant") == 0 &&
                cJSON_IsArray(calls) && cJSON_GetArraySize(calls) > 0) {
            int call_count = cJSON_GetArraySize(calls);
            int end = index + 1;

            while (end < cJSON_GetArraySize(array)) {
                cJSON *next = cJSON_GetArrayItem(array, end);
                cJSON *next_role = cJSON_GetObjectItem(next, "role");
                if (!cJSON_IsString(next_role) || !next_role->valuestring ||
                        strcmp(next_role->valuestring, "tool") != 0) {
                    break;
                }
                end++;
            }
            assert(end - (index + 1) == call_count);
            for (int call = 0; call < call_count; call++) {
                cJSON *call_id = cJSON_GetObjectItem(cJSON_GetArrayItem(calls, call), "id");
                int matches = 0;

                assert(cJSON_IsString(call_id) && call_id->valuestring &&
                        call_id->valuestring[0]);
                for (int result = index + 1; result < end; result++) {
                    cJSON *result_id = cJSON_GetObjectItem(
                        cJSON_GetArrayItem(array, result), "tool_call_id");
                    if (cJSON_IsString(result_id) && result_id->valuestring &&
                            strcmp(result_id->valuestring, call_id->valuestring) == 0) {
                        matches++;
                    }
                }
                assert(matches == 1);
            }
            index = end;
            continue;
        }
        if (role_text && strcmp(role_text, "tool") == 0) {
            assert(!"orphan tool result reached the context");
        }
        index++;
    }
    cJSON_Delete(array);
}

static size_t index_entry_count(void)
{
    struct stat info;
    size_t payload;

    assert(stat(index_path, &info) == 0);
    assert((size_t)info.st_size >= sizeof(claw_memory_session_index_header_t));
    payload = (size_t)info.st_size - sizeof(claw_memory_session_index_header_t);
    assert(payload % sizeof(claw_memory_session_index_entry_t) == 0);
    return payload / sizeof(claw_memory_session_index_entry_t);
}

static void fixture_raw_record(FILE *data, FILE *index, uint8_t type, const char *json)
{
    long start = ftell(data);
    size_t length = strlen(json);

    assert(start >= 0);
    assert(fwrite(json, 1, length, data) == length);
    assert(fputc('\n', data) != EOF);
    long end = ftell(data);
    assert(end >= 0);
    claw_memory_session_index_entry_t entry = {
        .offset = (uint32_t)start,
        .length = (uint32_t)(end - start),
        .record_type = type,
        .backend_format = CLAW_MEMORY_BACKEND_FORMAT_OPENAI,
    };
    assert(fwrite(&entry, sizeof(entry), 1, index) == 1);
}

static void append_raw_record_direct(const char *json, uint8_t type)
{
    FILE *data = fopen(data_path, "ab");
    FILE *index = fopen(index_path, "ab");
    uint32_t offset = 0;
    uint32_t length = 0;

    assert(data && index);
    assert(claw_memory_write_session_raw_record(data, json, &offset, &length) == ESP_OK);
    claw_memory_session_index_entry_t entry = {
        .offset = offset,
        .length = length,
        .record_type = type,
        .backend_format = CLAW_MEMORY_BACKEND_FORMAT_OPENAI,
    };
    assert(fwrite(&entry, sizeof(entry), 1, index) == 1);
    assert(fclose(data) == 0);
    assert(fclose(index) == 0);
}

static esp_err_t append_tool_round(const char *assistant_json, const char *results_json)
{
    FILE *data = NULL;
    FILE *index = NULL;
    char *journal = NULL;
    esp_err_t err;

    err = session_history_open_pair_for_append(data_path, index_path,
                                               &data, &index, &journal);
    if (err == ESP_OK) {
        claw_memory_session_append_record_t records[2] = {
            { .type = CLAW_CORE_CONTEXT_RECORD_ASSISTANT_TOOL, .json = assistant_json },
            { .type = CLAW_CORE_CONTEXT_RECORD_TOOL_RESULT, .json = results_json },
        };
        err = session_history_append_records(data, index, journal, records, 2);
    }
    if (data && session_history_close_file(data) != ESP_OK && err == ESP_OK) {
        err = ESP_FAIL;
    }
    if (index && session_history_close_file(index) != ESP_OK && err == ESP_OK) {
        err = ESP_FAIL;
    }
    fault_free(journal);
    return err;
}

static void assert_prior_history(const char *json)
{
    assert(strstr(json, "first user"));
    assert(strstr(json, "first final"));
    assert_no_dangling_tool_messages(json);
}

/* A text batch is two independent records: either both become visible or
 * neither may, because there is no tool structure to quarantine at load. */
static void assert_text_batch_pair(const char *json, bool present)
{
    assert((strstr(json, "batched user one") != NULL) == present);
    assert((strstr(json, "batched final one") != NULL) == present);
}

static esp_err_t append_text_batch(const claw_memory_session_append_record_t *records,
                                   size_t count)
{
    FILE *data = NULL;
    FILE *index = NULL;
    char *journal = NULL;
    esp_err_t err;

    err = session_history_open_pair_for_append(data_path, index_path,
                                               &data, &index, &journal);
    if (err == ESP_OK) {
        err = session_history_append_records(data, index, journal, records, count);
    }
    if (data && session_history_close_file(data) != ESP_OK && err == ESP_OK) {
        err = ESP_FAIL;
    }
    if (index && session_history_close_file(index) != ESP_OK && err == ESP_OK) {
        err = ESP_FAIL;
    }
    fault_free(journal);
    return err;
}

/* Reopen and close the pair so the production recovery path runs. */
static esp_err_t recover_pair(void)
{
    FILE *data = NULL;
    FILE *index = NULL;
    char *journal = NULL;
    esp_err_t err;

    err = session_history_open_pair_for_append(data_path, index_path,
                                               &data, &index, &journal);
    if (data && session_history_close_file(data) != ESP_OK && err == ESP_OK) {
        err = ESP_FAIL;
    }
    if (index && session_history_close_file(index) != ESP_OK && err == ESP_OK) {
        err = ESP_FAIL;
    }
    fault_free(journal);
    return err;
}

/* Data bytes without an index entry: an interrupted append at the data or
 * index-write boundary. */
static void append_raw_data_only(const char *json, uint32_t *out_offset,
                                 uint32_t *out_length)
{
    FILE *data = fopen(data_path, "ab");

    assert(data);
    assert(claw_memory_write_session_raw_record(data, json, out_offset, out_length) == ESP_OK);
    assert(fclose(data) == 0);
}

static void append_raw_index_entry(uint32_t offset, uint32_t length, uint8_t type)
{
    claw_memory_session_index_entry_t entry = {
        .offset = offset,
        .length = length,
        .record_type = type,
        .backend_format = CLAW_MEMORY_BACKEND_FORMAT_OPENAI,
    };
    FILE *index = fopen(index_path, "ab");

    assert(index);
    assert(fwrite(&entry, sizeof(entry), 1, index) == 1);
    assert(fclose(index) == 0);
}

/* Version-1 journals predate the kind field and only describe a tool round. */
typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t header_size;
    uint32_t committed_entry_count;
    uint32_t committed_data_size;
    uint32_t pending_entry_count;
    uint32_t pending_data_size;
    uint32_t checksum;
} __attribute__((packed)) legacy_tool_journal_t;

static void write_legacy_tool_journal(uint32_t committed_entries,
                                      uint32_t committed_data,
                                      uint32_t pending_entries,
                                      uint32_t pending_data)
{
    legacy_tool_journal_t journal = {
        .magic = CLAW_MEMORY_SESSION_ROUND_MAGIC,
        .version = CLAW_MEMORY_SESSION_ROUND_VERSION_LEGACY,
        .header_size = sizeof(legacy_tool_journal_t),
        .committed_entry_count = committed_entries,
        .committed_data_size = committed_data,
        .pending_entry_count = pending_entries,
        .pending_data_size = pending_data,
    };
    FILE *file;

    journal.checksum = session_history_checksum_update(
        CLAW_MEMORY_SESSION_CHECKSUM_SEED, &journal,
        offsetof(legacy_tool_journal_t, checksum));
    file = fopen(journal_path, "wb");
    assert(file);
    assert(fwrite(&journal, 1, sizeof(journal), file) == sizeof(journal));
    assert(fclose(file) == 0);
}

static void tool_round_transaction_semantics(void)
{
    char *json = NULL;

    reset_faults();
    fixture(FIX_SMALL);
    snapshot_t committed_data = snapshot(data_path);
    size_t committed_entries = index_entry_count();
    measurement_reset();
    assert(append_tool_round(s_tool_assistant, s_tool_results) == ESP_OK);
    assert(access(journal_path, F_OK) != 0);
    assert(index_entry_count() == committed_entries + 2);
    snapshot_t appended_data = snapshot(data_path);
    assert(appended_data.length > committed_data.length);
    assert(memcmp(appended_data.bytes, committed_data.bytes, committed_data.length) == 0);
    free(committed_data.bytes);
    free(appended_data.bytes);

    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert(strstr(json, "call-1") && strstr(json, "output-1"));
    assert_no_dangling_tool_messages(json);
    fault_free(json);
    assert(live_allocations == 0);

    /* The raw data bytes are exactly the caller's JSON plus the newline. */
    snapshot_t raw = snapshot(data_path);
    size_t expected = strlen(s_tool_assistant) + 1 + strlen(s_tool_results) + 1;
    assert(raw.length > expected);
    assert(memcmp(raw.bytes + raw.length - expected, s_tool_assistant, strlen(s_tool_assistant)) == 0);
    assert(raw.bytes[raw.length - expected + strlen(s_tool_assistant)] == '\n');
    free(raw.bytes);

    /* A second round with two calls and two results is committed atomically. */
    assert(append_tool_round(s_two_call_assistant, s_two_call_full_results) == ESP_OK);
    json = NULL;
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert(strstr(json, "call-a") && strstr(json, "call-b"));
    assert(strstr(json, "ok-a") && strstr(json, "ok-b"));
    assert_no_dangling_tool_messages(json);
    fault_free(json);
    puts("tool-round transaction success, raw bytes and journal removal: PASS");
}

static void tool_round_transaction_fault_windows(void)
{
    size_t totals[IO_COUNT];
    size_t cases = 0;

    reset_faults();
    fixture(FIX_SMALL);
    measurement_reset();
    assert(append_tool_round(s_tool_assistant, s_tool_results) == ESP_OK);
    memcpy(totals, io_calls, sizeof(totals));

    for (enum io_kind kind = IO_STAT; kind < IO_COUNT; kind++) {
        for (size_t failure = 1; failure <= totals[kind]; failure++) {
            reset_faults();
            fixture(FIX_SMALL);
            measurement_reset();
            snapshot_t before_data = snapshot(data_path);
            snapshot_t before_index = snapshot(index_path);
            char *json = NULL;
            bool present;

            fail_io_kind = kind;
            fail_io_at = failure;
            esp_err_t err = append_tool_round(s_tool_assistant, s_tool_results);
            reset_faults();

            assert(session_load_json_unlocked("case", &json) == ESP_OK);
            assert_prior_history(json);
            present = strstr(json, "call-1") != NULL;
            assert(present == (strstr(json, "output-1") != NULL));
            if (err == ESP_OK) {
                assert(present);
            } else if (!present) {
                /* Rolled back: the pair must be byte-identical to the state
                 * before the attempted round. */
                unchanged(data_path, &before_data);
                unchanged(index_path, &before_index);
            }
            fault_free(json);
            free(before_data.bytes);
            free(before_index.bytes);

            /* Whatever was injected, the next writer must reconcile the pair
             * and commit a complete round. */
            reset_faults();
            assert(append_tool_round(s_tool_assistant, s_tool_results) == ESP_OK);
            json = NULL;
            assert(session_load_json_unlocked("case", &json) == ESP_OK);
            assert_prior_history(json);
            assert(strstr(json, "call-1") && strstr(json, "output-1"));
            fault_free(json);
            assert(access(journal_path, F_OK) != 0);
            assert(live_allocations == 0);
            cases++;
        }
    }
    printf("tool-round transaction I/O fault windows: %zu cases PASS\n", cases);
}

static void persist_batch_uses_transaction(void)
{
    static const claw_core_context_record_t tool_records[] = {
        { .type = CLAW_CORE_CONTEXT_RECORD_ASSISTANT_TOOL, .message_json = s_tool_assistant },
        { .type = CLAW_CORE_CONTEXT_RECORD_TOOL_RESULT, .message_json = s_tool_results },
    };
    static const claw_core_context_record_t text_records[] = {
        { .type = CLAW_CORE_CONTEXT_RECORD_USER, .text = "batched user one" },
        { .type = CLAW_CORE_CONTEXT_RECORD_USER, .text = "batched user two" },
    };
    claw_core_context_persist_batch_t batch = {
        .session_id = "case",
        .request = NULL,
        .records = tool_records,
        .record_count = 2,
        .turn_completed = false,
        .turn_successful = false,
    };
    char *json = NULL;
    size_t totals[IO_COUNT];
    size_t cases = 0;

    reset_faults();
    fixture(FIX_SMALL);
    measurement_reset();
    assert(persist_context_unlocked(&batch, NULL) == ESP_OK);
    assert(access(journal_path, F_OK) != 0);
    assert(index_entry_count() == 4);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert(strstr(json, "call-1") && strstr(json, "output-1"));
    assert_no_dangling_tool_messages(json);
    fault_free(json);
    memcpy(totals, io_calls, sizeof(totals));

    /* A text-only batch is journaled as one transaction; one record keeps the
     * fast path without a journal. */
    reset_faults();
    fixture(FIX_SMALL);
    measurement_reset();
    claw_core_context_persist_batch_t text_batch = batch;
    text_batch.records = text_records;
    assert(persist_context_unlocked(&text_batch, NULL) == ESP_OK);
    assert(io_calls[IO_RENAME] == 1 && access(journal_path, F_OK) != 0);
    assert(index_entry_count() == 4);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert(strstr(json, "batched user one") && strstr(json, "batched user two"));
    fault_free(json);
    reset_faults();
    fixture(FIX_SMALL);
    measurement_reset();
    claw_core_context_persist_batch_t single_batch = text_batch;
    single_batch.record_count = 1;
    assert(persist_context_unlocked(&single_batch, NULL) == ESP_OK);
    assert(io_calls[IO_RENAME] == 0 && access(journal_path, F_OK) != 0);
    assert(index_entry_count() == 3);

    for (enum io_kind kind = IO_STAT; kind < IO_COUNT; kind++) {
        for (size_t failure = 1; failure <= totals[kind]; failure++) {
            reset_faults();
            fixture(FIX_SMALL);
            measurement_reset();
            snapshot_t before_data = snapshot(data_path);
            snapshot_t before_index = snapshot(index_path);
            bool present;

            fail_io_kind = kind;
            fail_io_at = failure;
            esp_err_t err = persist_context_unlocked(&batch, NULL);
            reset_faults();
            json = NULL;
            assert(session_load_json_unlocked("case", &json) == ESP_OK);
            assert_prior_history(json);
            present = strstr(json, "call-1") != NULL;
            assert(present == (strstr(json, "output-1") != NULL));
            if (err == ESP_OK) {
                assert(present);
            } else if (!present) {
                unchanged(data_path, &before_data);
                unchanged(index_path, &before_index);
            }
            fault_free(json);
            free(before_data.bytes);
            free(before_index.bytes);

            reset_faults();
            assert(persist_context_unlocked(&batch, NULL) == ESP_OK);
            json = NULL;
            assert(session_load_json_unlocked("case", &json) == ESP_OK);
            assert(strstr(json, "call-1") && strstr(json, "output-1"));
            assert_no_dangling_tool_messages(json);
            fault_free(json);
            cases++;
        }
    }
    assert(live_allocations == 0);
    printf("persist callback batch transaction: %zu fault cases PASS\n", cases);
}

static void text_batch_transaction_semantics(void)
{
    static const claw_memory_session_append_record_t pair_records[] = {
        { .type = CLAW_CORE_CONTEXT_RECORD_USER, .json = s_text_user },
        { .type = CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL, .json = s_text_final },
    };
    static const char *const user_texts[] = {
        "{\"role\":\"user\",\"content\":\"fanout one\"}",
        "{\"role\":\"user\",\"content\":\"fanout two\"}",
        "{\"role\":\"user\",\"content\":\"fanout three\"}",
        "{\"role\":\"user\",\"content\":\"fanout four\"}",
    };
    claw_memory_session_append_record_t fanout[4] = {0};
    claw_core_context_record_t final_record = {
        .type = CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL,
        .text = "persisted final text",
    };
    claw_core_context_persist_batch_t final_batch = {
        .session_id = "case",
        .records = &final_record,
        .record_count = 1,
    };
    char *json = NULL;
    size_t committed_entries = 0;
    snapshot_t committed_data;

    reset_faults();
    fixture(FIX_SMALL);
    committed_entries = index_entry_count();
    committed_data = snapshot(data_path);
    measurement_reset();
    assert(append_text_batch(pair_records, 2) == ESP_OK);
    assert(io_calls[IO_RENAME] == 1);
    assert(access(journal_path, F_OK) != 0);
    assert(index_entry_count() == committed_entries + 2);
    snapshot_t appended = snapshot(data_path);
    assert(appended.length == committed_data.length +
                             strlen(s_text_user) + 1 + strlen(s_text_final) + 1);
    assert(memcmp(appended.bytes, committed_data.bytes, committed_data.length) == 0);
    assert(memcmp(appended.bytes + committed_data.length, s_text_user,
                  strlen(s_text_user)) == 0);
    assert(appended.bytes[committed_data.length + strlen(s_text_user)] == '\n');
    free(appended.bytes);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert_prior_history(json);
    assert_text_batch_pair(json, true);
    fault_free(json);

    /* A multi-record batch cannot be written without its journal path. */
    {
        FILE *data = NULL;
        FILE *index = NULL;
        char *journal = NULL;

        assert(session_history_open_pair_for_append(data_path, index_path,
                                                    &data, &index, &journal) == ESP_OK);
        assert(journal != NULL);
        assert(session_history_append_records(data, index, NULL, pair_records, 2) ==
               ESP_ERR_INVALID_ARG);
        assert(session_history_close_file(data) == ESP_OK);
        assert(session_history_close_file(index) == ESP_OK);
        fault_free(journal);
    }
    assert(index_entry_count() == committed_entries + 2);

    /* One record keeps the fast path even when the caller offers a journal. */
    reset_faults();
    fixture(FIX_SMALL);
    committed_entries = index_entry_count();
    measurement_reset();
    assert(append_text_batch(pair_records, 1) == ESP_OK);
    assert(io_calls[IO_RENAME] == 0 && access(journal_path, F_OK) != 0);
    assert(index_entry_count() == committed_entries + 1);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert(strstr(json, "batched user one") && !strstr(json, "batched final one"));
    fault_free(json);

    /* Every multi-record text batch is journaled, including a four-record one. */
    for (size_t i = 0; i < sizeof(fanout) / sizeof(fanout[0]); i++) {
        fanout[i].type = CLAW_CORE_CONTEXT_RECORD_USER;
        fanout[i].json = user_texts[i];
    }
    reset_faults();
    fixture(FIX_SMALL);
    committed_entries = index_entry_count();
    measurement_reset();
    assert(append_text_batch(fanout, sizeof(fanout) / sizeof(fanout[0])) == ESP_OK);
    assert(io_calls[IO_RENAME] == 1 && access(journal_path, F_OK) != 0);
    assert(index_entry_count() == committed_entries + 4);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert(strstr(json, "fanout one") && strstr(json, "fanout four"));
    fault_free(json);

    /* The production callback journals a user+final text batch the same way. */
    {
        claw_core_context_record_t pair[2] = {
            { .type = CLAW_CORE_CONTEXT_RECORD_USER, .text = "batched user one" },
            { .type = CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL,
              .text = "batched final one" },
        };
        claw_core_context_persist_batch_t batch = {
            .session_id = "case", .records = pair, .record_count = 2,
        };

        reset_faults();
        fixture(FIX_SMALL);
        committed_entries = index_entry_count();
        measurement_reset();
        assert(persist_context_unlocked(&batch, NULL) == ESP_OK);
        assert(io_calls[IO_RENAME] == 1 && access(journal_path, F_OK) != 0);
        assert(index_entry_count() == committed_entries + 2);
        assert(session_load_json_unlocked("case", &json) == ESP_OK);
        assert_text_batch_pair(json, true);
        fault_free(json);
    }

    /* A lone final record still uses the fast path. */
    reset_faults();
    fixture(FIX_SMALL);
    committed_entries = index_entry_count();
    measurement_reset();
    assert(persist_context_unlocked(&final_batch, NULL) == ESP_OK);
    assert(io_calls[IO_RENAME] == 0 && access(journal_path, F_OK) != 0);
    assert(index_entry_count() == committed_entries + 1);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert(strstr(json, "persisted final text"));
    fault_free(json);

    free(committed_data.bytes);
    assert(live_allocations == 0);
    puts("text-batch transaction success, raw bytes and single-record fast path: PASS");
}

static void text_batch_transaction_fault_windows(void)
{
    static const claw_memory_session_append_record_t records[] = {
        { .type = CLAW_CORE_CONTEXT_RECORD_USER, .json = s_text_user },
        { .type = CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL, .json = s_text_final },
    };
    const size_t committed_entries = 2;
    size_t totals[IO_COUNT];
    size_t cases = 0;
    char *json = NULL;

    reset_faults();
    fixture(FIX_SMALL);
    measurement_reset();
    assert(append_text_batch(records, 2) == ESP_OK);
    assert(access(journal_path, F_OK) != 0);
    memcpy(totals, io_calls, sizeof(totals));

    for (enum io_kind kind = IO_STAT; kind < IO_COUNT; kind++) {
        for (size_t failure = 1; failure <= totals[kind]; failure++) {
            reset_faults();
            fixture(FIX_SMALL);
            measurement_reset();
            snapshot_t before_data = snapshot(data_path);
            snapshot_t before_index = snapshot(index_path);
            bool present;
            size_t expected_entries;

            fail_io_kind = kind;
            fail_io_at = failure;
            esp_err_t err = append_text_batch(records, 2);
            reset_faults();

            /* Whatever was injected, the immediately following reader must
             * never observe exactly one record of the two-record batch. */
            json = NULL;
            assert(session_load_json_unlocked("case", &json) == ESP_OK);
            assert_prior_history(json);
            present = strstr(json, "batched user one") != NULL;
            assert(present == (strstr(json, "batched final one") != NULL));
            if (err == ESP_OK) {
                assert(present);
            } else if (!present) {
                /* Rolled back: the pair must be byte-identical to the state
                 * before the attempted batch. */
                unchanged(data_path, &before_data);
                unchanged(index_path, &before_index);
            }
            fault_free(json);
            free(before_data.bytes);
            free(before_index.bytes);

            /* The next writer reconciles any surviving journal and commits the
             * batch exactly once. If the records were already durable (for
             * example only the journal removal failed) the retry appends a
             * second pair instead of duplicating the adopted one. */
            expected_entries = committed_entries + 2 + (present ? 2 : 0);
            reset_faults();
            assert(append_text_batch(records, 2) == ESP_OK);
            assert(access(journal_path, F_OK) != 0);
            assert(index_entry_count() == expected_entries);
            json = NULL;
            assert(session_load_json_unlocked("case", &json) == ESP_OK);
            assert_prior_history(json);
            assert_text_batch_pair(json, true);
            fault_free(json);
            assert(live_allocations == 0);
            cases++;
        }
    }
    printf("text-batch transaction I/O fault windows: %zu cases PASS\n", cases);
}

static void text_batch_crash_visibility(void)
{
    static const claw_memory_session_append_record_t records[] = {
        { .type = CLAW_CORE_CONTEXT_RECORD_USER, .json = s_text_user },
        { .type = CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL, .json = s_text_final },
    };
    const size_t committed_entries = 2;
    const size_t pending_entries = 4;
    const size_t pending_bytes = strlen(s_text_user) + 1 + strlen(s_text_final) + 1;
    char *json = NULL;
    size_t committed_data;
    uint32_t user_offset = 0, user_length = 0;
    uint32_t final_offset = 0, final_length = 0;

    /* 1. Journal only: no batch byte exists yet. */
    reset_faults();
    fixture(FIX_SMALL);
    committed_data = file_size_bytes(data_path);
    assert(session_history_round_journal_write(journal_path,
                                               CLAW_MEMORY_SESSION_ROUND_KIND_BATCH,
                                               committed_entries,
                                               (uint32_t)committed_data,
                                               pending_entries,
                                               (uint32_t)(committed_data + pending_bytes)) == ESP_OK);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert_prior_history(json);
    assert_text_batch_pair(json, false);
    fault_free(json);
    assert(claw_memory_history_recent_json("case", 20, &json) == ESP_OK);
    assert_prior_history(json);
    assert_text_batch_pair(json, false);
    fault_free(json);
    assert(recover_pair() == ESP_OK);
    assert(access(journal_path, F_OK) != 0);
    assert(index_entry_count() == committed_entries);
    assert(file_size_bytes(data_path) == committed_data);

    /* 2. Journal plus all data bytes but no index entry: unindexed tail bytes
     * stay invisible and are truncated by the next writer. */
    reset_faults();
    fixture(FIX_SMALL);
    committed_data = file_size_bytes(data_path);
    assert(session_history_round_journal_write(journal_path,
                                               CLAW_MEMORY_SESSION_ROUND_KIND_BATCH,
                                               committed_entries,
                                               (uint32_t)committed_data,
                                               pending_entries,
                                               (uint32_t)(committed_data + pending_bytes)) == ESP_OK);
    append_raw_data_only(s_text_user, &user_offset, &user_length);
    append_raw_data_only(s_text_final, &final_offset, &final_length);
    assert(index_entry_count() == committed_entries);
    assert(file_size_bytes(data_path) == committed_data + pending_bytes);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert_prior_history(json);
    assert_text_batch_pair(json, false);
    fault_free(json);
    assert(recover_pair() == ESP_OK);
    assert(access(journal_path, F_OK) != 0);
    assert(index_entry_count() == committed_entries);
    assert(file_size_bytes(data_path) == committed_data);
    assert(append_text_batch(records, 2) == ESP_OK);
    assert(index_entry_count() == committed_entries + 2);

    /* 3. Journal plus all data plus the first index entry: the partial batch
     * must not become visible, and recovery must truncate it away. */
    reset_faults();
    fixture(FIX_SMALL);
    committed_data = file_size_bytes(data_path);
    assert(session_history_round_journal_write(journal_path,
                                               CLAW_MEMORY_SESSION_ROUND_KIND_BATCH,
                                               committed_entries,
                                               (uint32_t)committed_data,
                                               pending_entries,
                                               (uint32_t)(committed_data + pending_bytes)) == ESP_OK);
    append_raw_data_only(s_text_user, &user_offset, &user_length);
    append_raw_data_only(s_text_final, &final_offset, &final_length);
    append_raw_index_entry(user_offset, user_length, CLAW_CORE_CONTEXT_RECORD_USER);
    assert(index_entry_count() == committed_entries + 1);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert_prior_history(json);
    assert_text_batch_pair(json, false);
    fault_free(json);
    assert(claw_memory_history_recent_json("case", 20, &json) == ESP_OK);
    assert_prior_history(json);
    assert_text_batch_pair(json, false);
    fault_free(json);
    assert(recover_pair() == ESP_OK);
    assert(access(journal_path, F_OK) != 0);
    assert(index_entry_count() == committed_entries);
    assert(file_size_bytes(data_path) == committed_data);
    assert(append_text_batch(records, 2) == ESP_OK);
    assert(index_entry_count() == committed_entries + 2);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert_text_batch_pair(json, true);
    fault_free(json);

    /* 3b. A four-record batch interrupted after two of its four index entries:
     * the two visible records must not be exposed without their successors. */
    {
        static const claw_memory_session_append_record_t fanout[4] = {
            { .type = CLAW_CORE_CONTEXT_RECORD_USER,
              .json = "{\"role\":\"user\",\"content\":\"partial one\"}" },
            { .type = CLAW_CORE_CONTEXT_RECORD_USER,
              .json = "{\"role\":\"user\",\"content\":\"partial two\"}" },
            { .type = CLAW_CORE_CONTEXT_RECORD_USER,
              .json = "{\"role\":\"user\",\"content\":\"partial three\"}" },
            { .type = CLAW_CORE_CONTEXT_RECORD_USER,
              .json = "{\"role\":\"user\",\"content\":\"partial four\"}" },
        };
        uint32_t offsets[4] = {0};
        uint32_t lengths[4] = {0};
        size_t batch_bytes = 0;

        for (size_t i = 0; i < 4; i++) {
            batch_bytes += strlen(fanout[i].json) + 1;
        }
        reset_faults();
        fixture(FIX_SMALL);
        committed_data = file_size_bytes(data_path);
        assert(session_history_round_journal_write(journal_path,
                                                   CLAW_MEMORY_SESSION_ROUND_KIND_BATCH,
                                                   committed_entries,
                                                   (uint32_t)committed_data,
                                                   (uint32_t)(committed_entries + 4),
                                                   (uint32_t)(committed_data + batch_bytes)) == ESP_OK);
        for (size_t i = 0; i < 4; i++) {
            append_raw_data_only(fanout[i].json, &offsets[i], &lengths[i]);
        }
        append_raw_index_entry(offsets[0], lengths[0], CLAW_CORE_CONTEXT_RECORD_USER);
        append_raw_index_entry(offsets[1], lengths[1], CLAW_CORE_CONTEXT_RECORD_USER);
        assert(index_entry_count() == committed_entries + 2);
        assert(session_load_json_unlocked("case", &json) == ESP_OK);
        assert_prior_history(json);
        assert(!strstr(json, "partial one") && !strstr(json, "partial two"));
        fault_free(json);
        assert(claw_memory_history_recent_json("case", 20, &json) == ESP_OK);
        assert_prior_history(json);
        assert(!strstr(json, "partial one") && !strstr(json, "partial two"));
        fault_free(json);
        assert(recover_pair() == ESP_OK);
        assert(access(journal_path, F_OK) != 0);
        assert(index_entry_count() == committed_entries);
        assert(file_size_bytes(data_path) == committed_data);
        assert(append_text_batch(fanout, 4) == ESP_OK);
        assert(index_entry_count() == committed_entries + 4);
        assert(session_load_json_unlocked("case", &json) == ESP_OK);
        assert(strstr(json, "partial one") && strstr(json, "partial four"));
        fault_free(json);
    }

    /* 4. Journal plus the complete pending tail: fully durable and visible,
     * then adopted by the next writer without duplicating it. */
    reset_faults();
    fixture(FIX_SMALL);
    committed_data = file_size_bytes(data_path);
    assert(session_history_round_journal_write(journal_path,
                                               CLAW_MEMORY_SESSION_ROUND_KIND_BATCH,
                                               committed_entries,
                                               (uint32_t)committed_data,
                                               pending_entries,
                                               (uint32_t)(committed_data + pending_bytes)) == ESP_OK);
    append_raw_data_only(s_text_user, &user_offset, &user_length);
    append_raw_data_only(s_text_final, &final_offset, &final_length);
    append_raw_index_entry(user_offset, user_length, CLAW_CORE_CONTEXT_RECORD_USER);
    append_raw_index_entry(final_offset, final_length,
                           CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL);
    assert(index_entry_count() == pending_entries);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert_text_batch_pair(json, true);
    fault_free(json);
    assert(recover_pair() == ESP_OK);
    assert(access(journal_path, F_OK) != 0);
    assert(index_entry_count() == pending_entries);
    assert(file_size_bytes(data_path) == committed_data + pending_bytes);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert_text_batch_pair(json, true);
    fault_free(json);
    assert(append_text_batch(records, 2) == ESP_OK);
    assert(index_entry_count() == pending_entries + 2);

    /* 5. A version-1 tool-round journal is still read as a tool round. */
    reset_faults();
    fixture(FIX_SMALL);
    committed_data = file_size_bytes(data_path);
    write_legacy_tool_journal((uint32_t)committed_entries, (uint32_t)committed_data,
                              (uint32_t)(committed_entries + 2),
                              (uint32_t)(committed_data + strlen(s_tool_assistant) + 1 +
                                         strlen(s_tool_results) + 1));
    append_raw_data_only(s_tool_assistant, &user_offset, &user_length);
    append_raw_data_only(s_tool_results, &final_offset, &final_length);
    append_raw_index_entry(user_offset, user_length,
                           CLAW_CORE_CONTEXT_RECORD_ASSISTANT_TOOL);
    append_raw_index_entry(final_offset, final_length,
                           CLAW_CORE_CONTEXT_RECORD_TOOL_RESULT);
    assert(file_size_bytes(journal_path) == 28);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert(strstr(json, "call-1") && strstr(json, "output-1"));
    assert_no_dangling_tool_messages(json);
    fault_free(json);
    assert(recover_pair() == ESP_OK);
    assert(access(journal_path, F_OK) != 0);
    assert(index_entry_count() == committed_entries + 2);

    /* 6. A version-1 journal with an incomplete tool round is rolled back. */
    reset_faults();
    fixture(FIX_SMALL);
    committed_data = file_size_bytes(data_path);
    write_legacy_tool_journal((uint32_t)committed_entries, (uint32_t)committed_data,
                              (uint32_t)(committed_entries + 2),
                              (uint32_t)(committed_data + strlen(s_tool_assistant) + 1 +
                                         strlen(s_tool_results) + 1));
    append_raw_data_only(s_tool_assistant, &user_offset, &user_length);
    append_raw_data_only(s_tool_results, &final_offset, &final_length);
    append_raw_index_entry(user_offset, user_length,
                           CLAW_CORE_CONTEXT_RECORD_ASSISTANT_TOOL);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert_prior_history(json);
    assert(!strstr(json, "call-1"));
    fault_free(json);
    assert(recover_pair() == ESP_OK);
    assert(access(journal_path, F_OK) != 0);
    assert(index_entry_count() == committed_entries);
    assert(file_size_bytes(data_path) == committed_data);

    assert(live_allocations == 0);
    puts("text-batch crash windows, next-writer recovery and legacy journals: PASS");
}

static void text_batch_journal_kind_and_retention(void)
{
    static const claw_memory_session_append_record_t records[] = {
        { .type = CLAW_CORE_CONTEXT_RECORD_USER, .json = s_text_user },
        { .type = CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL, .json = s_text_final },
    };
    claw_memory_session_round_journal_t journal = {0};
    bool exists = false;
    char *json = NULL;

    /* A post-commit journal-removal failure retains the journal. The durable
     * marker must describe the batch kind, and the next writer adopts it
     * instead of duplicating or discarding the fully written records. */
    reset_faults();
    fixture(FIX_SMALL);
    measurement_reset();
    fail_io_kind = IO_UNLINK;
    fail_io_at = 1;
    assert(append_text_batch(records, 2) == ESP_OK);
    reset_faults();
    assert(access(journal_path, F_OK) == 0);
    assert(file_size_bytes(journal_path) == 32);
    assert(session_history_round_journal_read(journal_path, &journal, &exists) == ESP_OK);
    assert(exists);
    assert(journal.kind == CLAW_MEMORY_SESSION_ROUND_KIND_BATCH);
    assert(journal.committed_entry_count == 2 && journal.pending_entry_count == 4);
    assert(journal.pending_data_size > journal.committed_data_size);

    /* Readers expose the durable tail, and the next writer adopts it. */
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert_text_batch_pair(json, true);
    fault_free(json);
    assert(recover_pair() == ESP_OK);
    assert(access(journal_path, F_OK) != 0);
    assert(index_entry_count() == 4);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert_text_batch_pair(json, true);
    fault_free(json);

    /* A tool round keeps the typed journal kind. */
    reset_faults();
    fixture(FIX_SMALL);
    measurement_reset();
    fail_io_kind = IO_UNLINK;
    fail_io_at = 1;
    assert(append_tool_round(s_tool_assistant, s_tool_results) == ESP_OK);
    reset_faults();
    assert(access(journal_path, F_OK) == 0);
    assert(session_history_round_journal_read(journal_path, &journal, &exists) == ESP_OK);
    assert(exists && journal.kind == CLAW_MEMORY_SESSION_ROUND_KIND_TOOL);
    assert(recover_pair() == ESP_OK);
    assert(access(journal_path, F_OK) != 0);
    assert(index_entry_count() == 4);

    assert(live_allocations == 0);
    puts("durable batch journal kind and post-commit adoption: PASS");
}

static void text_batch_persist_callback_fault_windows(void)
{
    static const claw_core_context_record_t text_records[] = {
        { .type = CLAW_CORE_CONTEXT_RECORD_USER, .text = "batched user one" },
        { .type = CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL, .text = "batched final one" },
    };
    claw_core_context_persist_batch_t batch = {
        .session_id = "case",
        .request = NULL,
        .records = text_records,
        .record_count = 2,
        .turn_completed = false,
        .turn_successful = false,
    };
    size_t totals[IO_COUNT];
    size_t cases = 0;
    char *json = NULL;

    reset_faults();
    fixture(FIX_SMALL);
    measurement_reset();
    assert(persist_context_unlocked(&batch, NULL) == ESP_OK);
    assert(access(journal_path, F_OK) != 0);
    assert(index_entry_count() == 4);
    memcpy(totals, io_calls, sizeof(totals));

    for (enum io_kind kind = IO_STAT; kind < IO_COUNT; kind++) {
        for (size_t failure = 1; failure <= totals[kind]; failure++) {
            reset_faults();
            fixture(FIX_SMALL);
            measurement_reset();
            bool present;
            size_t expected_entries;

            fail_io_kind = kind;
            fail_io_at = failure;
            esp_err_t err = persist_context_unlocked(&batch, NULL);
            reset_faults();

            json = NULL;
            assert(session_load_json_unlocked("case", &json) == ESP_OK);
            assert_prior_history(json);
            present = strstr(json, "batched user one") != NULL;
            assert(present == (strstr(json, "batched final one") != NULL));
            if (err == ESP_OK) {
                assert(present);
            }
            fault_free(json);

            expected_entries = 4 + (present ? 2 : 0);
            reset_faults();
            assert(persist_context_unlocked(&batch, NULL) == ESP_OK);
            assert(access(journal_path, F_OK) != 0);
            assert(index_entry_count() == expected_entries);
            json = NULL;
            assert(session_load_json_unlocked("case", &json) == ESP_OK);
            assert_text_batch_pair(json, true);
            fault_free(json);
            assert(live_allocations == 0);
            cases++;
        }
    }
    printf("text-batch persist callback fault windows: %zu cases PASS\n", cases);
}

static void interrupted_round_recovery(void)
{
    const size_t committed_entries = 2;
    const size_t pending_entries = 4;
    const size_t assistant_bytes = strlen(s_tool_assistant) + 1;
    const size_t result_bytes = strlen(s_tool_results) + 1;
    char *json = NULL;

    /* Partial append: a journal plus the assistant record/index entry only. */
    reset_faults();
    fixture(FIX_SMALL);
    size_t committed_data = file_size_bytes(data_path);
    assert(session_history_round_journal_write(journal_path,
                                               CLAW_MEMORY_SESSION_ROUND_KIND_TOOL,
                                               committed_entries,
                                               (uint32_t)committed_data, pending_entries,
                                               (uint32_t)(committed_data + assistant_bytes +
                                                          result_bytes)) == ESP_OK);
    append_raw_record_direct(s_tool_assistant, CLAW_CORE_CONTEXT_RECORD_ASSISTANT_TOOL);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert_prior_history(json);
    assert(!strstr(json, "call-1") && !strstr(json, "output-1"));
    fault_free(json);

    FILE *data = NULL;
    FILE *index = NULL;
    char *journal = NULL;
    assert(session_history_open_pair_for_append(data_path, index_path,
                                                &data, &index, &journal) == ESP_OK);
    assert(session_history_close_file(data) == ESP_OK);
    assert(session_history_close_file(index) == ESP_OK);
    fault_free(journal);
    assert(access(journal_path, F_OK) != 0);
    assert(index_entry_count() == committed_entries);
    assert(file_size_bytes(data_path) == committed_data);
    reset_faults();
    assert(append_tool_round(s_tool_assistant, s_tool_results) == ESP_OK);
    json = NULL;
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert(strstr(json, "call-1") && strstr(json, "output-1"));
    assert_no_dangling_tool_messages(json);
    fault_free(json);

    /* Complete append but interrupted marker removal: adopt, never duplicate. */
    reset_faults();
    fixture(FIX_SMALL);
    committed_data = file_size_bytes(data_path);
    assert(session_history_round_journal_write(journal_path,
                                               CLAW_MEMORY_SESSION_ROUND_KIND_TOOL,
                                               committed_entries,
                                               (uint32_t)committed_data, pending_entries,
                                               (uint32_t)(committed_data + assistant_bytes +
                                                          result_bytes)) == ESP_OK);
    append_raw_record_direct(s_tool_assistant, CLAW_CORE_CONTEXT_RECORD_ASSISTANT_TOOL);
    append_raw_record_direct(s_tool_results, CLAW_CORE_CONTEXT_RECORD_TOOL_RESULT);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert(strstr(json, "call-1") && strstr(json, "output-1"));
    assert_no_dangling_tool_messages(json);
    fault_free(json);
    data = NULL;
    index = NULL;
    journal = NULL;
    assert(session_history_open_pair_for_append(data_path, index_path,
                                                &data, &index, &journal) == ESP_OK);
    assert(session_history_close_file(data) == ESP_OK);
    assert(session_history_close_file(index) == ESP_OK);
    fault_free(journal);
    assert(access(journal_path, F_OK) != 0);
    assert(index_entry_count() == pending_entries);

    /* Rollback truncation failure must fail closed, retain the journal and
     * still expose only the prior history to readers. */
    reset_faults();
    fixture(FIX_SMALL);
    committed_data = file_size_bytes(data_path);
    assert(session_history_round_journal_write(journal_path,
                                               CLAW_MEMORY_SESSION_ROUND_KIND_TOOL,
                                               committed_entries,
                                               (uint32_t)committed_data, pending_entries,
                                               (uint32_t)(committed_data + assistant_bytes +
                                                          result_bytes)) == ESP_OK);
    append_raw_record_direct(s_tool_assistant, CLAW_CORE_CONTEXT_RECORD_ASSISTANT_TOOL);
    measurement_reset();
    fail_io_kind = IO_FTRUNCATE;
    fail_io_at = 1;
    data = NULL;
    index = NULL;
    journal = NULL;
    assert(session_history_open_pair_for_append(data_path, index_path,
                                                &data, &index, &journal) != ESP_OK);
    assert(data == NULL && index == NULL && journal == NULL);
    assert(access(journal_path, F_OK) == 0);
    json = NULL;
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert_prior_history(json);
    assert(!strstr(json, "call-1"));
    fault_free(json);
    reset_faults();
    assert(session_history_open_pair_for_append(data_path, index_path,
                                                &data, &index, &journal) == ESP_OK);
    assert(session_history_close_file(data) == ESP_OK);
    assert(session_history_close_file(index) == ESP_OK);
    fault_free(journal);
    assert(access(journal_path, F_OK) != 0);
    assert(index_entry_count() == committed_entries);

    /* An unreadable journal and a journal that does not describe the pair both
     * fail appends closed without hiding the prior history. */
    for (int defect = 0; defect < 2; defect++) {
        reset_faults();
        fixture(FIX_SMALL);
        if (defect == 0) {
            FILE *file = fopen(journal_path, "wb");
            assert(file);
            assert(fwrite("bad", 1, 3, file) == 3);
            assert(fclose(file) == 0);
        } else {
            assert(session_history_round_journal_write(
                       journal_path, CLAW_MEMORY_SESSION_ROUND_KIND_TOOL, 9, 9, 10, 10) == ESP_OK);
        }
        data = NULL;
        index = NULL;
        journal = NULL;
        assert(session_history_open_pair_for_append(data_path, index_path,
                                                    &data, &index, &journal) ==
               ESP_ERR_INVALID_STATE);
        assert(access(journal_path, F_OK) == 0);
        json = NULL;
        assert(session_load_json_unlocked("case", &json) == ESP_OK);
        assert_prior_history(json);
        fault_free(json);
         assert(unlink(journal_path) == 0 || errno == ENOENT);
    }
    assert(live_allocations == 0);
    puts("partial/complete/corrupt journal recovery keeps history coherent: PASS");
}

static void legacy_dangling_round_quarantine(void)
{
    char *json = NULL;

    reset_faults();
    fixture_clear();
    FILE *data = fopen(data_path, "wb");
    FILE *index = fopen(index_path, "wb");
    assert(data && index);
    claw_memory_session_index_header_t header = {
        .magic = CLAW_MEMORY_SESSION_IDX_MAGIC,
        .version = CLAW_MEMORY_SESSION_IDX_VERSION,
        .entry_size = sizeof(claw_memory_session_index_entry_t),
    };
    assert(fwrite(&header, sizeof(header), 1, index) == 1);
    fixture_raw_record(data, index, CLAW_CORE_CONTEXT_RECORD_USER,
                       "{\"role\":\"user\",\"content\":\"turn one\"}");
    fixture_raw_record(data, index, CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL,
                       "{\"role\":\"assistant\",\"content\":\"answer one\"}");
    fixture_raw_record(data, index, CLAW_CORE_CONTEXT_RECORD_USER,
                       "{\"role\":\"user\",\"content\":\"turn two\"}");
    fixture_raw_record(data, index, CLAW_CORE_CONTEXT_RECORD_ASSISTANT_TOOL,
                       s_two_call_assistant);
    fixture_raw_record(data, index, CLAW_CORE_CONTEXT_RECORD_USER,
                       "{\"role\":\"user\",\"content\":\"turn three\"}");
    fixture_raw_record(data, index, CLAW_CORE_CONTEXT_RECORD_ASSISTANT_TOOL,
                       "{\"role\":\"assistant\",\"content\":null,\"tool_calls\":["
                       "{\"id\":\"call-c\",\"type\":\"function\",\"function\":"
                       "{\"name\":\"c\",\"arguments\":\"{}\"}}]}");
    fixture_raw_record(data, index, CLAW_CORE_CONTEXT_RECORD_TOOL_RESULT,
                       "[{\"role\":\"tool\",\"tool_call_id\":\"call-c\",\"content\":\"ok-c\"}]");
    fixture_raw_record(data, index, CLAW_CORE_CONTEXT_RECORD_TOOL_RESULT,
                       s_orphan_result);
    fixture_raw_record(data, index, CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL,
                       "{\"role\":\"assistant\",\"content\":\"answer three\"}");
    assert(fclose(data) == 0);
    assert(fclose(index) == 0);

    snapshot_t before_data = snapshot(data_path);
    snapshot_t before_index = snapshot(index_path);
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert(strstr(json, "turn one") && strstr(json, "answer one"));
    assert(strstr(json, "turn two") && strstr(json, "turn three"));
    assert(!strstr(json, "call-a") && !strstr(json, "call-b"));
    assert(strstr(json, "call-c") && strstr(json, "ok-c"));
    assert(!strstr(json, "call-z") && !strstr(json, "orphan"));
    assert_no_dangling_tool_messages(json);
    cJSON *array = cJSON_Parse(json);
    assert(cJSON_GetArraySize(array) == 7);
    const char *roles[] = { "user", "assistant", "user", "user", "assistant", "tool", "assistant" };
    for (int i = 0; i < 7; i++) {
        cJSON *role = cJSON_GetObjectItem(cJSON_GetArrayItem(array, i), "role");
        assert(cJSON_IsString(role) && strcmp(role->valuestring, roles[i]) == 0);
    }
    cJSON_Delete(array);
    fault_free(json);
    /* Quarantine is read-time only; raw history is never rewritten. */
    unchanged(data_path, &before_data);
    unchanged(index_path, &before_index);
    free(before_data.bytes);
    free(before_index.bytes);

    /* A partially answered multi-call round is also quarantined. */
    reset_faults();
    fixture_clear();
    data = fopen(data_path, "wb");
    index = fopen(index_path, "wb");
    assert(data && index);
    assert(fwrite(&header, sizeof(header), 1, index) == 1);
    fixture_raw_record(data, index, CLAW_CORE_CONTEXT_RECORD_USER,
                       "{\"role\":\"user\",\"content\":\"partial turn\"}");
    fixture_raw_record(data, index, CLAW_CORE_CONTEXT_RECORD_ASSISTANT_TOOL,
                       s_two_call_assistant);
    fixture_raw_record(data, index, CLAW_CORE_CONTEXT_RECORD_TOOL_RESULT,
                       s_two_call_partial_results);
    fixture_raw_record(data, index, CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL,
                       "{\"role\":\"assistant\",\"content\":\"partial answer\"}");
    assert(fclose(data) == 0);
    assert(fclose(index) == 0);
    json = NULL;
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert(strstr(json, "partial turn") && strstr(json, "partial answer"));
    assert(!strstr(json, "call-a") && !strstr(json, "partial-a"));
    assert_no_dangling_tool_messages(json);
    array = cJSON_Parse(json);
    assert(cJSON_GetArraySize(array) == 2);
    cJSON_Delete(array);
    fault_free(json);

    /* The recent-context provider applies the same quarantine. */
    reset_faults();
    fixture(FIX_TOOL_TURN);
    json = NULL;
    assert(claw_memory_history_recent_json("case", 20, &json) == ESP_OK);
    assert(strstr(json, "NEW_CALL") && strstr(json, "NEW_RESULT"));
    assert_no_dangling_tool_messages(json);
    fault_free(json);

    assert(live_allocations == 0);
    puts("legacy dangling, partial and orphan tool rounds are quarantined: PASS");
}

static void torn_index_tail_recovery(void)
{
    char *json = NULL;

    reset_faults();
    fixture(FIX_SMALL);
    snapshot_t before_data = snapshot(data_path);
    FILE *index = fopen(index_path, "ab");
    assert(index);
    assert(fputc('!', index) != EOF);
    assert(fclose(index) == 0);

    /* Readers expose every complete entry and ignore the torn tail. */
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert(strstr(json, "first user") && strstr(json, "first final"));
    fault_free(json);

    /* Append repairs the tail before adding an entry on a boundary. */
    FILE *data = NULL;
    index = NULL;
    char *journal = NULL;
    assert(session_history_open_pair_for_append(data_path, index_path,
                                                &data, &index, &journal) == ESP_OK);
    assert(index_entry_count() == 2);
    assert(session_history_append_indexed_record(
               data, index, CLAW_CORE_CONTEXT_RECORD_USER,
               "{\"role\":\"user\",\"content\":\"after tear\"}", NULL, NULL) == ESP_OK);
    assert(session_history_close_file(data) == ESP_OK);
    assert(session_history_close_file(index) == ESP_OK);
    fault_free(journal);
    json = NULL;
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    assert(strstr(json, "after tear") && strstr(json, "first user"));
    fault_free(json);
    snapshot_t after_data = snapshot(data_path);
    assert(after_data.length > before_data.length);
    assert(memcmp(after_data.bytes, before_data.bytes, before_data.length) == 0);
    free(after_data.bytes);
    free(before_data.bytes);
    assert(live_allocations == 0);
    puts("torn index tail remains readable and is repaired on append: PASS");
}

static void journal_artifact_cleanup(void)
{
    char gen_journal[600];
    char gen_tmp[620];

    reset_faults();
    fixture_clear();
    journal_paths_init();
    snprintf(gen_journal, sizeof(gen_journal), "%s.g1.round", data_path);
    snprintf(gen_tmp, sizeof(gen_tmp), "%s.g1.round.tmp", data_path);
    const char *paths[] = { journal_path, journal_tmp_path, gen_journal, gen_tmp };
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        FILE *file = fopen(paths[i], "wb");
        assert(file);
        assert(fwrite("x", 1, 1, file) == 1);
        assert(fclose(file) == 0);
    }
    assert(claw_memory_session_gen_unmarked_artifacts_exist(data_path));
    bool deleted = false;
    assert(claw_memory_session_gen_delete_artifacts(data_path, &deleted) == ESP_OK);
    assert(deleted);
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        assert(access(paths[i], F_OK) != 0);
    }
    assert(!claw_memory_session_gen_unmarked_artifacts_exist(data_path));

    /* A journal without its pair is not silently discarded by creating an
     * empty session: appends fail closed until recovery or deletion. */
    FILE *file = fopen(journal_path, "wb");
    assert(file);
    assert(fwrite("x", 1, 1, file) == 1);
    assert(fclose(file) == 0);
    FILE *data = NULL;
    FILE *index = NULL;
    char *journal = NULL;
    assert(session_history_open_pair_for_append(data_path, index_path,
                                                &data, &index, &journal) ==
           ESP_ERR_INVALID_STATE);
    assert(access(data_path, F_OK) != 0 && access(index_path, F_OK) != 0);
    assert(access(journal_path, F_OK) == 0);
    assert(claw_memory_session_gen_delete_artifacts(data_path, &deleted) == ESP_OK);
    assert(access(journal_path, F_OK) != 0);
    assert(live_allocations == 0);
    puts("round journals are removed with their pair/generation and block empty recreation: PASS");
}

static void generation_commit_and_append(void)
{
    reset_faults();
    fixture(FIX_COMPACT);
    assert(execute(OP_COMPACT) == ESP_OK);
    /* The legacy pair is only removed after the commit marker verifies. */
    assert(access(data_path, F_OK) == -1 && access(index_path, F_OK) == -1);

    claw_memory_session_pair_t first = {0};
    assert(claw_memory_session_pair_resolve(data_path, &first) == ESP_OK);
    assert(first.generation == 1);
    assert(strstr(first.data_path, ".g1") != NULL);
    assert(strstr(first.idx_path, ".g1.idx") != NULL);
    assert_pair_valid(&first);

    char *json = NULL;
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    cJSON *array = cJSON_Parse(json);
    assert(cJSON_GetArraySize(array) == 6);
    cJSON_Delete(array);
    fault_free(json);

    /* New records are appended to the active generation, not to legacy. */
    append_json_record(CLAW_CORE_CONTEXT_RECORD_USER,
                       "{\"role\":\"user\",\"content\":\"turn two\"}");
    char *big_tool = large_assistant_tool_json(160U * 1024U);
    append_json_record(CLAW_CORE_CONTEXT_RECORD_ASSISTANT_TOOL, big_tool);
    free(big_tool);
    append_json_record(CLAW_CORE_CONTEXT_RECORD_TOOL_RESULT,
                       "[{\"role\":\"tool\",\"tool_call_id\":\"call-big\","
                       "\"content\":\"r2\"}]");
    append_json_record(CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL,
                       "{\"role\":\"assistant\",\"content\":\"f2\"}");
    append_json_record(CLAW_CORE_CONTEXT_RECORD_USER,
                       "{\"role\":\"user\",\"content\":\"turn three\"}");
    append_json_record(CLAW_CORE_CONTEXT_RECORD_ASSISTANT_TOOL,
                       "{\"role\":\"assistant\",\"content\":\"t3\","
                       "\"tool_calls\":[{\"id\":\"call-t3\",\"type\":\"function\","
                       "\"function\":{\"name\":\"t3\",\"arguments\":\"{}\"}}]}");
    append_json_record(CLAW_CORE_CONTEXT_RECORD_TOOL_RESULT,
                       "[{\"role\":\"tool\",\"tool_call_id\":\"call-t3\","
                       "\"content\":\"r3\"}]");
    append_json_record(CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL,
                       "{\"role\":\"assistant\",\"content\":\"f3\"}");

    assert(execute(OP_COMPACT) == ESP_OK);
    claw_memory_session_pair_t second = {0};
    assert(claw_memory_session_pair_resolve(data_path, &second) == ESP_OK);
    assert(second.generation == 2);
    assert_pair_valid(&second);
    /* The superseded generation is removed after the new marker verifies. */
    assert(access(first.data_path, F_OK) == -1);
    assert(access(first.idx_path, F_OK) == -1);

    json = NULL;
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    array = cJSON_Parse(json);
    /* Two complete turns plus the two recent tool turns' surviving summaries. */
    assert(cJSON_GetArraySize(array) == 10);
    assert(strstr(json, "\"f2\"") && strstr(json, "\"f3\""));
    assert(strstr(json, "xxxxxxxx") == NULL);
    cJSON_Delete(array);
    fault_free(json);

    claw_memory_session_pair_free(&first);
    claw_memory_session_pair_free(&second);
    assert(live_allocations == 0);
    puts("generation commit, append redirect and second compaction: PASS");
}

static void unindexed_tail_preserved(void)
{
    static const char tail[] = "TAIL-BYTES-WITHOUT-INDEX\n";

    reset_faults();
    fixture(FIX_COMPACT);
    FILE *data = fopen(data_path, "ab");
    assert(data);
    assert(fwrite(tail, 1, sizeof(tail) - 1, data) == sizeof(tail) - 1);
    assert(fclose(data) == 0);

    assert(execute(OP_COMPACT) == ESP_OK);
    claw_memory_session_pair_t pair = {0};
    assert(claw_memory_session_pair_resolve(data_path, &pair) == ESP_OK);
    assert(pair.generation == 1);
    assert_pair_valid(&pair);
    snapshot_t generation = snapshot(pair.data_path);
    assert(generation.length >= sizeof(tail) - 1);
    assert(memcmp(generation.bytes + generation.length - (sizeof(tail) - 1),
                  tail,
                  sizeof(tail) - 1) == 0);
    free(generation.bytes);

    char *json = NULL;
    assert(session_load_json_unlocked("case", &json) == ESP_OK);
    cJSON *array = cJSON_Parse(json);
    assert(cJSON_GetArraySize(array) == 6);
    cJSON_Delete(array);
    fault_free(json);
    claw_memory_session_pair_free(&pair);
    assert(live_allocations == 0);
    puts("unindexed tail bytes preserved without fabricated index entries: PASS");
}

static void marked_generation_fails_closed(void)
{
    char *json = NULL;

    /* Corrupt commit marker: readers must not fall back to deleted legacy. */
    reset_faults();
    fixture(FIX_COMPACT);
    assert(execute(OP_COMPACT) == ESP_OK);
    claw_memory_session_pair_t pair = {0};
    assert(claw_memory_session_pair_resolve(data_path, &pair) == ESP_OK);
    snapshot_t data = snapshot(pair.data_path), index = snapshot(pair.idx_path);
    char marker[600];
    assert(snprintf(marker, sizeof(marker), "%s.gen1", data_path) > 0);
    FILE *file = fopen(marker, "wb");
    assert(file);
    assert(fwrite("bad", 1, 3, file) == 3);
    assert(fclose(file) == 0);
    assert(session_load_json_unlocked("case", &json) != ESP_OK && json == NULL);
    unchanged(pair.data_path, &data);
    unchanged(pair.idx_path, &index);
    free(data.bytes);
    free(index.bytes);
    claw_memory_session_pair_free(&pair);

    /* Wrong generation size: fail closed with artifacts retained. */
    reset_faults();
    fixture(FIX_COMPACT);
    assert(execute(OP_COMPACT) == ESP_OK);
    assert(claw_memory_session_pair_resolve(data_path, &pair) == ESP_OK);
    file = fopen(pair.data_path, "r+b");
    assert(file);
    assert(ftruncate(fileno(file), 0) == 0);
    assert(fclose(file) == 0);
    assert(session_load_json_unlocked("case", &json) != ESP_OK && json == NULL);
    assert(access(pair.data_path, F_OK) == 0 && access(pair.idx_path, F_OK) == 0);
    claw_memory_session_pair_free(&pair);

    /* Missing marked generation data: fail closed, idx retained. */
    reset_faults();
    fixture(FIX_COMPACT);
    assert(execute(OP_COMPACT) == ESP_OK);
    assert(claw_memory_session_pair_resolve(data_path, &pair) == ESP_OK);
    assert(unlink(pair.data_path) == 0);
    assert(session_load_json_unlocked("case", &json) != ESP_OK && json == NULL);
    assert(access(pair.idx_path, F_OK) == 0);
    claw_memory_session_pair_free(&pair);
    assert(live_allocations == 0);
    puts("invalid, resized and missing marked generations fail closed: PASS");
}

static void compaction_failure_windows(void)
{
    reset_faults();
    fixture(FIX_COMPACT);
    measurement_reset();
    assert(execute(OP_COMPACT) == ESP_OK);
    size_t totals[IO_COUNT];
    memcpy(totals, io_calls, sizeof(totals));

    for (enum io_kind kind = IO_STAT; kind < IO_COUNT; kind++) {
        for (size_t failure = 1; failure <= totals[kind]; failure++) {
            reset_faults();
            fixture(FIX_COMPACT);
            measurement_reset();
            fail_io_kind = kind;
            fail_io_at = failure;
            (void)execute(OP_COMPACT);
            assert(live_allocations == 0);

            /* Whatever the injected outcome, the selected pair must parse. */
            reset_faults();
            claw_memory_session_pair_t pair = {0};
            assert(claw_memory_session_pair_resolve(data_path, &pair) == ESP_OK);
            assert_pair_valid(&pair);
            claw_memory_session_pair_free(&pair);
        }
    }
    assert(live_allocations == 0);
    puts("every compaction I/O interruption leaves a coherent active pair: PASS");
}

static void bounded_context_semantics(void)
{
    for (enum fixture_kind kind = FIX_RECENT_OMIT; kind <= FIX_JSON_LIMIT_OVER; kind++) {
        reset_faults(); fixture(kind);
        snapshot_t data = snapshot(data_path), index = snapshot(index_path);
        char *json = NULL;
        esp_err_t err = claw_memory_history_recent_json("case", 1, &json);
        if (kind == FIX_OVERSIZED_TURN || kind == FIX_JSON_LIMIT_OVER) {
            assert(err == ESP_ERR_INVALID_SIZE && json == NULL);
        } else {
            assert(err == ESP_OK && json && strlen(json) <= 48U * 1024U);
            cJSON *array = cJSON_Parse(json);
            assert(cJSON_IsArray(array));
            if (kind == FIX_JSON_LIMIT_OK) {
                assert(strlen(json) == 48U * 1024U && cJSON_GetArraySize(array) == 2);
            } else if (kind == FIX_RECENT_OMIT) {
                assert(cJSON_GetArraySize(array) == 4);
                const char *first = cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(array, 0), "content"));
                const char *second = cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(array, 1), "content"));
                assert(strstr(first, "[Compacted earlier conversation]"));
                assert(strstr(second, "[Older conversation omitted:"));
            } else {
                assert(cJSON_GetArraySize(array) == (kind == FIX_TOOL_TURN ? 5 : 4));
                assert(strstr(json, "[Older conversation omitted:") && !strstr(json, "OLD_USER"));
                assert(strstr(json, "NEW_USER") && strstr(json, "NEW_FINAL"));
                if (kind == FIX_TOOL_TURN) assert(strstr(json, "NEW_CALL") && strstr(json, "NEW_RESULT"));
                else assert(strstr(json, "FOLLOWUP"));
            }
            cJSON_Delete(array); fault_free(json);
        }
        assert(live_allocations == 0);
        unchanged(data_path, &data); unchanged(index_path, &index);
        free(data.bytes); free(index.bytes);
    }
    /* Legacy coverage at an assistant final or past EOF must not hide a turn. */
    for (size_t skip = 1; skip <= 3; skip++) {
        reset_faults(); fixture(FIX_SMALL);
        compact_skip = skip;
        compact_summary = "Invalid coverage";
        char *json = NULL;
        assert(claw_memory_history_recent_json("case", 1, &json) == ESP_OK);
        cJSON *array = cJSON_Parse(json);
        assert(cJSON_GetArraySize(array) == 2 && !strstr(json, "Invalid coverage"));
        assert(strstr(json, "first user") && strstr(json, "first final"));
        cJSON_Delete(array); fault_free(json);
        assert(live_allocations == 0);
    }
    puts("whole-turn context, summary coverage and exact serialized byte cap: PASS");
}

int main(void)
{
    char directory[] = "/tmp/esp-claw-session-safety-XXXXXX";
    assert(mkdtemp(directory));
    snprintf(s_memory.session_root_dir, sizeof(s_memory.session_root_dir), "%s", directory);
    s_memory.initialized = s_memory.history_lock = true;
    s_memory.max_message_chars = CLAW_MEMORY_DEFAULT_MAX_MESSAGE_CHARS;
    s_memory.backend_format = CLAW_MEMORY_BACKEND_FORMAT_OPENAI;
    cJSON_Hooks hooks = { .malloc_fn = fault_malloc, .free_fn = fault_free };
    cJSON_InitHooks(&hooks);
    char *path = claw_memory_session_path_dup("case");
    assert(path);
    snprintf(data_path, sizeof(data_path), "%s", path);
    snprintf(index_path, sizeof(index_path), "%s.idx", path);
    fault_free(path);
    journal_paths_init();

    for (enum operation operation = OP_READ; operation <= OP_RECENT; operation++) {
        allocation_failures(operation);
    }
    io_failures(OP_READ);
    io_failures(OP_APPEND_OPEN);
    io_failures(OP_COMPACT);
    corrupt_or_missing();
    initial_creation();
    successful_semantics();
    tool_round_transaction_semantics();
    tool_round_transaction_fault_windows();
    persist_batch_uses_transaction();
    text_batch_transaction_semantics();
    text_batch_transaction_fault_windows();
    text_batch_crash_visibility();
    text_batch_journal_kind_and_retention();
    text_batch_persist_callback_fault_windows();
    interrupted_round_recovery();
    legacy_dangling_round_quarantine();
    torn_index_tail_recovery();
    journal_artifact_cleanup();
    generation_commit_and_append();
    unindexed_tail_preserved();
    marked_generation_fails_closed();
    compaction_failure_windows();
    bounded_context_semantics();
    reset_faults(); fixture_clear();
    assert(rmdir(directory) == 0);
    printf("Session memory safety: PASS; %zu byte-identity assertions; no live tracked allocations.\n", assertions);
    return 0;
}
