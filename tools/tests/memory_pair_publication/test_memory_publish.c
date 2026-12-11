#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_err.h"
#include "esp_log.h"
#include "claw_utils_file.h"
#include "claw_utils_file_pair_journal.h"

/* The production functions under test use only these host-visible pieces. */
typedef struct cJSON cJSON;
static struct {
    char index_path[512];
    char markdown_path[512];
} s_memory;
static const char *s_index_text;
static const char *TAG = "memory_publish_test";

char *cJSON_PrintUnformatted(cJSON *item)
{
    (void)item;
    const size_t size = strlen(s_index_text);
    char *copy = malloc(size + 1);
    assert(copy);
    memcpy(copy, s_index_text, size + 1);
    return copy;
}

#include "memory_publish.inc"

static void put(const char *path, const char *text)
{
    FILE *file = fopen(path, "wb");
    assert(file);
    assert(fputs(text, file) >= 0);
    assert(fclose(file) == 0);
}

static void expect(const char *path, const char *text)
{
    FILE *file = fopen(path, "rb");
    assert(file);
    char buffer[512];
    const size_t size = fread(buffer, 1, sizeof(buffer) - 1, file);
    assert(ferror(file) == 0);
    buffer[size] = '\0';
    assert(fclose(file) == 0);
    assert(strcmp(buffer, text) == 0);
}

static void build_txn_path(char *out, size_t size, const char *name)
{
    const int written = snprintf(out, size, "%s.claw-pair/%s", s_memory.index_path, name);
    assert(written > 0 && (size_t)written < size);
}

int main(void)
{
    char template[] = "/tmp/claw-memory-publish-XXXXXX";
    assert(mkdtemp(template) != NULL);
    snprintf(s_memory.index_path, sizeof(s_memory.index_path),
             "%s/memory_index.json", template);
    snprintf(s_memory.markdown_path, sizeof(s_memory.markdown_path),
             "%s/MEMORY.md", template);

    put(s_memory.index_path, "old-index");
    put(s_memory.markdown_path, "old-md");
    assert(claw_memory_publish_index_markdown(NULL, "md") == ESP_ERR_INVALID_ARG);
    assert(claw_memory_publish_index_markdown((cJSON *)1, NULL) == ESP_ERR_INVALID_ARG);
    expect(s_memory.index_path, "old-index");
    expect(s_memory.markdown_path, "old-md");
    assert(claw_memory_recover_pair_publication() == ESP_OK);  /* no transaction */

    s_index_text = "{\"version\":3,\"summaries\":[{\"summary_id\":1}]}";
    assert(claw_memory_publish_index_markdown((cJSON *)1, "# new memory\n") == ESP_OK);
    expect(s_memory.index_path, s_index_text);
    expect(s_memory.markdown_path, "# new memory\n");
    assert(claw_memory_recover_pair_publication() == ESP_OK);

    /* An unresolved transaction refuses the next publication; both live files
     * remain the prior pair rather than only one being replaced. */
    put(s_memory.index_path, "old-index");
    put(s_memory.markdown_path, "old-md");
    char transaction[600];
    snprintf(transaction, sizeof(transaction), "%s.claw-pair", s_memory.index_path);
    assert(mkdir(transaction, 0775) == 0);
    char foreign[700];
    snprintf(foreign, sizeof(foreign), "%s/foreign", transaction);
    put(foreign, "not-a-journal");
    assert(claw_memory_publish_index_markdown((cJSON *)1, "# rejected\n") != ESP_OK);
    expect(s_memory.index_path, "old-index");
    expect(s_memory.markdown_path, "old-md");
    assert(claw_memory_recover_pair_publication() != ESP_OK);  /* fail closed */
    expect(s_memory.index_path, "old-index");
    expect(s_memory.markdown_path, "old-md");
    assert(unlink(foreign) == 0);
    assert(rmdir(transaction) == 0);

    assert(claw_memory_publish_index_markdown((cJSON *)1, "# new memory\n") == ESP_OK);
    expect(s_memory.index_path, s_index_text);
    expect(s_memory.markdown_path, "# new memory\n");

    /* A crash after both renames but before the COMMITTED journal update:
     * memory initialization must keep the verified new pair and clean up. */
    char txn_dir[600], journal[700], backup[2][700];
    snprintf(txn_dir, sizeof(txn_dir), "%s.claw-pair", s_memory.index_path);
    build_txn_path(journal, sizeof(journal), "journal");
    build_txn_path(backup[0], sizeof(backup[0]), "old.0");
    build_txn_path(backup[1], sizeof(backup[1]), "old.1");
    put(s_memory.index_path, s_index_text);
    put(s_memory.markdown_path, "# new memory\n");
    assert(mkdir(txn_dir, 0775) == 0);
    put(backup[0], "old-index");
    put(backup[1], "old-md");
    uint8_t record[CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE];
    assert(claw_utils_file_pair_journal_encode(
        CLAW_UTILS_PAIR_PHASE_SECOND_BACKED_UP,
        CLAW_UTILS_PAIR_FLAG_FIRST_EXISTED | CLAW_UTILS_PAIR_FLAG_SECOND_EXISTED,
        "memory_index.json", "MEMORY.md",
        strlen("old-index"), claw_utils_pair_crc32("old-index", strlen("old-index")),
        strlen(s_index_text), claw_utils_pair_crc32(s_index_text, strlen(s_index_text)),
        strlen("old-md"), claw_utils_pair_crc32("old-md", strlen("old-md")),
        strlen("# new memory\n"),
        claw_utils_pair_crc32("# new memory\n", strlen("# new memory\n")),
        record, sizeof(record)));
    put(journal, "");
    {
        FILE *file = fopen(journal, "wb");
        assert(file && fwrite(record, 1, sizeof(record), file) == sizeof(record));
        assert(fclose(file) == 0);
    }
    assert(claw_memory_recover_pair_publication() == ESP_OK);
    expect(s_memory.index_path, s_index_text);
    expect(s_memory.markdown_path, "# new memory\n");
    {
        struct stat st;
        assert(lstat(txn_dir, &st) != 0 && errno == ENOENT);
    }

    puts("PASS: memory publication seam publishes both files and keeps the old pair on failure");
    return 0;
}
