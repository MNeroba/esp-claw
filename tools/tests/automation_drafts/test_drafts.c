/* Host regression tests for selected production automation draft functions.
 * SDK, manager storage and delivery are mocked; cJSON and path I/O are real. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "cJSON.h"

#define CLAW_AUTOMATION_DRAFT_LEN 32
#define CLAW_AUTOMATION_PATH_MAX 256
#define CLAW_AUTOMATION_DRAFT_PREVIEW_MAX 1280
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
typedef int esp_err_t;
enum { ESP_OK = 0, ESP_FAIL = -1, ESP_ERR_NO_MEM = 1,
       ESP_ERR_INVALID_SIZE, ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_RESPONSE,
       ESP_ERR_INVALID_STATE, ESP_ERR_NOT_FOUND, ESP_ERR_TIMEOUT };
typedef struct { const char *chat_id, *channel, *session_id; } claw_cap_call_context_t;
typedef struct { bool enabled; } claw_automation_def_t;
static struct {
    char root_dir[CLAW_AUTOMATION_PATH_MAX];
    esp_err_t (*draft_ui_fn)(const char *,const char *,const char *,void *);
    void *draft_ui_user_ctx;
} s_automation;
static int locked, deletions, attempts, collisions, saves, list_calls;
static uint32_t random_value;
static const char *loaded_json, *expected_owner, *expected_instruction, *expected_chat;
static esp_err_t save_error;
static size_t test_strlcpy(char *dst, const char *src, size_t size) {
    size_t n = strlen(src);
    if (size) { size_t m = n < size - 1 ? n : size - 1; memcpy(dst, src, m); dst[m] = 0; }
    return n;
}
#ifdef strlcpy
#undef strlcpy
#endif
#define strlcpy test_strlcpy
static const char *esp_err_to_name(esp_err_t err) { (void)err; return "error"; }
static void automation_lock(void) { assert(!locked); locked = 1; }
static void automation_unlock(void) { assert(locked); locked = 0; }
static uint32_t esp_random(void) { return ++random_value; }
static esp_err_t claw_automation_def_from_json(cJSON *json, claw_automation_def_t *def) {
    assert(cJSON_IsObject(json)); def->enabled = true; return ESP_OK;
}
static esp_err_t claw_automation_validate_def(const claw_automation_def_t *def, const char *instruction, char *err, size_t err_size) {
    (void)err; (void)err_size; assert(!def->enabled); assert(instruction && !strcmp(instruction,expected_instruction)); return ESP_OK;
}
static cJSON *claw_automation_def_to_json(const claw_automation_def_t *def) {
    assert(!def->enabled); return cJSON_CreateObject();
}
static esp_err_t claw_automation_render_draft(const void *def,const char *instruction,size_t offset,char *summary,size_t size,void *preview) {
    (void)def; (void)preview; assert(!offset); assert(!strcmp(instruction,expected_instruction)); strlcpy(summary,"draft",size); return ESP_OK;
}
static esp_err_t claw_automation_store_prune_drafts(size_t count,int64_t now) { assert(locked && count && now > 0); return ESP_OK; }
static esp_err_t claw_automation_store_save_draft(const char *id,const char *json,const char *instruction,const char *owner) {
    assert(locked && id && json && strlen(id) == 19);
    assert(!strcmp(instruction,expected_instruction) && !strcmp(owner,expected_owner));
    ++attempts;
    if (collisions > 0) { --collisions; return ESP_ERR_INVALID_STATE; }
    if (save_error) return save_error;
    ++saves; return ESP_OK;
}
static esp_err_t claw_automation_store_load_draft(const char *id,char **json) {
    assert(locked && id); *json = strdup(loaded_json); assert(*json); return ESP_OK;
}
static esp_err_t claw_automation_store_delete_draft(const char *id) { assert(locked && id); ++deletions; return ESP_OK; }
static esp_err_t claw_automation_list_json(uint32_t offset,uint32_t limit,const char *query,char **json) {
    ++list_calls; assert(offset == 3 && limit == 100); assert(query && !strcmp(query,"weather"));
    *json = strdup("[]"); assert(*json); return ESP_OK;
}

/* The adapter checks the serialized destination before invoking the runtime.
 * Rename the runtime symbol so the real execute_draft calls this test seam. */
#define claw_automation_create_draft runtime_create_draft
#include "runtime.inc"
#undef claw_automation_create_draft
static esp_err_t claw_automation_create_draft(const char *json,const char *instruction,const char *owner,char *id,size_t size,char *summary,size_t summary_size) {
    cJSON *root = cJSON_Parse(json);
    assert(root);
    cJSON *delivery = cJSON_GetObjectItem(root,"delivery");
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(delivery,"chat_id")),expected_chat));
    cJSON_Delete(root);
    return runtime_create_draft(json,instruction,owner,id,size,summary,summary_size);
}
#include "cap.inc"
#include "store.inc"

