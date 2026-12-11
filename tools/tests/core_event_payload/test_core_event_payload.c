/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_NO_MEM 0x101

typedef enum {
    CLAW_CORE_RESPONSE_STATUS_OK = 0,
    CLAW_CORE_RESPONSE_STATUS_ERROR = 1,
} status_t;

typedef struct {
    uint32_t request_id;
    const char *session_id;
} claw_core_request_t;

typedef struct {
    status_t status;
    const char *error_message;
    bool incomplete;
} claw_core_response_t;

#include "payload_function.inc"

static void check(bool incomplete, status_t status, const char *error, bool expected)
{
    claw_core_request_t request = {.request_id = 7, .session_id = "session-1"};
    claw_core_response_t response = {
        .status = status, .error_message = error, .incomplete = incomplete};
    char *json = NULL;

    assert(build_response_payload_json(&request, &response, &json) == ESP_OK);
    cJSON *root = cJSON_Parse(json);
    assert(root);
    cJSON *flag = cJSON_GetObjectItem(root, "incomplete");
    assert(cJSON_IsBool(flag) && cJSON_IsTrue(flag) == expected);
    assert(cJSON_GetObjectItem(root, "request_id")->valueint == 7);
    assert(strcmp(cJSON_GetObjectItem(root, "session_id")->valuestring, "session-1") == 0);
    cJSON_Delete(root);
    free(json);
}

int main(void)
{
    check(true, CLAW_CORE_RESPONSE_STATUS_OK, NULL, true);
    check(false, CLAW_CORE_RESPONSE_STATUS_OK, NULL, false);
    check(true, CLAW_CORE_RESPONSE_STATUS_ERROR, "provider failed", true);
    puts("PASS: out_message payload carries the incomplete flag for every status");
    return 0;
}
