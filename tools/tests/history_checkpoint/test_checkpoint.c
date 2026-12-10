/* SPDX-License-Identifier: Apache-2.0 */
#include "claw_history_checkpoint.h"
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <openssl/sha.h>

#define ENTRY_COUNT 9U
#define SLOT_PATH_SIZE 256U
#define RECORD_BYTES 3U
#define FOUR_RECORDS (4U * RECORD_BYTES)
#define CHECKPOINT_HEADER_BYTES 52U
#define READ_PROBE_SLACK (8U * 1024U)
/* load verifies both alternating slots to keep the MEM-02 fail-closed rule,
 * so its worst case is two bounded windows plus the two small slot files. */
#define LOAD_READ_BOUND (2U * CLAW_CHECKPOINT_MAX_WINDOW_BYTES + READ_PROBE_SLACK)
#define TURN_BYTES 4096U
#define TURN_RECORDS 2U
#define DELTA_BYTES (24U * 1024U)

/* The runner compiles the production checkpoint module with
 * -Dfread=claw_test_fread_count. A normal compile leaves the counter at zero,
 * so these helpers never change codec behaviour. */
static size_t s_probe_bytes;
size_t claw_test_fread_count(void *ptr, size_t size, size_t count, FILE *stream);
size_t claw_test_fread_bytes(void);
size_t claw_test_fread_count(void *ptr, size_t size, size_t count, FILE *stream)
{
    size_t read = fread(ptr, size, count, stream);
    s_probe_bytes += read * size;
    return read;
}
size_t claw_test_fread_bytes(void)
{
    return s_probe_bytes;
}
static void probe_reset(void)
{
    s_probe_bytes = 0;
}

static bool probe_enabled(void)
{
#if defined(CLAW_TEST_IO_PROBE)
    return true;
#else
    return false;
#endif
}

static void fill_entries(FILE *f, claw_memory_session_index_entry_t entries[ENTRY_COUNT])
{
    static const uint8_t types[ENTRY_COUNT] = {1,3,4,2,1,1,2,1,2};
    for (size_t i = 0; i < ENTRY_COUNT; ++i) {
        entries[i].offset = (uint32_t)ftell(f);
        entries[i].length = RECORD_BYTES;
        entries[i].record_type = types[i];
        entries[i].backend_format = 1;
        assert(fprintf(f, "%02u\n", (unsigned)i) == (int)RECORD_BYTES);
    }
    assert(fflush(f) == 0);
}

static void fixture_new(char path[64], FILE **out,
                        claw_memory_session_index_entry_t entries[ENTRY_COUNT])
{
    strcpy(path, "/tmp/claw-checkpoint-fault-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    *out = fdopen(fd, "w+b");
    assert(*out);
    memset(entries, 0, sizeof(*entries) * ENTRY_COUNT);
    fill_entries(*out, entries);
}

static void slot_path_for(char out[SLOT_PATH_SIZE], const char *base, int slot)
{
    int n = snprintf(out, SLOT_PATH_SIZE, "%s.sum%d", base, slot);
    assert(n > 0 && (size_t)n < SLOT_PATH_SIZE);
}

/* A directory opens but fails every read: slot-local read error. */
static void inject_read_error(const char *base, int slot)
{
    char path[SLOT_PATH_SIZE];
    slot_path_for(path, base, slot);
    (void)unlink(path);
    assert(mkdir(path, 0700) == 0);
}

/* A self-referential symlink fails to open with ELOOP: slot-local open error. */
static void inject_open_error(const char *base, int slot)
{
    char path[SLOT_PATH_SIZE];
    slot_path_for(path, base, slot);
    (void)unlink(path);
    assert(symlink(path, path) == 0);
}

static void remove_slot(const char *base, int slot)
{
    char path[SLOT_PATH_SIZE];
    slot_path_for(path, base, slot);
    if (unlink(path) == 0) return;
    assert(rmdir(path) == 0 || errno == ENOENT);
}

static void fixture_destroy(FILE *f, const char *base)
{
    remove_slot(base, 0);
    remove_slot(base, 1);
    fclose(f);
    assert(unlink(base) == 0);
}

static void copy_file(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb");
    assert(in);
    FILE *out = fopen(to, "wb");
    assert(out);
    char buffer[128];
    size_t n;
    while ((n = fread(buffer, 1, sizeof(buffer), in)) != 0)
        assert(fwrite(buffer, 1, n, out) == n);
    assert(!ferror(in));
    assert(fclose(in) == 0);
    assert(fclose(out) == 0);
}

/* Slot 0: revision 1, covered 4. Slot 1: revision 2, covered 7. */
static void make_two_slots(const char *base, FILE *f,
                           claw_memory_session_index_entry_t entries[ENTRY_COUNT])
{
    claw_history_checkpoint_t state;
    unsigned char hash[32];
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == 0 && state.slot == -1);
    assert(claw_checkpoint_hash_range(f, entries, 0, 4, hash));
    assert(claw_checkpoint_save(base, &state, 0, 4, hash, "four records"));
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == 1 &&
           state.slot == 0 && state.covered == 4 && state.base == 0 && state.revision == 1);
    assert(claw_checkpoint_hash_range(f, entries, 0, 7, hash));
    assert(claw_checkpoint_save(base, &state, 0, 7, hash, "seven records"));
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == 1 &&
           state.slot == 1 && state.covered == 7 && state.base == 0 && state.revision == 2);
}

