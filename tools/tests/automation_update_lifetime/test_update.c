/* Host regression for AUTO-04: a successful automation_update response must
 * not read the request ID after the parsed request tree is released.
 * run_tests.py extracts the production execute_update() body verbatim; only
 * definition parsing and the durable update are mocked at their API boundary.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

typedef int esp_err_t;
enum {
    ESP_OK = 0,
    ESP_FAIL = -1,
    ESP_ERR_NO_MEM = 0x101,
    ESP_ERR_INVALID_ARG = 0x102,
    ESP_ERR_INVALID_STATE = 0x103,
    ESP_ERR_INVALID_SIZE = 0x104,
};

typedef struct {
    const char *chat_id;
    const char *channel;
    const char *session_id;
} claw_cap_call_context_t;

typedef struct {
    bool enabled;
} claw_automation_def_t;

static const char *esp_err_to_name(esp_err_t err)
{
    switch (err) {
    case ESP_OK:
        return "ESP_OK";
    case ESP_ERR_INVALID_ARG:
        return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE:
        return "ESP_ERR_INVALID_STATE";
    default:
        return "ESP_FAIL";
    }
}

static const char *s_expected_id;
static const char *s_expected_instruction;
static uint32_t s_expected_revision;
static esp_err_t s_update_result;
static int s_update_calls;

static esp_err_t claw_automation_def_from_json(cJSON *json,
                                               claw_automation_def_t *def)
{
    assert(cJSON_IsObject(json));
    assert(def);
    def->enabled = true;
    return ESP_OK;
}

static esp_err_t claw_automation_update(const char *id,
                                        const claw_automation_def_t *def,
                                        const char *instruction,
                                        uint32_t expected_revision)
{
    ++s_update_calls;
    assert(def && def->enabled);
    assert(id && s_expected_id && strcmp(id, s_expected_id) == 0);
    assert(instruction && s_expected_instruction);
    assert(strcmp(instruction, s_expected_instruction) == 0);
    assert(expected_revision == s_expected_revision);
    return s_update_result;
}

#include "update.inc"

static void prepare_update(const char *id, const char *instruction,
                           uint32_t revision)
{
    s_expected_id = id;
    s_expected_instruction = instruction;
    s_expected_revision = revision;
    s_update_result = ESP_OK;
}

static cJSON *parse_object(const char *json)
{
    cJSON *root = cJSON_Parse(json);

    assert(root && cJSON_IsObject(root));
    return root;
}

static void expect_success_json(const char *request, const char *id,
                                const char *instruction, uint32_t revision,
                                char *output, size_t output_size)
{
    int calls = s_update_calls;

    prepare_update(id, instruction, revision);
    assert(execute_update(request, NULL, output, output_size) == ESP_OK);
    assert(s_update_calls == calls + 1);

    cJSON *root = parse_object(output);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(root, "updated")));
    const char *returned_id = cJSON_GetStringValue(
                                  cJSON_GetObjectItem(root, "id"));

    assert(returned_id && strcmp(returned_id, id) == 0);
    cJSON_Delete(root);
}

/* The original defect: id points into root, root is deleted, then the success
 * response interpolates the released string. */
static void test_success_response_after_request_release(void)
{
    char output[128];

    expect_success_json(
        "{\"id\":\"at_0000000000000_000\",\"definition\":{},\"instruction\":\"send weather\",\"revision\":7}",
        "at_0000000000000_000", "send weather", 7, output, sizeof(output));
}

/* Longest identifier that fits CLAW_AUTOMATION_ID_LEN plus exact-size and
 * undersized response buffers. */
static void test_maximum_id_and_output_bounds(void)
{
    char id[CLAW_AUTOMATION_ID_LEN];
    char request[256];
    char expected[128];

    memset(id, 'a', sizeof(id) - 1);
    id[sizeof(id) - 1] = '\0';
    int request_len = snprintf(
                          request, sizeof(request),
                          "{\"id\":\"%s\",\"definition\":{},\"instruction\":\"\",\"revision\":0}",
                          id);
    int expected_len = snprintf(expected, sizeof(expected),
                                "{\"id\":\"%s\",\"updated\":true}", id);

    assert(request_len > 0 && (size_t)request_len < sizeof(request));
    assert(expected_len > 0 && (size_t)expected_len < sizeof(expected));

    char *exact = malloc((size_t)expected_len + 1);

    assert(exact);
    expect_success_json(request, id, "", 0, exact, (size_t)expected_len + 1);
    assert(strcmp(exact, expected) == 0);
    free(exact);

    char small[32];
    int calls = s_update_calls;

    memset(small, 0x7f, sizeof(small));
    prepare_update(id, "", 0);
    assert(execute_update(request, NULL, small, 16) == ESP_OK);
    assert(s_update_calls == calls + 1);
    assert(small[15] == '\0');
    assert(strncmp(small, expected, 15) == 0);
    for (size_t index = 16; index < sizeof(small); ++index) {
        assert((unsigned char)small[index] == 0x7f);
    }
}

static void test_failed_update_response(void)
{
    char output[128];
    int calls = s_update_calls;

    prepare_update("at_failure", "", 3);
    s_update_result = ESP_ERR_INVALID_STATE;
    assert(execute_update(
               "{\"id\":\"at_failure\",\"definition\":{},\"revision\":3}",
               NULL, output, sizeof(output)) == ESP_ERR_INVALID_STATE);
    assert(s_update_calls == calls + 1);

    cJSON *root = parse_object(output);
    const char *message = cJSON_GetStringValue(
                              cJSON_GetObjectItem(root, "error"));

    assert(message && strcmp(message,
                             esp_err_to_name(ESP_ERR_INVALID_STATE)) == 0);
    assert(!cJSON_GetObjectItem(root, "updated"));
    cJSON_Delete(root);
}

static void expect_invalid_argument_response(const char *request)
{
    char output[64];

    assert(execute_update(request, NULL, output,
                          sizeof(output)) == ESP_ERR_INVALID_ARG);
    cJSON *root = parse_object(output);
    const char *message = cJSON_GetStringValue(
                              cJSON_GetObjectItem(root, "error"));

    assert(message && strcmp(message,
                             esp_err_to_name(ESP_ERR_INVALID_ARG)) == 0);
    cJSON_Delete(root);
}

static void test_invalid_requests_do_not_update(void)
{
    char output[64] = "unchanged";
    int calls = s_update_calls;

    expect_invalid_argument_response("{\"definition\":{}}");
    expect_invalid_argument_response("{\"id\":7,\"definition\":{}}");
    assert(s_update_calls == calls);

    assert(execute_update("[1,2,3]", NULL, output,
                          sizeof(output)) == ESP_ERR_INVALID_ARG);
    assert(execute_update("{", NULL, output,
                          sizeof(output)) == ESP_ERR_INVALID_ARG);
    assert(execute_update(NULL, NULL, output,
                          sizeof(output)) == ESP_ERR_INVALID_ARG);
    assert(s_update_calls == calls);
    assert(strcmp(output, "unchanged") == 0);
}

int main(void)
{
    test_success_response_after_request_release();
    test_maximum_id_and_output_bounds();
    test_failed_update_response();
    test_invalid_requests_do_not_update();
    puts("PASS: successful and failed automation_update responses own their data");
    return 0;
}