int main(void) {
    char out[1024], id[CLAW_AUTOMATION_DRAFT_LEN], first[CLAW_AUTOMATION_DRAFT_LEN];
    assert(execute_list("{\"offset\":3,\"limit\":101,\"query\":\"weather\"}",NULL,out,sizeof(out)) == ESP_OK);
    assert(list_calls == 1 && !strcmp(out,"[]"));
    expected_owner = "12345"; expected_instruction = "Send weather"; expected_chat = "12345";
    claw_cap_call_context_t ctx = {"12345","telegram",NULL};
    const char *drafts[] = {
        "{\"instruction\":\"Send weather\",\"delivery\":{}}",
        "{\"instruction\":\"Send weather\",\"delivery\":{\"chat_id\":\"\"}}",
        "{\"instruction\":\"Send weather\",\"delivery\":{\"chat_id\":5}}",
        "{\"instruction\":\"Send weather\",\"delivery\":{\"chat_id\":\"12345\"}}"
    };
    for (size_t i = 0; i < sizeof(drafts)/sizeof(drafts[0]); ++i) {
        assert(execute_draft(drafts[i],&ctx,out,sizeof(out)) == ESP_OK);
        cJSON *r = cJSON_Parse(out); assert(r && cJSON_IsTrue(cJSON_GetObjectItem(r,"requires_confirmation"))); cJSON_Delete(r);
    }
    expected_owner = "session-1"; ctx = (claw_cap_call_context_t){"12345","web","session-1"};
    assert(execute_draft(drafts[0],&ctx,out,sizeof(out)) == ESP_OK);
    assert(runtime_create_draft("{}",expected_instruction,expected_owner,first,sizeof(first),NULL,0) == ESP_OK);
    assert(runtime_create_draft("{}",expected_instruction,expected_owner,id,sizeof(id),NULL,0) == ESP_OK && strcmp(first,id));
    int prev_attempts = attempts; collisions = 3;
    assert(runtime_create_draft("{}",expected_instruction,expected_owner,id,sizeof(id),NULL,0) == ESP_OK && attempts-prev_attempts == 4);
    prev_attempts = attempts; collisions = 4;
    assert(runtime_create_draft("{}",expected_instruction,expected_owner,id,sizeof(id),NULL,0) == ESP_ERR_INVALID_STATE && attempts-prev_attempts == 4 && !id[0]);
    prev_attempts = attempts; save_error = ESP_FAIL;
    assert(runtime_create_draft("{}",expected_instruction,expected_owner,id,sizeof(id),NULL,0) == ESP_FAIL && attempts-prev_attempts == 1);
    assert(runtime_create_draft("{}",expected_instruction,"",id,sizeof(id),NULL,0) == ESP_ERR_INVALID_ARG);
    assert(runtime_create_draft("{}",expected_instruction,expected_owner,id,19,NULL,0) == ESP_ERR_INVALID_ARG);
    loaded_json = "{\"owner\":\"alice\",\"expires_ms\":9999999999999}";
    assert(claw_automation_discard_draft("dr_123","bob") == ESP_ERR_INVALID_STATE && deletions == 0);
    assert(claw_automation_discard_draft("dr_123",NULL) == ESP_ERR_INVALID_STATE && deletions == 0);
    assert(claw_automation_discard_draft("dr_123","alice") == ESP_OK && deletions == 1);
    loaded_json = "{\"owner\":\"alice\",\"expires_ms\":1}";
    assert(claw_automation_discard_draft("dr_123","alice") == ESP_ERR_TIMEOUT && deletions == 2);
    loaded_json = "{}";
    assert(claw_automation_discard_draft("dr_123","alice") == ESP_ERR_INVALID_STATE && deletions == 2);
    loaded_json = "{";
    assert(claw_automation_discard_draft("dr_123","alice") == ESP_ERR_INVALID_RESPONSE && deletions == 2);
    assert(!draft_id_valid("dr_../x") && !draft_id_valid("dr_/") && !draft_id_valid("dr_") && !draft_id_valid(NULL));
    assert(draft_id_valid("dr_0123456789012") && draft_id_valid("dr_0123456789abcdef"));
    assert(!draft_filename_id("dr_1.json.bak",id) && !draft_filename_id("dr_../x.json",id));
    assert(draft_filename_id("dr_123.json",id) && !strcmp(id,"dr_123"));
    char directory[] = "/tmp/claw-drafts-XXXXXX"; assert(mkdtemp(directory));
    strlcpy(s_automation.root_dir,directory,sizeof(s_automation.root_dir));
    char path[CLAW_AUTOMATION_PATH_MAX], folder[CLAW_AUTOMATION_PATH_MAX], candidate[CLAW_AUTOMATION_PATH_MAX+8];
    snprintf(folder,sizeof(folder),"%s/drafts",directory); assert(!mkdir(folder,0700));
    assert(draft_path(path,sizeof(path),"dr_123") && draft_path_available(path) == ESP_OK);
    const char *suffixes[] = {"",".used",".new",".bak"};
    for (size_t i = 0; i < sizeof(suffixes)/sizeof(suffixes[0]); ++i) {
        snprintf(candidate,sizeof(candidate),"%s%s",path,suffixes[i]);
        FILE *f = fopen(candidate,"wb"); assert(f); assert(fputs("preserve",f) >= 0); assert(!fclose(f));
        assert(draft_path_available(path) == ESP_ERR_INVALID_STATE); assert(!unlink(candidate));
    }
    assert(!draft_path(path,4,"dr_123") && !draft_path(path,sizeof(path),"../outside"));
    assert(!rmdir(folder) && !rmdir(directory) && !locked);
    puts("PASS: production list/draft JSON lifetime, owner checks, ID collision retries and journal-path guards");
    return 0;
}