/* Slot 0: revision 2, covered 7. Slot 1: revision 1, covered 4. */
static void make_reversed_two_slots(const char *base, FILE *f,
                                    claw_memory_session_index_entry_t entries[ENTRY_COUNT])
{
    claw_history_checkpoint_t state;
    unsigned char hash[32];
    char slot0[SLOT_PATH_SIZE], slot1[SLOT_PATH_SIZE];
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == 0 && state.slot == -1);
    assert(claw_checkpoint_hash_range(f, entries, 0, 4, hash));
    assert(claw_checkpoint_save(base, &state, 0, 4, hash, "four records"));
    slot_path_for(slot0, base, 0);
    slot_path_for(slot1, base, 1);
    copy_file(slot0, slot1);
    assert(unlink(slot0) == 0);
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == 1 &&
           state.slot == 1 && state.covered == 4 && state.revision == 1);
    assert(claw_checkpoint_hash_range(f, entries, 0, 7, hash));
    assert(claw_checkpoint_save(base, &state, 0, 7, hash, "seven records"));
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == 1 &&
           state.slot == 0 && state.covered == 7 && state.revision == 2);
}

static void test_slot_local_failures(void)
{
    claw_memory_session_index_entry_t entries[ENTRY_COUNT];
    claw_history_checkpoint_t state;
    char base[64];
    FILE *f;

    /* Read error on the newer slot must not discard the verified older slot. */
    fixture_new(base, &f, entries);
    make_two_slots(base, f, entries);
    inject_read_error(base, 1);
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == 1 &&
           state.slot == 0 && state.covered == 4 && state.revision == 1 &&
           strcmp(state.text, "four records") == 0);
    fixture_destroy(f, base);

    /* Open error on the older slot must not prevent using the newer slot. */
    fixture_new(base, &f, entries);
    make_two_slots(base, f, entries);
    inject_open_error(base, 0);
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == 1 &&
           state.slot == 1 && state.covered == 7 && state.revision == 2 &&
           strcmp(state.text, "seven records") == 0);
    fixture_destroy(f, base);

    /* Both error kinds, each injected on each slot. */
    fixture_new(base, &f, entries);
    make_two_slots(base, f, entries);
    inject_open_error(base, 1);
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == 1 &&
           state.slot == 0 && state.covered == 4);
    fixture_destroy(f, base);

    fixture_new(base, &f, entries);
    make_two_slots(base, f, entries);
    inject_read_error(base, 0);
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == 1 &&
           state.slot == 1 && state.covered == 7);
    fixture_destroy(f, base);

    /* Both slots unreadable and no verified checkpoint: fail closed. */
    fixture_new(base, &f, entries);
    make_two_slots(base, f, entries);
    inject_read_error(base, 0);
    inject_open_error(base, 1);
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == -1 &&
           state.slot == -1 && state.covered == 0 && state.revision == 0);
    fixture_destroy(f, base);

    /* An unreadable slot with no fallback must not look like "no checkpoint". */
    fixture_new(base, &f, entries);
    inject_read_error(base, 0);
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == -1 &&
           state.slot == -1);
    fixture_destroy(f, base);
}

static void test_shared_history_failure(void)
{
    claw_memory_session_index_entry_t entries[ENTRY_COUNT];
    claw_history_checkpoint_t state;
    char base[64];
    FILE *f;

    /* Slot 0 verifies first, then slot 1's shared prefix read fails: the
     * already verified candidate must still fail closed. */
    fixture_new(base, &f, entries);
    make_two_slots(base, f, entries);
    assert(truncate(base, FOUR_RECORDS) == 0);
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == -1 &&
           state.slot == -1 && state.covered == 0 && state.revision == 0);
    fixture_destroy(f, base);

    /* Shared failure on the first verified slot also fails closed. */
    fixture_new(base, &f, entries);
    make_reversed_two_slots(base, f, entries);
    assert(truncate(base, FOUR_RECORDS) == 0);
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == -1 &&
           state.slot == -1 && state.covered == 0 && state.revision == 0);
    fixture_destroy(f, base);
}

