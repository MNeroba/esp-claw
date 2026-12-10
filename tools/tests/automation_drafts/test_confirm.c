/* Host tests for draft confirmation/discard binding.
 * Production functions are extracted verbatim; file storage, locking and the
 * automation creation boundary are small scripted stubs. */
#define _GNU_SOURCE
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"

#define CLAW_AUTOMATION_DRAFT_APPROVAL_LEN 17
#define DRAFT_HASH_OFFSET_BASIS UINT64_C(14695981039346656037)
#define DRAFT_HASH_PRIME        UINT64_C(1099511628211)
#define CLAW_AUTOMATION_INSTRUCTION_MAX    (16 * 1024)
#define CLAW_AUTOMATION_ID_LEN             40

typedef int esp_err_t;
enum {
    ESP_OK = 0,
    ESP_FAIL = -1,
    ESP_ERR_NO_MEM = 1,
    ESP_ERR_INVALID_SIZE,
    ESP_ERR_INVALID_ARG,
    ESP_ERR_INVALID_RESPONSE,
    ESP_ERR_INVALID_STATE,
    ESP_ERR_NOT_FOUND,
    ESP_ERR_TIMEOUT,
};
typedef struct {
    bool enabled;
} claw_automation_def_t;

#define ESP_LOGW(...) ((void)0)

static int locked;
static esp_err_t load_error, claim_error, release_error, delete_error, create_error;
static int loads, claims, releases, deletions, creates;
static char *loaded_json;
static size_t created_instruction_len;
static char created_instruction[CLAW_AUTOMATION_INSTRUCTION_MAX + 1];
static bool expect_16k_instruction;

static size_t test_strlcpy(char *dst, const char *src, size_t size)
{
    size_t length = strlen(src);

    if (size) {
        size_t copy = length < size - 1 ? length : size - 1;
        memcpy(dst, src, copy);
        dst[copy] = '\0';
    }
    return length;
}
#ifdef strlcpy
#undef strlcpy
#endif
#define strlcpy test_strlcpy

static void automation_lock(void)
{
    assert(!locked);
    locked = 1;
}

static void automation_unlock(void)
{
    assert(locked);
    locked = 0;
}

static esp_err_t claw_automation_store_load_draft(const char *draft_id, char **json)
{
    assert(locked && draft_id);
    loads++;
    if (load_error) {
        return load_error;
    }
    *json = strdup(loaded_json);
    assert(*json);
    return ESP_OK;
}

static esp_err_t claw_automation_store_claim_draft(const char *draft_id)
{
    assert(locked && draft_id);
    claims++;
    return claim_error;
}

static esp_err_t claw_automation_store_release_draft(const char *draft_id)
{
    assert(locked && draft_id);
    releases++;
    return release_error;
}

static esp_err_t claw_automation_store_delete_draft(const char *draft_id)
{
    assert(locked && draft_id);
    deletions++;
    return delete_error;
}

static esp_err_t claw_automation_def_from_json(cJSON *json, claw_automation_def_t *def)
{
    assert(cJSON_IsObject(json) && def);
    def->enabled = true;
    return ESP_OK;
}

static esp_err_t claw_automation_create(const claw_automation_def_t *def,
                                        const char *instruction,
                                        char *out_id,
                                        size_t out_id_size)
{
    assert(def && def->enabled && instruction && out_id);
    creates++;
    created_instruction_len = strlen(instruction);
    assert(created_instruction_len <= CLAW_AUTOMATION_INSTRUCTION_MAX);
    memcpy(created_instruction, instruction, created_instruction_len + 1);
    if (expect_16k_instruction) {
        assert(created_instruction_len == CLAW_AUTOMATION_INSTRUCTION_MAX);
    }
    if (out_id_size > 0) {
        strlcpy(out_id, "auto_1", out_id_size);
    }
    return create_error;
}

#include "draft_approval.inc"
#include "confirm.inc"

static char *build_draft_json(const char *def_text,
                              const char *instruction,
                              const char *owner,
                              int64_t expires_delta_ms,
                              const char *approval_override)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *def = cJSON_Parse(def_text);
    char *canonical;
    char approval[CLAW_AUTOMATION_DRAFT_APPROVAL_LEN];

    assert(root && def);
    cJSON_AddItemToObject(root, "def", def);
    cJSON_AddStringToObject(root, "instruction", instruction);
    cJSON_AddStringToObject(root, "owner", owner);
    cJSON_AddNumberToObject(root, "expires_ms",
                            (double)((int64_t)time(NULL) * 1000 + expires_delta_ms));
    canonical = cJSON_PrintUnformatted(def);
    assert(canonical);
    claw_automation_draft_approval(canonical, instruction, owner,
                                   approval, sizeof(approval));
    free(canonical);
    cJSON_AddStringToObject(root, "approval",
                            approval_override ? approval_override : approval);
    char *json = cJSON_PrintUnformatted(root);

    cJSON_Delete(root);
    return json;
}

