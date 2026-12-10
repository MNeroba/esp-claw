/* Exercise the exact production response callback with synthetic SDK payloads. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "cap_mcp_response.h"

const char *esp_err_to_name(int err)
{
    switch (err) {
    case ESP_ERR_TIMEOUT:
        return "ESP_ERR_TIMEOUT";
    case ESP_ERR_INVALID_RESPONSE:
        return "ESP_ERR_INVALID_RESPONSE";
    default:
        return "ESP_ERR_UNKNOWN";
    }
}

#include "mcp_callback.inc"

static cap_mcp_response_ctx_t invoke(cap_mcp_method_t method, int error_code, const char *payload)
{
    cap_mcp_response_ctx_t ctx = {0};

    ctx.method = method;
    esp_err_t err = cap_mcp_mgr_response_cb(error_code, "ep", payload, &ctx, 7);

    assert(ctx.err == err);
    return ctx;
}

static void expect_invalid(cap_mcp_method_t method, int error_code, const char *payload)
{
    cap_mcp_response_ctx_t ctx = invoke(method, error_code, payload);

    assert(ctx.err == ESP_ERR_INVALID_RESPONSE);
    cJSON_Delete(ctx.result);
}

static cap_mcp_response_ctx_t expect_ok(cap_mcp_method_t method, int error_code,
                                        const char *payload)
{
    cap_mcp_response_ctx_t ctx = invoke(method, error_code, payload);

    assert(ctx.err == ESP_OK);
    assert(cJSON_IsObject(ctx.result));
    assert(cJSON_GetObjectItemCaseSensitive(ctx.result, "error_message") == NULL);
    return ctx;
}

static const char *error_message_of(const cJSON *result)
{
    const cJSON *message = cJSON_GetObjectItemCaseSensitive(result, "error_message");

    assert(cJSON_IsString(message));
    return cJSON_GetStringValue(message);
}

/* Protocol errors keep the established shape: ESP_OK plus error_message. */
static cap_mcp_response_ctx_t expect_error_payload(cap_mcp_method_t method,
                                                   int error_code,
                                                   const char *payload)
{
    cap_mcp_response_ctx_t ctx = invoke(method, error_code, payload);

    assert(ctx.err == ESP_OK);
    assert(cJSON_IsObject(ctx.result));
    (void)error_message_of(ctx.result);
    return ctx;
}

static void test_result_payloads(void)
{
    cap_mcp_response_ctx_t ctx;

    ctx = expect_ok(CAP_MCP_METHOD_TOOLS_LIST, 0, "{\"tools\":[]}");
    assert(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(ctx.result, "tools")));
    cJSON_Delete(ctx.result);

    ctx = expect_ok(CAP_MCP_METHOD_TOOLS_LIST, 0,
                    "{\"tools\":[{\"name\":\"read\"}],\"nextCursor\":\"page-2\"}");
    assert(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(ctx.result, "tools")));
    cJSON_Delete(ctx.result);

    ctx = expect_ok(CAP_MCP_METHOD_TOOLS_CALL, 0, "{\"content\":[]}");
    cJSON_Delete(ctx.result);

    ctx = expect_ok(CAP_MCP_METHOD_TOOLS_CALL, 0,
                    "{\"content\":[{\"type\":\"text\",\"text\":\"ok\"}]}");
    cJSON_Delete(ctx.result);

    ctx = expect_ok(CAP_MCP_METHOD_TOOLS_CALL, 0,
                    "{\"content\":[{\"type\":\"image\",\"data\":\"eA==\"}]}");
    cJSON_Delete(ctx.result);

    ctx = expect_ok(CAP_MCP_METHOD_TOOLS_CALL, 1,
                    "{\"content\":[{\"type\":\"text\",\"text\":\"boom\"}],\"isError\":true}");
    assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(ctx.result, "isError")));
    cJSON_Delete(ctx.result);

    ctx = expect_ok(CAP_MCP_METHOD_INITIALIZE, 0,
                    "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},"
                    "\"serverInfo\":{\"name\":\"s\",\"version\":\"1\"}}");
    cJSON_Delete(ctx.result);
}