static void test_plan_selection(void)
{
    char path[] = "/tmp/claw-checkpoint-plan-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w+b");
    assert(f);
    claw_memory_session_index_entry_t entries[ENTRY_COUNT];
    memset(entries, 0, sizeof(entries));
    fill_entries(f, entries);
    claw_checkpoint_plan_t plan;

    claw_checkpoint_plan(entries, ENTRY_COUNT, 0, 0, 2, 100, 100, &plan);
    assert(plan.status == CLAW_CHECKPOINT_PLAN_ADVANCE && plan.covered == 7 &&
           plan.base == 0 && plan.delta_bytes == 21 && plan.window_bytes == 21);
    claw_checkpoint_plan(entries, ENTRY_COUNT, 0, 0, 2, 12, 100, &plan);
    assert(plan.status == CLAW_CHECKPOINT_PLAN_ADVANCE && plan.covered == 4 &&
           plan.window_bytes == 12);
    claw_checkpoint_plan(entries, ENTRY_COUNT, 0, 0, 2, 11, 100, &plan);
    assert(plan.status == CLAW_CHECKPOINT_PLAN_BOUNDED && plan.covered == 0);
    claw_checkpoint_plan(entries, ENTRY_COUNT, 0, 4, 2, 100, 100, &plan);
    assert(plan.status == CLAW_CHECKPOINT_PLAN_ADVANCE && plan.covered == 7);
    claw_checkpoint_plan(entries, ENTRY_COUNT, 0, 5, 2, 100, 100, &plan);
    assert(plan.status == CLAW_CHECKPOINT_PLAN_INVALID);
    claw_checkpoint_plan(entries, ENTRY_COUNT, 0, 0, 99, 100, 100, &plan);
    assert(plan.status == CLAW_CHECKPOINT_PLAN_NONE);
    claw_checkpoint_plan(entries, ENTRY_COUNT, 0, 0, 2, 100, 12, &plan);
    assert(plan.status == CLAW_CHECKPOINT_PLAN_ADVANCE && plan.covered == 4 &&
           plan.window_bytes == 12);
    claw_checkpoint_plan(entries, ENTRY_COUNT, 0, 0, 2, 100, 9, &plan);
    assert(plan.status == CLAW_CHECKPOINT_PLAN_BOUNDED);
    /* An already oversized window is not silently re-used. */
    claw_checkpoint_plan(entries, ENTRY_COUNT, 0, 7, 1, 100, 20, &plan);
    assert(plan.status == CLAW_CHECKPOINT_PLAN_INVALID);
    /* Coverage must start at a user-message turn boundary. */
    entries[0].record_type = 3;
    claw_checkpoint_plan(entries, ENTRY_COUNT, 0, 0, 2, 100, 100, &plan);
    assert(plan.status == CLAW_CHECKPOINT_PLAN_INVALID);
    fclose(f);
    unlink(path);
}

static void test_hash_roundtrip(void)
{
    char path[] = "/tmp/claw-checkpoint-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w+b");
    assert(f);
    claw_memory_session_index_entry_t entries[ENTRY_COUNT];
    memset(entries, 0, sizeof(entries));
    fill_entries(f, entries);
    assert(claw_checkpoint_text_valid("Summary: \320\220\320\221"));
    assert(!claw_checkpoint_text_valid(" \n\t"));
    assert(!claw_checkpoint_text_valid("\300\257"));
    assert(!claw_checkpoint_text_valid("\355\240\200"));
    assert(!claw_checkpoint_text_valid("\360\237"));
    unsigned char hash[32], ranged[32], full[32];
    assert(!claw_checkpoint_hash_range(f, entries, 4, 4, hash));
    assert(!claw_checkpoint_hash_range(f, entries, 5, 4, hash));
    assert(claw_checkpoint_hash_range(f, entries, 0, 4, full));
    assert(claw_checkpoint_hash_range(f, entries, 4, 7, ranged));
    assert(memcmp(full, ranged, sizeof(full)) != 0);

    claw_history_checkpoint_t state;
    assert(claw_checkpoint_load(path, f, entries, ENTRY_COUNT, &state) == 0 && state.slot == -1);
    assert(claw_checkpoint_hash_range(f, entries, 0, 4, hash));
    assert(claw_checkpoint_save(path, &state, 0, 4, hash, "first summary"));
    assert(claw_checkpoint_load(path, f, entries, ENTRY_COUNT, &state) == 1 &&
           state.slot == 0 && state.covered == 4 && state.base == 0 && state.revision == 1);
    assert(strcmp(state.text, "first summary") == 0);
    assert(claw_checkpoint_hash_range(f, entries, 0, 7, hash));
    assert(claw_checkpoint_save(path, &state, 0, 7, hash, "incremental summary"));
    assert(claw_checkpoint_load(path, f, entries, ENTRY_COUNT, &state) == 1 &&
           state.slot == 1 && state.covered == 7 && state.revision == 2);
    assert(strcmp(state.text, "incremental summary") == 0);

    char slot[256];
    snprintf(slot, sizeof(slot), "%s.sum1", path);
    FILE *bad = fopen(slot, "r+b");
    assert(bad);
    assert(fseek(bad, CHECKPOINT_HEADER_BYTES, SEEK_SET) == 0 &&
           fputc('X', bad) != EOF && fclose(bad) == 0);
    assert(claw_checkpoint_load(path, f, entries, ENTRY_COUNT, &state) == 1 && state.covered == 4);
    assert(claw_checkpoint_save(path, &state, 0, 7, hash, "incremental summary"));
    assert(claw_checkpoint_load(path, f, entries, ENTRY_COUNT, &state) == 1 && state.covered == 7);
    assert(truncate(slot, CHECKPOINT_HEADER_BYTES + 3) == 0);
    assert(claw_checkpoint_load(path, f, entries, ENTRY_COUNT, &state) == 1 && state.covered == 4);
    assert(claw_checkpoint_save(path, &state, 0, 7, hash, "incremental summary"));
    /* A change inside the verified window invalidates both slots. */
    assert(fseek(f, entries[5].offset, SEEK_SET) == 0 && fputc('8', f) != EOF && fflush(f) == 0);
    assert(claw_checkpoint_load(path, f, entries, ENTRY_COUNT, &state) == 1 && state.covered == 4);
    assert(fseek(f, 0, SEEK_SET) == 0 && fputc('8', f) != EOF && fflush(f) == 0);
    assert(claw_checkpoint_load(path, f, entries, ENTRY_COUNT, &state) == 0 && state.covered == 0);
    assert(claw_checkpoint_clear(path));
    assert(claw_checkpoint_load(path, f, entries, ENTRY_COUNT, &state) == 0);
    assert(claw_checkpoint_hash_range(f, entries, 0, 4, hash));
    assert(claw_checkpoint_save(path, &state, 0, 4, hash, "replacement"));
    entries[0].backend_format = 2;
    assert(claw_checkpoint_load(path, f, entries, ENTRY_COUNT, &state) == 0);
    assert(claw_checkpoint_clear(path));
    entries[0].backend_format = 1;

    /* The initial save must anchor at history start; base may only advance
     * with a later, explicit rebase. */
    claw_history_checkpoint_t zero = {0};
    zero.slot = -1;
    assert(claw_checkpoint_hash_range(f, entries, 0, 4, hash));
    assert(!claw_checkpoint_save(path, &zero, 2, 4, hash, "invalid"));
    assert(claw_checkpoint_save(path, &zero, 0, 4, hash, "anchored"));
    assert(claw_checkpoint_load(path, f, entries, ENTRY_COUNT, &state) == 1);
    assert(!claw_checkpoint_save(path, &state, 0, state.covered, hash, "not advanced"));
    fclose(f);
    unlink(path);
}

