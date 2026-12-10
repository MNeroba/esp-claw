/* Host tests that draft deletion reports real filesystem failures instead of
 * always returning success. Uses the production path guard and delete body. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CLAW_AUTOMATION_DRAFT_LEN 32
#define CLAW_AUTOMATION_PATH_MAX  256

typedef int esp_err_t;
enum {
    ESP_OK = 0,
    ESP_FAIL = -1,
    ESP_ERR_INVALID_ARG = 1,
};

static struct {
    char root_dir[CLAW_AUTOMATION_PATH_MAX];
} s_automation;

#include "store_delete.inc"

int main(void)
{
    char directory[] = "/tmp/claw-draft-delete-XXXXXX";
    char drafts[CLAW_AUTOMATION_PATH_MAX];
    char path[CLAW_AUTOMATION_PATH_MAX];

    assert(mkdtemp(directory));
    snprintf(s_automation.root_dir, sizeof(s_automation.root_dir), "%s", directory);
    snprintf(drafts, sizeof(drafts), "%s/drafts", directory);
    assert(!mkdir(drafts, 0700));

    /* A normal file is deleted. */
    assert(draft_path(path, sizeof(path), "dr_1"));
    FILE *file = fopen(path, "wb");
    assert(file && fputs("draft", file) >= 0 && !fclose(file));
    assert(claw_automation_store_delete_draft("dr_1") == ESP_OK);
    assert(access(path, F_OK) != 0);

    /* A `.used` claim file is also removed. */
    snprintf(path, sizeof(path), "%s/dr_2.json.used", drafts);
    file = fopen(path, "wb");
    assert(file && fputs("used", file) >= 0 && !fclose(file));
    assert(claw_automation_store_delete_draft("dr_2") == ESP_OK);
    assert(access(path, F_OK) != 0);

    /* A path that is a non-empty directory cannot be removed: report failure
     * instead of telling the user that the draft was discarded. */
    assert(draft_path(path, sizeof(path), "dr_3"));
    assert(!mkdir(path, 0700));
    char child[CLAW_AUTOMATION_PATH_MAX + 8];
    snprintf(child, sizeof(child), "%s/child", path);
    file = fopen(child, "wb");
    assert(file && fputs("x", file) >= 0 && !fclose(file));
    assert(claw_automation_store_delete_draft("dr_3") == ESP_FAIL);
    assert(access(child, F_OK) == 0);
    assert(!unlink(child) && !rmdir(path));

    /* Missing paths are not an error: the draft was already removed. */
    assert(claw_automation_store_delete_draft("dr_404") == ESP_OK);

    assert(!rmdir(drafts) && !rmdir(directory));
    puts("PASS draft storage deletion: success, missing files, and real remove "
         "failure propagated to the caller");
    return 0;
}