static char *replace_instruction(const char *json, const char *instruction)
{
    cJSON *root = cJSON_Parse(json);
    char *out;

    assert(cJSON_IsObject(root));
    assert(cJSON_ReplaceItemInObjectCaseSensitive(
               root, "instruction", cJSON_CreateString(instruction)));
    out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

static void use_json(char *json)
{
    free(loaded_json);
    loaded_json = json;
}

static void reset(void)
{
    load_error = claim_error = release_error = delete_error = create_error = ESP_OK;
    loads = claims = releases = deletions = creates = 0;
    created_instruction_len = 0;
    expect_16k_instruction = false;
}

static const char *DEF_TEXT = "{\"name\":\"task\",\"type\":\"agent_task\"}";

static void test_confirm_success_and_mismatch(void)
{
    reset();
    use_json(build_draft_json(DEF_TEXT, "do it", "alice", 60000, NULL));
    char id[CLAW_AUTOMATION_ID_LEN] = {0};
    char approval[CLAW_AUTOMATION_DRAFT_APPROVAL_LEN] = {0};

    cJSON *root = cJSON_Parse(loaded_json);
    strlcpy(approval, cJSON_GetStringValue(cJSON_GetObjectItem(root, "approval")),
            sizeof(approval));
    cJSON_Delete(root);
    assert(claw_automation_confirm_draft_bound("dr_1", "alice", approval,
                                               id, sizeof(id)) == ESP_OK);
    assert(claims == 1 && creates == 1 && deletions == 1);
    assert(!strcmp(id, "auto_1"));

    reset();
    assert(claw_automation_confirm_draft_bound("dr_1", "bob", approval,
                                               id, sizeof(id)) == ESP_ERR_INVALID_STATE);
    assert(claims == 0 && creates == 0 && deletions == 0);

    reset();
    assert(claw_automation_confirm_draft_bound("dr_1", "alice", "0000000000000000",
                                               id, sizeof(id)) == ESP_ERR_INVALID_STATE);
    assert(claims == 0 && creates == 0);

    /* The unbound entry point still validates the stored digest. */
    reset();
    assert(claw_automation_confirm_draft("dr_1", "alice", id, sizeof(id)) == ESP_OK);
    assert(claims == 1 && creates == 1);

    /* Changing the instruction after the digest was computed is rejected. */
    reset();
    char *tampered = replace_instruction(loaded_json, "do something else");
    use_json(tampered);
    assert(claw_automation_confirm_draft("dr_1", "alice", id, sizeof(id)) ==
           ESP_ERR_INVALID_STATE);
    assert(claims == 0 && creates == 0);
}

static void test_confirm_digest_and_expiry(void)
{
    reset();
    use_json(build_draft_json(DEF_TEXT, "do it", "alice", 60000, ""));
    char id[CLAW_AUTOMATION_ID_LEN] = {0};

    assert(claw_automation_confirm_draft("dr_1", "alice", id, sizeof(id)) ==
           ESP_ERR_INVALID_STATE);
    assert(claims == 0);

    reset();
    use_json(build_draft_json(DEF_TEXT, "do it", "alice", -60000, NULL));
    assert(claw_automation_confirm_draft("dr_1", "alice", id, sizeof(id)) ==
           ESP_ERR_TIMEOUT);
    assert(deletions == 1 && claims == 0 && creates == 0);

    reset();
    load_error = ESP_ERR_NOT_FOUND;
    use_json(strdup(""));
    assert(claw_automation_confirm_draft("dr_1", "alice", id, sizeof(id)) ==
           ESP_ERR_NOT_FOUND);

    reset();
    use_json(strdup("{"));
    assert(claw_automation_confirm_draft("dr_1", "alice", id, sizeof(id)) ==
           ESP_ERR_INVALID_RESPONSE);
}

static void test_exact_16k_instruction(void)
{
    char *instruction = calloc(1, CLAW_AUTOMATION_INSTRUCTION_MAX + 1);
    char *too_long = calloc(1, CLAW_AUTOMATION_INSTRUCTION_MAX + 2);
    char id[CLAW_AUTOMATION_ID_LEN] = {0};

    assert(instruction && too_long);
    memset(instruction, 'B', CLAW_AUTOMATION_INSTRUCTION_MAX);
    memset(too_long, 'C', CLAW_AUTOMATION_INSTRUCTION_MAX + 1);
    reset();
    expect_16k_instruction = true;
    use_json(build_draft_json(DEF_TEXT, instruction, "alice", 60000, NULL));
    assert(claw_automation_confirm_draft("dr_1", "alice", id, sizeof(id)) == ESP_OK);
    assert(created_instruction_len == CLAW_AUTOMATION_INSTRUCTION_MAX);
    assert(!memcmp(created_instruction, instruction, CLAW_AUTOMATION_INSTRUCTION_MAX));

    reset();
    use_json(build_draft_json(DEF_TEXT, too_long, "alice", 60000, NULL));
    assert(claw_automation_confirm_draft("dr_1", "alice", id, sizeof(id)) ==
           ESP_ERR_INVALID_SIZE);
    assert(claims == 0 && creates == 0);
    free(instruction);
    free(too_long);
}

static void test_claim_and_create_failures(void)
{
    char id[CLAW_AUTOMATION_ID_LEN] = {0};

    reset();
    use_json(build_draft_json(DEF_TEXT, "do it", "alice", 60000, NULL));
    claim_error = ESP_ERR_INVALID_STATE;
    assert(claw_automation_confirm_draft("dr_1", "alice", id, sizeof(id)) ==
           ESP_ERR_INVALID_STATE);
    assert(claims == 1 && creates == 0 && releases == 0);

    reset();
    use_json(build_draft_json(DEF_TEXT, "do it", "alice", 60000, NULL));
    create_error = ESP_FAIL;
    assert(claw_automation_confirm_draft("dr_1", "alice", id, sizeof(id)) == ESP_FAIL);
    assert(claims == 1 && creates == 1 && releases == 1 && deletions == 0);

    /* A draft delete failure after a successful create must not turn success
     * into a reported failure, but it is explicitly logged. */
    reset();
    use_json(build_draft_json(DEF_TEXT, "do it", "alice", 60000, NULL));
    delete_error = ESP_FAIL;
    assert(claw_automation_confirm_draft("dr_1", "alice", id, sizeof(id)) == ESP_OK);
    assert(claims == 1 && creates == 1 && deletions == 1);
}

static void test_discard(void)
{
    reset();
    use_json(build_draft_json(DEF_TEXT, "do it", "alice", 60000, NULL));
    assert(claw_automation_discard_draft("dr_1", "alice") == ESP_OK);
    assert(deletions == 1);

    reset();
    assert(claw_automation_discard_draft("dr_1", "bob") == ESP_ERR_INVALID_STATE);
    assert(deletions == 0);

    reset();
    use_json(build_draft_json(DEF_TEXT, "do it", "alice", -60000, NULL));
    assert(claw_automation_discard_draft("dr_1", "alice") == ESP_ERR_TIMEOUT);
    assert(deletions == 1);

    reset();
    use_json(build_draft_json(DEF_TEXT, "do it", "alice", 60000, NULL));
    delete_error = ESP_FAIL;
    assert(claw_automation_discard_draft("dr_1", "alice") == ESP_FAIL);
    assert(deletions == 1);

    reset();
    use_json(strdup("{\"owner\":\"alice\",\"def\":{}}"));
    assert(claw_automation_discard_draft("dr_1", "alice") == ESP_ERR_INVALID_STATE);
    assert(deletions == 0);
}


static void test_digest_survives_canonical_round_trip(void)
{
    static const char *json =
        "{\"name\":\"Задача — 08:00\",\"limits\":{\"timeout_ms\":300000,"
        "\"token_budget\":16384},\"schedule\":{\"kind\":\"daily\","
        "\"time\":\"08:00\"},\"tools\":[\"web_search\"]}";
    cJSON *first = cJSON_Parse(json);
    char *canonical_first = cJSON_PrintUnformatted(first);
    cJSON *second = cJSON_Parse(canonical_first);
    char *canonical_second = cJSON_PrintUnformatted(second);
    char approval_first[CLAW_AUTOMATION_DRAFT_APPROVAL_LEN];
    char approval_second[CLAW_AUTOMATION_DRAFT_APPROVAL_LEN];

    assert(first && second && canonical_first && canonical_second);
    assert(!strcmp(canonical_first, canonical_second));
    claw_automation_draft_approval(canonical_first, "инструкция", "alice",
                                   approval_first, sizeof(approval_first));
    claw_automation_draft_approval(canonical_second, "инструкция", "alice",
                                   approval_second, sizeof(approval_second));
    assert(!strcmp(approval_first, approval_second));
    cJSON_Delete(first);
    cJSON_Delete(second);
    free(canonical_first);
    free(canonical_second);
}

int main(void)
{
    test_confirm_success_and_mismatch();
    test_confirm_digest_and_expiry();
    test_exact_16k_instruction();
    test_claim_and_create_failures();
    test_discard();
    test_digest_survives_canonical_round_trip();
    assert(!locked);
    puts("PASS draft confirmation: owner+approval binding, tamper/expiry rejection, "
         "exact 16 KiB instruction, claim/create/delete failure paths and honest discard");
    return 0;
}