static void put32(unsigned char *p, uint32_t n)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = (unsigned char)(n >> (8U * i));
}

static void legacy_digest(const void *header, size_t header_size,
                          const char *text, unsigned char out[32])
{
    SHA256_CTX ctx;
    assert(SHA256_Init(&ctx) == 1);
    assert(SHA256_Update(&ctx, header, header_size) == 1);
    assert(SHA256_Update(&ctx, text, strlen(text)) == 1);
    assert(SHA256_Final(out, &ctx) == 1);
}

/* Write the pre-MEM-01 CSM2 slot layout (48-byte header, no window base). */
static void write_legacy_slot(const char *path, uint32_t revision, uint32_t covered,
                              const unsigned char hash[32], const char *text)
{
    unsigned char header[48], digest[32];
    size_t len = strlen(text);
    memcpy(header, "CSM2", 4);
    put32(header + 4, revision);
    put32(header + 8, covered);
    put32(header + 12, (uint32_t)len);
    memcpy(header + 16, hash, 32);
    legacy_digest(header, sizeof(header), text, digest);
    FILE *f = fopen(path, "wb");
    assert(f);
    assert(fwrite(header, 1, sizeof(header), f) == sizeof(header));
    assert(fwrite(text, 1, len, f) == len);
    assert(fwrite(digest, 1, sizeof(digest), f) == sizeof(digest));
    assert(fclose(f) == 0);
}

static void test_legacy_slot_compatibility(void)
{
    claw_memory_session_index_entry_t entries[ENTRY_COUNT];
    claw_history_checkpoint_t state;
    unsigned char hash[32];
    char base[64], slot0[SLOT_PATH_SIZE], slot1[SLOT_PATH_SIZE];
    FILE *f;

    fixture_new(base, &f, entries);
    slot_path_for(slot0, base, 0);
    slot_path_for(slot1, base, 1);
    assert(claw_checkpoint_hash_range(f, entries, 0, 4, hash));
    write_legacy_slot(slot0, 5, 4, hash, "legacy summary");
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == 1);
    assert(state.revision == 5 && state.covered == 4 && state.base == 0 &&
           state.slot == 0 && strcmp(state.text, "legacy summary") == 0);
    assert(claw_checkpoint_hash_range(f, entries, 0, 7, hash));
    assert(claw_checkpoint_save(base, &state, 0, 7, hash, "new summary"));
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == 1 &&
           state.revision == 6 && state.covered == 7 && state.base == 0 && state.slot == 1);
    char magic[4];
    FILE *written = fopen(slot1, "rb");
    assert(written);
    assert(fread(magic, 1, sizeof(magic), written) == sizeof(magic));
    assert(memcmp(magic, "CSM3", 4) == 0);
    assert(fclose(written) == 0);

    /* A corrupt legacy digest is stale, not a shared-history failure. */
    remove_slot(base, 1);
    FILE *corrupt = fopen(slot0, "r+b");
    assert(corrupt);
    assert(fseek(corrupt, 20, SEEK_SET) == 0 && fputc('Z', corrupt) != EOF);
    assert(fclose(corrupt) == 0);
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == 0);
    fixture_destroy(f, base);
}