static void test_missing_or_malformed_result(void)
{
    expect_invalid(CAP_MCP_METHOD_TOOLS_LIST, 0, NULL);
    expect_invalid(CAP_MCP_METHOD_TOOLS_LIST, 0, "");
    expect_invalid(CAP_MCP_METHOD_TOOLS_LIST, 0, "{");
    expect_invalid(CAP_MCP_METHOD_TOOLS_LIST, 0, "[]");
    expect_invalid(CAP_MCP_METHOD_TOOLS_LIST, 0, "{}");
    expect_invalid(CAP_MCP_METHOD_TOOLS_LIST, 0, "{\"tools\":[],\"nextCursor\":7}");
    expect_invalid(CAP_MCP_METHOD_TOOLS_LIST, 0, "{\"tools\":[{\"description\":\"no name\"}]}");
    expect_invalid(CAP_MCP_METHOD_TOOLS_LIST, 0, "{\"tools\":[]} trailing");
    expect_invalid(CAP_MCP_METHOD_TOOLS_CALL, 0, "{}");
    expect_invalid(CAP_MCP_METHOD_TOOLS_CALL, 0, "{\"content\":{}}");
    expect_invalid(CAP_MCP_METHOD_TOOLS_CALL, 0,
                   "{\"content\":[{\"type\":\"text\"}]}");
    expect_invalid(CAP_MCP_METHOD_TOOLS_CALL, 0, "{\"content\":[],\"isError\":1}");
    expect_invalid(CAP_MCP_METHOD_INITIALIZE, 0, "{\"capabilities\":{}}");
    expect_invalid(CAP_MCP_METHOD_INITIALIZE, 0,
                   "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},"
                   "\"serverInfo\":{\"name\":\"s\"}}");
}

static void test_envelopes(void)
{
    cap_mcp_response_ctx_t ctx;

    ctx = expect_ok(CAP_MCP_METHOD_TOOLS_LIST, 0,
                    "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"tools\":[]}}");
    assert(cJSON_GetObjectItemCaseSensitive(ctx.result, "jsonrpc") == NULL);
    assert(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(ctx.result, "tools")));
    cJSON_Delete(ctx.result);

    ctx = expect_ok(CAP_MCP_METHOD_TOOLS_CALL, 0,
                    "{\"jsonrpc\":\"2.0\",\"id\":\"a\",\"result\":{\"content\":[]}}");
    cJSON_Delete(ctx.result);

    ctx = expect_ok(CAP_MCP_METHOD_INITIALIZE, 0,
                    "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"protocolVersion\":\"2025-06-18\","
                    "\"capabilities\":{},\"serverInfo\":{\"name\":\"s\",\"version\":\"1\"}}}");
    cJSON_Delete(ctx.result);

    ctx = expect_error_payload(CAP_MCP_METHOD_TOOLS_LIST, 0,
                               "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":"
                               "{\"code\":-32601,\"message\":\"Method not found\"}}");
    assert(strcmp(error_message_of(ctx.result), "Method not found") == 0);
    cJSON_Delete(ctx.result);

    ctx = expect_error_payload(CAP_MCP_METHOD_TOOLS_CALL, 0,
                               "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-32603}}");
    assert(strcmp(error_message_of(ctx.result), "Unknown MCP protocol error") == 0);
    cJSON_Delete(ctx.result);

    const char *malformed[] = {
        "{\"jsonrpc\":\"2.0\",\"id\":1}",
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":null}",
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"tools\":[]},\"error\":{\"code\":-1}}",
        "{\"jsonrpc\":\"1.0\",\"id\":1,\"result\":{\"tools\":[]}}",
        "{\"jsonrpc\":\"2.0\",\"result\":{\"tools\":[]}}",
        "{\"result\":{\"tools\":[]}}",
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":\"bad\"}",
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"tools\":[{}]}}",
    };
    for (size_t i = 0; i < sizeof(malformed) / sizeof(malformed[0]); ++i) {
        expect_invalid(CAP_MCP_METHOD_TOOLS_LIST, 0, malformed[i]);
    }
}

static void test_protocol_and_transport_errors(void)
{
    cap_mcp_response_ctx_t ctx;

    ctx = expect_error_payload(CAP_MCP_METHOD_TOOLS_LIST, -32601, "Method not found");
    assert(strcmp(error_message_of(ctx.result), "Method not found") == 0);
    cJSON_Delete(ctx.result);

    ctx = expect_error_payload(CAP_MCP_METHOD_TOOLS_LIST, -32603, NULL);
    assert(strcmp(error_message_of(ctx.result), "Unknown MCP protocol error") == 0);
    cJSON_Delete(ctx.result);

    ctx = expect_error_payload(CAP_MCP_METHOD_TOOLS_CALL, ESP_ERR_TIMEOUT, NULL);
    assert(strcmp(error_message_of(ctx.result), "ESP_ERR_TIMEOUT") == 0);
    cJSON_Delete(ctx.result);
}

int main(void)
{
    test_result_payloads();
    test_missing_or_malformed_result();
    test_envelopes();
    test_protocol_and_transport_errors();
    puts("PASS: actual MCP response callback rejects missing/malformed results and handles envelopes");
    return 0;
}
