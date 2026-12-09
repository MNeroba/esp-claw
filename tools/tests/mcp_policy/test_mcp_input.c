/* Exercise the exact request parser extracted from the production client. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "cap_mcp_policy.h"

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_NOT_ALLOWED 0x10d
#define MCP_MDNS_DEFAULT_ENDPOINT "mcp"
#include "mcp_input.inc"

#define URL "http://server.local:18791"
#define ORIGIN_FIELD "\"server_url\":\"" URL "\""

static int call(const char *input, bool list)
{
    char url[CAP_MCP_URL_LEN], endpoint[CAP_MCP_ENDPOINT_LEN], cursor[128], tool[CAP_MCP_TOOL_LEN];
    cJSON *args = (void *)(uintptr_t)1;
    int err = cap_mcp_parse_common_input(input, url, sizeof(url), endpoint, sizeof(endpoint),
              list ? cursor : NULL, list ? sizeof(cursor) : 0,
              list ? NULL : tool, list ? 0 : sizeof(tool), list ? NULL : &args);
    if (!list) {
        if (err == ESP_OK) { assert(cJSON_IsObject(args)); cJSON_Delete(args); }
        else assert(args == NULL);
    }
    return err;
}

int main(void)
{
    assert(call("{" ORIGIN_FIELD "}", true) == ESP_ERR_NOT_ALLOWED);
    assert(cap_mcp_client_set_policy(URL "|mcp|read\nhttp://other.local|mcp|-") == ESP_OK);
    assert(cap_mcp_client_set_policy(URL "|mcp|read\nhttp://other.local|mcp|-") == ESP_OK);
    assert(cap_mcp_client_set_policy("") == ESP_ERR_INVALID_STATE);
    assert(call("{" ORIGIN_FIELD "}", true) == ESP_OK);
    assert(call("{" ORIGIN_FIELD ",\"tool_name\":\"read\"}", false) == ESP_OK);
    assert(call("{" ORIGIN_FIELD ",\"tool_name\":\"read\",\"arguments\":{\"x\":1}}", false) == ESP_OK);
    assert(call("{" ORIGIN_FIELD ",\"tool_name\":\"write\"}", false) == ESP_ERR_NOT_ALLOWED);
    assert(call("{" ORIGIN_FIELD ",\"endpoint\":\"else\"}", true) == ESP_ERR_NOT_ALLOWED);
    assert(call("{\"server_url\":\"http://other.local\"}", true) == ESP_OK);
    assert(call("{\"server_url\":\"http://other.local\",\"tool_name\":\"read\"}", false) == ESP_ERR_NOT_ALLOWED);
    const char *bad[] = {NULL,"", "[]", "{}", "{" ORIGIN_FIELD "} trailing", "{" ORIGIN_FIELD ",\"endpoint\":42}",
        "{" ORIGIN_FIELD ",\"endpoint\":\"\"}", "{" ORIGIN_FIELD ",\"cursor\":false}", "{\"server_url\":42}"};
    for (size_t i=0; i<sizeof(bad)/sizeof(*bad); ++i) assert(call(bad[i], true) == ESP_ERR_INVALID_ARG);
    assert(call("{" ORIGIN_FIELD ",\"tool_name\":\"read\",\"arguments\":[]}", false) == ESP_ERR_INVALID_ARG);
    assert(call("{" ORIGIN_FIELD ",\"tool_name\":\"read\",\"arguments\":null}", false) == ESP_ERR_INVALID_ARG);
    assert(call("{" ORIGIN_FIELD "}", false) == ESP_ERR_INVALID_ARG);
    char large[512], input[700];
    memset(large, 'a', sizeof(large)-1); large[sizeof(large)-1] = 0;
    const char *fields[] = {"endpoint", "cursor"};
    for (size_t i=0; i<2; ++i) {
        snprintf(input, sizeof(input), "{" ORIGIN_FIELD ",\"%s\":\"%s\"}", fields[i], large);
        assert(call(input, true) == ESP_ERR_INVALID_ARG);
    }
    snprintf(input, sizeof(input), "{\"server_url\":\"http://%s\"}", large);
    assert(call(input, true) == ESP_ERR_INVALID_ARG);
    snprintf(input, sizeof(input), "{" ORIGIN_FIELD ",\"tool_name\":\"%s\"}", large);
    assert(call(input, false) == ESP_ERR_INVALID_ARG);
    puts("PASS: actual MCP input parser, immutable policy, default deny, exact arguments and no truncation");
    return 0;
}