typedef struct {
    char dir[64];
    char base[256];
    char data_path[260];
    FILE *file;
    claw_memory_session_index_entry_t *entries;
    size_t count;
    size_t capacity;
} bound_fixture_t;

static void bound_fixture_init(bound_fixture_t *fx, bool generation, size_t capacity)
{
    char template[] = "/tmp/claw-checkpoint-bound-XXXXXX";
    char *dir = mkdtemp(template);
    assert(dir);
    snprintf(fx->dir, sizeof(fx->dir), "%s", dir);
    snprintf(fx->base, sizeof(fx->base), "%s/s_bounds.log", fx->dir);
    if (generation) {
        snprintf(fx->data_path, sizeof(fx->data_path), "%s.g1", fx->base);
    } else {
        snprintf(fx->data_path, sizeof(fx->data_path), "%s", fx->base);
    }
    fx->file = fopen(fx->data_path, "w+b");
    assert(fx->file);
    fx->entries = calloc(capacity, sizeof(*fx->entries));
    assert(fx->entries);
    fx->count = 0;
    fx->capacity = capacity;
}

static void bound_fixture_add(bound_fixture_t *fx, uint8_t type, size_t length)
{
    assert(length >= 2 && fx->count < fx->capacity);
    char *record = malloc(length);
    assert(record);
    for (size_t i = 0; i + 1 < length; ++i) {
        record[i] = (char)('a' + (char)((fx->count * 7U + i) % 26U));
    }
    record[length - 1] = '\n';
    long offset = ftell(fx->file);
    assert(offset >= 0 && fwrite(record, 1, length, fx->file) == length);
    claw_memory_session_index_entry_t *entry = &fx->entries[fx->count++];
    entry->offset = (uint32_t)offset;
    entry->length = (uint32_t)length;
    entry->record_type = type;
    entry->backend_format = 1;
    free(record);
}

static void bound_fixture_turn(bound_fixture_t *fx, size_t turn_bytes)
{
    assert(turn_bytes >= 4 && turn_bytes % 2U == 0);
    bound_fixture_add(fx, 1, turn_bytes / 2U);
    bound_fixture_add(fx, 2, turn_bytes / 2U);
}

static void bound_fixture_teardown(bound_fixture_t *fx)
{
    if (fx->file) fclose(fx->file);
    remove_slot(fx->base, 0);
    remove_slot(fx->base, 1);
    (void)unlink(fx->data_path);
    (void)unlink(fx->base);
    free(fx->entries);
    assert(rmdir(fx->dir) == 0);
}

static void bound_save_and_reload(bound_fixture_t *fx, claw_history_checkpoint_t *state,
                                  size_t base, size_t covered, const char *text)
{
    unsigned char hash[32];
    assert(claw_checkpoint_hash_range(fx->file, fx->entries, base, covered, hash));
    assert(claw_checkpoint_save(fx->base, state, base, covered, hash, text));
    assert(claw_checkpoint_load(fx->base, fx->file, fx->entries, fx->count, state) == 1);
    assert(state->base == base && state->covered == covered);
}

