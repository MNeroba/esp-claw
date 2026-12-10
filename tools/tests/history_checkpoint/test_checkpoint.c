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

#define ENTRY_COUNT 9U
#define SLOT_PATH_SIZE 256U
#define RECORD_BYTES 3U
#define FOUR_RECORDS (4U * RECORD_BYTES)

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
    assert(claw_checkpoint_hash(f, entries, 4, hash));
    assert(claw_checkpoint_save(base, &state, 4, hash, "four records"));
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == 1 &&
           state.slot == 0 && state.covered == 4 && state.revision == 1);
    assert(claw_checkpoint_hash(f, entries, 7, hash));
    assert(claw_checkpoint_save(base, &state, 7, hash, "seven records"));
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == 1 &&
           state.slot == 1 && state.covered == 7 && state.revision == 2);
}

/* Slot 0: revision 2, covered 7. Slot 1: revision 1, covered 4. */
static void make_reversed_two_slots(const char *base, FILE *f,
                                    claw_memory_session_index_entry_t entries[ENTRY_COUNT])
{
    claw_history_checkpoint_t state;
    unsigned char hash[32];
    char slot0[SLOT_PATH_SIZE], slot1[SLOT_PATH_SIZE];
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == 0 && state.slot == -1);
    assert(claw_checkpoint_hash(f, entries, 4, hash));
    assert(claw_checkpoint_save(base, &state, 4, hash, "four records"));
    slot_path_for(slot0, base, 0);
    slot_path_for(slot1, base, 1);
    copy_file(slot0, slot1);
    assert(unlink(slot0) == 0);
    assert(claw_checkpoint_load(base, f, entries, ENTRY_COUNT, &state) == 1 &&
           state.slot == 1 && state.covered == 4 && state.revision == 1);
    assert(claw_checkpoint_hash(f, entries, 7, hash));
    assert(claw_checkpoint_save(base, &state, 7, hash, "seven records"));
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

int main(void)
{
    char path[] = "/tmp/claw-checkpoint-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w+b");
    assert(f);
    claw_memory_session_index_entry_t entries[9] = {0};
    const uint8_t types[] = {1,3,4,2,1,1,2,1,2};
    for (size_t i = 0; i < 9; ++i) {
        entries[i].offset = (uint32_t)ftell(f);
        entries[i].length = 3;
        entries[i].record_type = types[i]; entries[i].backend_format = 1;
        assert(fprintf(f,"%02u\n",(unsigned)i) == 3);
    }
    assert(fflush(f) == 0);
    assert(claw_checkpoint_select(entries,9,0,2,100) == 7);
    assert(claw_checkpoint_select(entries,9,0,2,12) == 4);
    assert(claw_checkpoint_select(entries,9,0,2,11) == 0);
    assert(claw_checkpoint_select(entries,9,4,2,100) == 7);
    assert(claw_checkpoint_select(entries,9,5,2,100) == 5);
    assert(claw_checkpoint_select(entries,9,0,99,100) == 0);
    assert(claw_checkpoint_text_valid("Summary: \320\220\320\221"));
    assert(!claw_checkpoint_text_valid(" \n\t"));
    assert(!claw_checkpoint_text_valid("\300\257"));
    assert(!claw_checkpoint_text_valid("\355\240\200"));
    assert(!claw_checkpoint_text_valid("\360\237"));
    claw_history_checkpoint_t state;
    unsigned char hash[32];
    assert(claw_checkpoint_load(path,f,entries,9,&state) == 0 && state.slot == -1);
    assert(claw_checkpoint_hash(f,entries,4,hash));
    assert(claw_checkpoint_save(path,&state,4,hash,"first summary"));
    assert(claw_checkpoint_load(path,f,entries,9,&state) == 1 && state.slot == 0 && state.covered == 4 && state.revision == 1);
    assert(strcmp(state.text,"first summary") == 0);
    assert(claw_checkpoint_hash(f,entries,7,hash));
    assert(claw_checkpoint_save(path,&state,7,hash,"incremental summary"));
    assert(claw_checkpoint_load(path,f,entries,9,&state) == 1 && state.slot == 1 && state.covered == 7 && state.revision == 2);
    assert(strcmp(state.text,"incremental summary") == 0);
    char slot[256]; snprintf(slot,sizeof(slot),"%s.sum1",path);
    FILE *bad = fopen(slot,"r+b"); assert(bad);
    assert(fseek(bad,48,SEEK_SET) == 0 && fputc('X',bad) != EOF && fclose(bad) == 0);
    assert(claw_checkpoint_load(path,f,entries,9,&state) == 1 && state.covered == 4);
    assert(claw_checkpoint_save(path,&state,7,hash,"incremental summary"));
    assert(claw_checkpoint_load(path,f,entries,9,&state) == 1 && state.covered == 7);
    assert(truncate(slot,55) == 0);
    assert(claw_checkpoint_load(path,f,entries,9,&state) == 1 && state.covered == 4);
    assert(claw_checkpoint_save(path,&state,7,hash,"incremental summary"));
    assert(fseek(f,entries[5].offset,SEEK_SET) == 0 && fputc('8',f) != EOF && fflush(f) == 0);
    assert(claw_checkpoint_load(path,f,entries,9,&state) == 1 && state.covered == 4);
    assert(fseek(f,0,SEEK_SET) == 0 && fputc('8',f) != EOF && fflush(f) == 0);
    assert(claw_checkpoint_load(path,f,entries,9,&state) == 0 && state.covered == 0);
    assert(claw_checkpoint_clear(path));
    assert(claw_checkpoint_load(path,f,entries,9,&state) == 0);
    assert(claw_checkpoint_hash(f,entries,4,hash));
    assert(claw_checkpoint_save(path,&state,4,hash,"replacement"));
    entries[0].backend_format = 2;
    assert(claw_checkpoint_load(path,f,entries,9,&state) == 0);
    assert(claw_checkpoint_clear(path));
    fclose(f); unlink(path);
    test_slot_local_failures();
    test_shared_history_failure();
    puts("PASS: complete turns, UTF-8, verified incremental checkpoints, torn/corrupt fallback, "
         "history/index change, clear, slot-local fault isolation, shared-history fail-closed");
}
