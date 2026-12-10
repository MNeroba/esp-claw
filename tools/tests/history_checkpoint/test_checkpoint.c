/* SPDX-License-Identifier: Apache-2.0 */
#include "claw_history_checkpoint.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
    puts("PASS: complete turns, UTF-8, verified incremental checkpoints, torn/corrupt fallback, history/index change, clear");
}