static void test_window_below_and_at_ceiling(void)
{
    const size_t turns = 130; /* 130 * 4096 = 532480 bytes, above the ceiling. */
    bound_fixture_t fx;
    bound_fixture_init(&fx, false, turns * TURN_RECORDS);
    for (size_t i = 0; i < turns; ++i) bound_fixture_turn(&fx, TURN_BYTES);
    claw_history_checkpoint_t state = {0};
    state.slot = -1;
    assert(claw_checkpoint_load(fx.base, fx.file, fx.entries, fx.count, &state) == 0);

    /* 122 turns = 499712 bytes, below the ceiling with one turn of headroom. */
    bound_save_and_reload(&fx, &state, 0, 122U * TURN_RECORDS, "below ceiling");
    claw_checkpoint_plan_t plan;
    claw_checkpoint_plan(fx.entries, fx.count, state.base, state.covered, 1,
                         TURN_BYTES, CLAW_CHECKPOINT_MAX_WINDOW_BYTES, &plan);
    assert(plan.status == CLAW_CHECKPOINT_PLAN_ADVANCE && plan.base == 0);
    assert(plan.covered == state.covered + TURN_RECORDS);
    assert(plan.window_bytes == 123U * TURN_BYTES);
    assert(plan.delta_bytes == TURN_BYTES);

    /* 128 turns = exactly the 512 KiB ceiling: no room for another turn, so
     * the window must be rebased at a complete-turn boundary, not rejected. */
    bound_save_and_reload(&fx, &state, 0, 128U * TURN_RECORDS, "at ceiling");
    probe_reset();
    assert(claw_checkpoint_load(fx.base, fx.file, fx.entries, fx.count, &state) == 1);
    size_t load_bytes = claw_test_fread_bytes();
    if (probe_enabled()) assert(load_bytes <= LOAD_READ_BOUND);
    claw_checkpoint_plan(fx.entries, fx.count, state.base, state.covered, 1,
                         TURN_BYTES, CLAW_CHECKPOINT_MAX_WINDOW_BYTES, &plan);
    assert(plan.status == CLAW_CHECKPOINT_PLAN_REBASE);
    assert(plan.base == 128U); /* half the ceiling, 64 turns */
    assert(plan.covered == 128U * TURN_RECORDS + TURN_RECORDS);
    assert(plan.window_bytes == CLAW_CHECKPOINT_MAX_WINDOW_BYTES / 2U + TURN_BYTES);
    assert(plan.delta_bytes == TURN_BYTES);
    bound_save_and_reload(&fx, &state, plan.base, plan.covered, "rebased");

    size_t hash_bytes;
    probe_reset();
    unsigned char hash[32];
    assert(claw_checkpoint_hash_range(fx.file, fx.entries, state.base, state.covered, hash));
    hash_bytes = claw_test_fread_bytes();
    if (probe_enabled()) assert(hash_bytes == plan.window_bytes);

    /* Changing a record before the rebased window is outside the bounded
     * verification scope; the newest slot remains usable. */
    assert(fseek(fx.file, (long)fx.entries[10].offset, SEEK_SET) == 0);
    int original = fgetc(fx.file);
    assert(original != EOF);
    assert(fseek(fx.file, (long)fx.entries[10].offset, SEEK_SET) == 0 &&
           fputc('Q', fx.file) != EOF && fflush(fx.file) == 0);
    assert(claw_checkpoint_load(fx.base, fx.file, fx.entries, fx.count, &state) == 1 &&
           state.base == plan.base && state.covered == plan.covered);
    assert(fseek(fx.file, (long)fx.entries[10].offset, SEEK_SET) == 0 &&
           fputc(original, fx.file) != EOF && fflush(fx.file) == 0);

    /* A change inside the verified window invalidates both slots. */
    assert(fseek(fx.file, (long)fx.entries[200].offset + 1, SEEK_SET) == 0 &&
           fputc('Q', fx.file) != EOF && fflush(fx.file) == 0);
    assert(claw_checkpoint_load(fx.base, fx.file, fx.entries, fx.count, &state) == 0);
    bound_fixture_teardown(&fx);
    printf("bounded window: load read %u bytes at the ceiling (two slots, "
           "bound %u), hash read %u bytes\n",
           (unsigned)load_bytes, (unsigned)LOAD_READ_BOUND, (unsigned)hash_bytes);
}

static void test_repeated_advancement_above_ceiling(void)
{
    const size_t turns = 200; /* 819200 bytes, 1.56x the 512 KiB ceiling. */
    bound_fixture_t fx;
    bound_fixture_init(&fx, false, turns * TURN_RECORDS);
    for (size_t i = 0; i < turns; ++i) bound_fixture_turn(&fx, TURN_BYTES);
    claw_history_checkpoint_t state = {0};
    state.slot = -1;
    assert(claw_checkpoint_load(fx.base, fx.file, fx.entries, fx.count, &state) == 0);
    bound_save_and_reload(&fx, &state, 0, 128U * TURN_RECORDS, "ceiling anchor");

    /* The newest turn is retained unsummarized (keep=1), so coverage stops at
     * the start of the last turn. */
    const size_t end = (turns - 1U) * TURN_RECORDS;
    size_t steps = 0, rebases = 0, max_window = 0, max_load_read = 0, max_hash_read = 0;
    while (state.covered < end) {
        assert(++steps <= 64);
        claw_checkpoint_plan_t plan;
        claw_checkpoint_plan(fx.entries, fx.count, state.base, state.covered, 1,
                             DELTA_BYTES, CLAW_CHECKPOINT_MAX_WINDOW_BYTES, &plan);
        assert(plan.status == CLAW_CHECKPOINT_PLAN_ADVANCE ||
               plan.status == CLAW_CHECKPOINT_PLAN_REBASE);
        assert(plan.covered > state.covered);
        assert(plan.covered <= end);
        assert(plan.window_bytes <= CLAW_CHECKPOINT_MAX_WINDOW_BYTES);
        assert(plan.delta_bytes <= DELTA_BYTES);
        if (plan.status == CLAW_CHECKPOINT_PLAN_REBASE) {
            ++rebases;
            assert(plan.base > state.base);
        } else {
            assert(plan.base == state.base);
        }
        unsigned char hash[32];
        probe_reset();
        assert(claw_checkpoint_hash_range(fx.file, fx.entries, plan.base, plan.covered, hash));
        size_t hash_read = claw_test_fread_bytes();
        if (probe_enabled()) assert(hash_read == plan.window_bytes);
        assert(claw_checkpoint_save(fx.base, &state, plan.base, plan.covered, hash, "advancing"));
        probe_reset();
        assert(claw_checkpoint_load(fx.base, fx.file, fx.entries, fx.count, &state) == 1);
        size_t load_read = claw_test_fread_bytes();
        if (probe_enabled()) assert(load_read <= LOAD_READ_BOUND);
        if (plan.window_bytes > max_window) max_window = plan.window_bytes;
        if (load_read > max_load_read) max_load_read = load_read;
        if (hash_read > max_hash_read) max_hash_read = hash_read;
    }
    assert(state.covered == end);
    assert(rebases >= 2);
    printf("repeated advancement: %u steps, %u rebases, max window %u, "
           "max load read %u, max hash read %u\n",
           (unsigned)steps, (unsigned)rebases, (unsigned)max_window,
           (unsigned)max_load_read, (unsigned)max_hash_read);
    bound_fixture_teardown(&fx);
}

static void test_oversized_turn_is_bounded(void)
{
    bound_fixture_t fx;
    bound_fixture_init(&fx, false, 8);
    bound_fixture_turn(&fx, TURN_BYTES);
    bound_fixture_add(&fx, 1, DELTA_BYTES + 4096U);
    bound_fixture_add(&fx, 2, TURN_BYTES / 2U);
    bound_fixture_turn(&fx, TURN_BYTES);
    claw_history_checkpoint_t state = {0};
    state.slot = -1;
    assert(claw_checkpoint_load(fx.base, fx.file, fx.entries, fx.count, &state) == 0);
    bound_save_and_reload(&fx, &state, 0, TURN_RECORDS, "before oversized turn");

    claw_checkpoint_plan_t plan;
    claw_checkpoint_plan(fx.entries, fx.count, state.base, state.covered, 1,
                         DELTA_BYTES, CLAW_CHECKPOINT_MAX_WINDOW_BYTES, &plan);
    assert(plan.status == CLAW_CHECKPOINT_PLAN_BOUNDED);
    assert(plan.base == state.base && plan.covered == state.covered);
    assert(plan.delta_bytes == 0);
    /* The explicit bounded outcome wrote nothing: the prior checkpoint and
     * the whole raw history still load unchanged. */
    claw_history_checkpoint_t reloaded;
    assert(claw_checkpoint_load(fx.base, fx.file, fx.entries, fx.count, &reloaded) == 1);
    assert(reloaded.covered == state.covered && strcmp(reloaded.text, "before oversized turn") == 0);
    assert(fx.count == 6);
    bound_fixture_teardown(&fx);
}

static void test_generation_backed_path(void)
{
    const size_t turns = 140;
    bound_fixture_t fx;
    bound_fixture_init(&fx, true, turns * TURN_RECORDS);
    for (size_t i = 0; i < turns; ++i) bound_fixture_turn(&fx, TURN_BYTES);
    claw_history_checkpoint_t state = {0};
    state.slot = -1;
    assert(claw_checkpoint_load(fx.base, fx.file, fx.entries, fx.count, &state) == 0);
    const size_t end = (turns - 1U) * TURN_RECORDS;
    size_t steps = 0, rebases = 0, below_ceiling = 0, at_ceiling = 0;
    while (state.covered < end) {
        assert(++steps <= 64);
        claw_checkpoint_plan_t plan;
        claw_checkpoint_plan(fx.entries, fx.count, state.base, state.covered, 1,
                             DELTA_BYTES, CLAW_CHECKPOINT_MAX_WINDOW_BYTES, &plan);
        assert(plan.status == CLAW_CHECKPOINT_PLAN_ADVANCE ||
               plan.status == CLAW_CHECKPOINT_PLAN_REBASE);
        if (plan.status == CLAW_CHECKPOINT_PLAN_REBASE) ++rebases;
        if (plan.window_bytes < CLAW_CHECKPOINT_MAX_WINDOW_BYTES) ++below_ceiling;
        if (plan.window_bytes == CLAW_CHECKPOINT_MAX_WINDOW_BYTES) ++at_ceiling;
        unsigned char hash[32];
        assert(claw_checkpoint_hash_range(fx.file, fx.entries, plan.base, plan.covered, hash));
        assert(claw_checkpoint_save(fx.base, &state, plan.base, plan.covered, hash, "generation"));
        assert(claw_checkpoint_load(fx.base, fx.file, fx.entries, fx.count, &state) == 1);
        assert(state.covered == plan.covered && state.base == plan.base);
    }
    assert(state.covered == end && rebases >= 1);
    assert(below_ceiling >= 1 && at_ceiling >= 1);
    char slot0[SLOT_PATH_SIZE], slot1[SLOT_PATH_SIZE];
    slot_path_for(slot0, fx.base, 0);
    slot_path_for(slot1, fx.base, 1);
    assert(access(slot0, F_OK) == 0 || access(slot1, F_OK) == 0);
    /* The checkpoint files live next to the stable base name, not next to the
     * physical generation data file. */
    char generation_slot[512];
    snprintf(generation_slot, sizeof(generation_slot), "%s.sum0", fx.data_path);
    assert(access(generation_slot, F_OK) != 0);
    bound_fixture_teardown(&fx);
}

/* Physical compaction rewrites kept records into a new file. If any record
 * before the checkpoint's window is dropped, window offsets shift and the
 * bounded verification fails instead of applying the summary to changed
 * history. */
static void test_compaction_invalidates_rebased_window(void)
{
    const size_t turns = 132;
    bound_fixture_t fx;
    bound_fixture_init(&fx, false, turns * TURN_RECORDS);
    for (size_t i = 0; i < turns; ++i) bound_fixture_turn(&fx, TURN_BYTES);
    claw_history_checkpoint_t state = {0};
    state.slot = -1;
    assert(claw_checkpoint_load(fx.base, fx.file, fx.entries, fx.count, &state) == 0);
    bound_save_and_reload(&fx, &state, 0, 128U * TURN_RECORDS, "at ceiling");
    claw_checkpoint_plan_t plan;
    claw_checkpoint_plan(fx.entries, fx.count, state.base, state.covered, 1,
                         TURN_BYTES, CLAW_CHECKPOINT_MAX_WINDOW_BYTES, &plan);
    assert(plan.status == CLAW_CHECKPOINT_PLAN_REBASE);
    bound_save_and_reload(&fx, &state, plan.base, plan.covered, "rebased");

    char compacted_path[320];
    snprintf(compacted_path, sizeof(compacted_path), "%s.compacted", fx.data_path);
    claw_memory_session_index_entry_t *compacted_entries =
        calloc(fx.count, sizeof(*compacted_entries));
    assert(compacted_entries);
    FILE *compacted = fopen(compacted_path, "w+b");
    assert(compacted);
    size_t compacted_count = 0;
    for (size_t i = TURN_RECORDS; i < fx.count; ++i) {
        char *record = malloc(fx.entries[i].length);
        assert(record);
        assert(fseek(fx.file, (long)fx.entries[i].offset, SEEK_SET) == 0);
        assert(fread(record, 1, fx.entries[i].length, fx.file) == fx.entries[i].length);
        long offset = ftell(compacted);
        assert(offset >= 0);
        assert(fwrite(record, 1, fx.entries[i].length, compacted) == fx.entries[i].length);
        compacted_entries[compacted_count] = fx.entries[i];
        compacted_entries[compacted_count].offset = (uint32_t)offset;
        ++compacted_count;
        free(record);
    }
    assert(compacted_count == fx.count - TURN_RECORDS);
    claw_history_checkpoint_t compacted_state;
    assert(claw_checkpoint_load(fx.base, compacted, compacted_entries,
                                compacted_count, &compacted_state) == 0);
    assert(fclose(compacted) == 0);
    assert(unlink(compacted_path) == 0);
    free(compacted_entries);
    bound_fixture_teardown(&fx);
}

static void test_legacy_window_over_ceiling_is_stale(void)
{
    const size_t turns = 130;
    bound_fixture_t fx;
    bound_fixture_init(&fx, false, turns * TURN_RECORDS);
    for (size_t i = 0; i < turns; ++i) bound_fixture_turn(&fx, TURN_BYTES);
    unsigned char hash[32];
    assert(claw_checkpoint_hash_range(fx.file, fx.entries, 0, 128U * TURN_RECORDS, hash));
    char slot[SLOT_PATH_SIZE];
    slot_path_for(slot, fx.base, 0);
    /* Fits exactly: still accepted as legacy. */
    write_legacy_slot(slot, 2, 128U * TURN_RECORDS, hash, "legacy at ceiling");
    claw_history_checkpoint_t state;
    assert(claw_checkpoint_load(fx.base, fx.file, fx.entries, fx.count, &state) == 1);
    /* One more turn would need a window over the ceiling. The slot is stale,
     * not an unreadable shared history. */
    write_legacy_slot(slot, 2, 129U * TURN_RECORDS, hash, "legacy over ceiling");
    assert(claw_checkpoint_load(fx.base, fx.file, fx.entries, fx.count, &state) == 0);
    bound_fixture_teardown(&fx);
}

int main(void)
{
    test_plan_selection();
    test_hash_roundtrip();
    test_legacy_slot_compatibility();
    test_window_below_and_at_ceiling();
    test_repeated_advancement_above_ceiling();
    test_oversized_turn_is_bounded();
    test_generation_backed_path();
    test_legacy_window_over_ceiling_is_stale();
    test_compaction_invalidates_rebased_window();
    test_slot_local_failures();
    test_shared_history_failure();
    puts("PASS: complete turns, UTF-8, verified incremental checkpoints, 512 KiB "
         "bounded window below/at/above the ceiling, repeated advancement and "
         "rebase, explicit bounded status, legacy CSM2 compatibility, "
         "generation-backed path, torn/corrupt fallback, history/index change, "
         "clear, slot-local fault isolation, shared-history fail-closed");
    return 0;
}
