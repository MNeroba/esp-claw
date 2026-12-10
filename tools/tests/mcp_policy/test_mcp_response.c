/* Method-aware MCP result validation and bounded presentation seam. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "cap_mcp_response.h"

#define RU_TEXT "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82, \xD0\xBC\xD0\xB8\xD1\x80!"

static cJSON *parse_json(const char *json)
{
    cJSON *root = cJSON_Parse(json);

    assert(root);
    return root;
}

static cap_mcp_result_status_t validate_json(cap_mcp_method_t method, const char *json)
{
    cJSON *root = parse_json(json);
    cap_mcp_result_status_t status = cap_mcp_validate_result(method, root);

    cJSON_Delete(root);
    return status;
}

static esp_err_t format_list_json(const char *json, char *output, size_t output_size)
{
    cJSON *root = parse_json(json);
    esp_err_t err = cap_mcp_format_tools_list(root, output, output_size);

    cJSON_Delete(root);
    return err;
}

static esp_err_t format_call_json(const char *json, char *output, size_t output_size)
{
    cJSON *root = parse_json(json);
    esp_err_t err = cap_mcp_format_tool_call(root, output, output_size);

    cJSON_Delete(root);
    return err;
}

static bool valid_utf8(const char *text)
{
    const unsigned char *cursor = (const unsigned char *)text;

    while (*cursor) {
        size_t length;

        if (*cursor < 0x80) {
            ++cursor;
            continue;
        }
        if ((*cursor & 0xE0) == 0xC0 && *cursor >= 0xC2) {
            length = 2;
        } else if ((*cursor & 0xF0) == 0xE0) {
            length = 3;
        } else if ((*cursor & 0xF8) == 0xF0 && *cursor <= 0xF4) {
            length = 4;
        } else {
            return false;
        }
        for (size_t i = 1; i < length; ++i) {
            if ((cursor[i] & 0xC0) != 0x80) {
                return false;
            }
        }
        if (length == 3 && *cursor == 0xE0 && cursor[1] < 0xA0) {
            return false;
        }
        if (length == 3 && *cursor == 0xED && cursor[1] >= 0xA0) {
            return false;
        }
        if (length == 4 && *cursor == 0xF0 && cursor[1] < 0x90) {
            return false;
        }
        if (length == 4 && *cursor == 0xF4 && cursor[1] > 0x8F) {
            return false;
        }
        cursor += length;
    }
    return true;
}

static bool ends_with_status(const char *output)
{
    const char *line = strrchr(output, '\n');
    size_t length;

    line = line ? line + 1 : output;
    length = strlen(line);
    return length >= 3 && line[0] == '[' && line[length - 1] == ']' &&
           strncmp(line, "[mcp-status: ", 13) == 0;
}

static void test_validation(void)
{
    assert(cap_mcp_validate_result(CAP_MCP_METHOD_INITIALIZE, NULL) ==
           CAP_MCP_RESULT_MALFORMED);
    cJSON *array = parse_json("[]");
    assert(cap_mcp_validate_result(CAP_MCP_METHOD_TOOLS_LIST, array) ==
           CAP_MCP_RESULT_MALFORMED);
    cJSON_Delete(array);

    assert(validate_json(CAP_MCP_METHOD_INITIALIZE,
        "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},\"serverInfo\":{\"name\":\"s\",\"version\":\"1\"}}")
        == CAP_MCP_RESULT_VALID);
    assert(validate_json(CAP_MCP_METHOD_INITIALIZE,
        "{\"protocolVersion\":\"2025-06-18\",\"serverInfo\":{\"name\":\"s\",\"version\":\"1\"}}")
        == CAP_MCP_RESULT_MALFORMED);
    assert(validate_json(CAP_MCP_METHOD_INITIALIZE,
        "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},\"serverInfo\":{\"name\":\"s\"}}")
        == CAP_MCP_RESULT_MALFORMED);
    assert(validate_json(CAP_MCP_METHOD_INITIALIZE,
        "{\"protocolVersion\":\"\",\"capabilities\":{},\"serverInfo\":{\"name\":\"s\",\"version\":\"1\"}}")
        == CAP_MCP_RESULT_MALFORMED);
    assert(validate_json(CAP_MCP_METHOD_INITIALIZE,
        "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},\"serverInfo\":{\"name\":7,\"version\":\"1\"}}")
        == CAP_MCP_RESULT_MALFORMED);

    assert(validate_json(CAP_MCP_METHOD_TOOLS_LIST, "{\"tools\":[]}") == CAP_MCP_RESULT_VALID);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_LIST,
                         "{\"tools\":[{\"name\":\"alpha\"}]}") == CAP_MCP_RESULT_VALID);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_LIST,
                         "{\"tools\":[],\"nextCursor\":\"p2\"}") == CAP_MCP_RESULT_VALID);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_LIST, "{}") == CAP_MCP_RESULT_MALFORMED);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_LIST, "{\"tools\":{}}") == CAP_MCP_RESULT_MALFORMED);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_LIST, "{\"tools\":[{}]}") == CAP_MCP_RESULT_MALFORMED);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_LIST, "{\"tools\":[{\"name\":\"\"}]}")
        == CAP_MCP_RESULT_MALFORMED);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_LIST, "{\"tools\":[{\"name\":\"a\",\"description\":1}]}")
        == CAP_MCP_RESULT_MALFORMED);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_LIST, "{\"tools\":[],\"nextCursor\":1}")
        == CAP_MCP_RESULT_MALFORMED);

    assert(validate_json(CAP_MCP_METHOD_TOOLS_CALL, "{\"content\":[]}") == CAP_MCP_RESULT_VALID);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_CALL,
                         "{\"content\":[{\"type\":\"text\",\"text\":\"x\"}]}") == CAP_MCP_RESULT_VALID);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_CALL,
                         "{\"content\":[{\"type\":\"image\",\"data\":\"x\"}]}") == CAP_MCP_RESULT_VALID);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_CALL,
                         "{\"structuredContent\":{\"x\":1}}") == CAP_MCP_RESULT_UNSUPPORTED);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_CALL, "{}") == CAP_MCP_RESULT_MALFORMED);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_CALL, "{\"content\":{}}")
        == CAP_MCP_RESULT_MALFORMED);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_CALL,
                         "{\"content\":[{\"type\":\"text\"}]}") == CAP_MCP_RESULT_MALFORMED);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_CALL,
                         "{\"content\":[{\"type\":\"text\",\"text\":1}]}") == CAP_MCP_RESULT_MALFORMED);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_CALL,
                         "{\"content\":[],\"isError\":\"yes\"}") == CAP_MCP_RESULT_MALFORMED);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_CALL,
                         "{\"content\":[],\"isError\":true}") == CAP_MCP_RESULT_VALID);
    assert(validate_json(CAP_MCP_METHOD_TOOLS_CALL,
                         "{\"content\":[],\"structuredContent\":5}") == CAP_MCP_RESULT_MALFORMED);
}

static void test_envelopes(void)
{
    const cJSON *result = NULL;
    const cJSON *error = NULL;
    cJSON *root;

    root = parse_json("{\"tools\":[]}");
    assert(cap_mcp_unwrap_response(root, &result, &error) == CAP_MCP_ENVELOPE_RESULT);
    assert(result == root && error == NULL);
    cJSON_Delete(root);

    root = parse_json("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"tools\":[]}}");
    assert(cap_mcp_unwrap_response(root, &result, &error) == CAP_MCP_ENVELOPE_RESULT);
    assert(result != root && cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(result, "tools")));
    cJSON_Delete(root);

    root = parse_json("{\"jsonrpc\":\"2.0\",\"id\":\"a\",\"error\":{\"code\":-32601,\"message\":\"nope\"}}");
    assert(cap_mcp_unwrap_response(root, &result, &error) == CAP_MCP_ENVELOPE_ERROR);
    assert(result == NULL && cJSON_IsObject(error));
    cJSON_Delete(root);

    const char *malformed[] = {
        "{\"jsonrpc\":\"2.0\",\"id\":1}",
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"tools\":[]},\"error\":{\"code\":-1}}",
        "{\"jsonrpc\":\"1.0\",\"id\":1,\"result\":{\"tools\":[]}}",
        "{\"jsonrpc\":\"2.0\",\"result\":{\"tools\":[]}}",
        "{\"result\":{\"tools\":[]}}",
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[]}",
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":\"bad\"}",
        "{\"jsonrpc\":2,\"id\":1,\"result\":{\"tools\":[]}}",
    };
    for (size_t i = 0; i < sizeof(malformed) / sizeof(malformed[0]); ++i) {
        root = parse_json(malformed[i]);
        assert(cap_mcp_unwrap_response(root, &result, &error) ==
               CAP_MCP_ENVELOPE_MALFORMED);
        cJSON_Delete(root);
    }
}

static void test_list_outputs(void)
{
    char output[768];
    char json[1024];
    char cursor[130];

    assert(format_list_json("{\"tools\":[]}", output, sizeof(output)) == ESP_OK);
    assert(strcmp(output, "(no tools)\n[mcp-status: complete]") == 0);
    assert(ends_with_status(output));

    assert(format_list_json(
        "{\"tools\":[{\"name\":\"alpha\",\"description\":\"first\"},{\"name\":\"beta\"}]}",
        output, sizeof(output)) == ESP_OK);
    assert(strcmp(output, "- alpha: first\n- beta: \n[mcp-status: complete]") == 0);

    assert(format_list_json("{}", output, sizeof(output)) == ESP_ERR_INVALID_RESPONSE);
    assert(strncmp(output, "Error: malformed MCP tools/list result",
                   strlen("Error: malformed MCP tools/list result")) == 0);

    assert(format_list_json(
        "{\"tools\":[{\"name\":\"alpha\"}],\"nextCursor\":\"page-2\"}",
        output, sizeof(output)) == ESP_OK);
    assert(strcmp(output, "- alpha: \n[mcp-status: partial; nextCursor=page-2]") == 0);

    memset(cursor, 'c', CAP_MCP_CURSOR_MAX);
    cursor[CAP_MCP_CURSOR_MAX] = '\0';
    snprintf(json, sizeof(json), "{\"tools\":[],\"nextCursor\":\"%s\"}", cursor);
    assert(format_list_json(json, output, sizeof(output)) == ESP_OK);
    assert(strstr(output, cursor) != NULL);
    assert(strstr(output, "nextCursor=") != NULL);

    /* Exactly one byte over the request parser bound is not usable. */
    memset(cursor, 'c', CAP_MCP_CURSOR_MAX + 1);
    cursor[CAP_MCP_CURSOR_MAX + 1] = '\0';
    snprintf(json, sizeof(json), "{\"tools\":[],\"nextCursor\":\"%s\"}", cursor);
    assert(format_list_json(json, output, sizeof(output)) == ESP_OK);
    assert(strstr(output, "nextCursor=too-long") != NULL);
    assert(strstr(output, cursor) == NULL);

    assert(format_list_json(
        "{\"tools\":[],\"nextCursor\":\"page\\n2\"}", output, sizeof(output)) == ESP_OK);
    assert(strstr(output, "nextCursor=not-printable") != NULL);
    assert(ends_with_status(output));

    /* A clipped page still preserves a fully usable pagination cursor. */
    assert(format_list_json(
        "{\"tools\":[{\"name\":\"a\"},{\"name\":\"b\"}],\"nextCursor\":\"page-2\"}",
        output, 184) == ESP_OK);
    assert(strstr(output, "- a: \n") != NULL);
    assert(strstr(output, "- b: ") == NULL);
    assert(strstr(output, "[mcp-status: truncated; nextCursor=page-2]") != NULL);

    assert(format_list_json("{\"tools\":[],\"nextCursor\":\"\"}", output,
                            sizeof(output)) == ESP_OK);
    assert(strcmp(output, "(no tools)\n[mcp-status: complete]") == 0);

    char long_description[700];
    memset(long_description, 'd', sizeof(long_description) - 1);
    long_description[sizeof(long_description) - 1] = '\0';
    snprintf(json, sizeof(json),
             "{\"tools\":[{\"name\":\"huge\",\"description\":\"%s\"}]}", long_description);
    assert(format_list_json(json, output, 256) == ESP_OK);
    assert(strcmp(output, "[mcp-status: truncated]") == 0);
    assert(valid_utf8(output));

    const char *fit_json =
        "{\"tools\":[{\"name\":\"alpha\",\"description\":\"first\"}]}";
    size_t fit = 0;
    for (size_t size = 32; size < 1024; ++size) {
        char probe[1024];

        if (format_list_json(fit_json, probe, size) == ESP_OK &&
            strstr(probe, "[mcp-status: complete]") != NULL &&
            strstr(probe, "- alpha: first\n") != NULL) {
            fit = size;
            break;
        }
    }
    assert(fit > 32);
    assert(format_list_json(fit_json, output, fit - 1) == ESP_OK);
    assert(strstr(output, "[mcp-status: complete]") == NULL);
    assert(strstr(output, "truncated") != NULL);
    assert(ends_with_status(output));
}

static void test_call_outputs(void)
{
    char output[768];
    char json[1300];

    assert(format_call_json("{\"content\":[]}", output, sizeof(output)) == ESP_OK);
    assert(strcmp(output, "(empty)\n[mcp-status: complete]") == 0);

    assert(format_call_json(
        "{\"content\":[{\"type\":\"text\",\"text\":\"Hello\"}]}",
        output, sizeof(output)) == ESP_OK);
    assert(strcmp(output, "Hello\n[mcp-status: complete]") == 0);

    assert(format_call_json(
        "{\"content\":[{\"type\":\"text\",\"text\":\"alpha\"},{\"type\":\"text\",\"text\":\"beta\"}]}",
        output, sizeof(output)) == ESP_OK);
    assert(strcmp(output, "alpha\nbeta\n[mcp-status: complete]") == 0);

    assert(format_call_json(
        "{\"content\":[{\"type\":\"text\",\"text\":\"ok\"},{\"type\":\"image\",\"data\":\"x\"}]}",
        output, sizeof(output)) == ESP_OK);
    assert(strcmp(output, "ok\n[mcp-status: partial; unsupported=1]") == 0);

    assert(format_call_json(
        "{\"content\":[{\"type\":\"text\",\"text\":\"ok\"}],\"structuredContent\":{\"x\":1}}",
        output, sizeof(output)) == ESP_OK);
    assert(strstr(output, "unsupported=1") != NULL);

    assert(format_call_json(
        "{\"content\":[{\"type\":\"image\",\"data\":\"x\"}]}",
        output, sizeof(output)) == ESP_ERR_NOT_SUPPORTED);
    assert(strncmp(output, "Error: MCP tool result has no supported text content",
                   strlen("Error: MCP tool result has no supported text content")) == 0);
    assert(strstr(output, "[mcp-status: unsupported]") != NULL);
    assert(ends_with_status(output));

    assert(format_call_json("{\"structuredContent\":{\"x\":1}}", output, sizeof(output)) ==
           ESP_ERR_NOT_SUPPORTED);
    assert(strncmp(output, "Error:", 6) == 0);
    assert(strstr(output, "[mcp-status: unsupported]") != NULL);

    assert(format_call_json(
        "{\"content\":[{\"type\":\"text\",\"text\":\"boom\"}],\"isError\":true}",
        output, sizeof(output)) == ESP_FAIL);
    assert(strcmp(output, "Error: boom\n[mcp-status: complete]") == 0);

    assert(format_call_json("{\"content\":[],\"isError\":true}", output, sizeof(output)) == ESP_FAIL);
    assert(strcmp(output, "Error: Tool returned application error\n[mcp-status: complete]") == 0);

    assert(format_call_json(
        "{\"content\":[{\"type\":\"image\",\"data\":\"x\"}],\"isError\":true}",
        output, sizeof(output)) == ESP_FAIL);
    assert(strstr(output, "non-text content") != NULL);
    assert(strstr(output, "unsupported=1") != NULL);

    assert(format_call_json("{}", output, sizeof(output)) == ESP_ERR_INVALID_RESPONSE);
    assert(strncmp(output, "Error: malformed MCP tools/call result",
                   strlen("Error: malformed MCP tools/call result")) == 0);
    assert(format_call_json("{\"content\":[{\"type\":\"text\"}]}", output, sizeof(output)) ==
           ESP_ERR_INVALID_RESPONSE);

    /* Invalid UTF-8 from a server is replaced, never copied or split raw. */
    assert(format_call_json(
        "{\"content\":[{\"type\":\"text\",\"text\":\"a\xFF" "b\"}]}",
        output, sizeof(output)) == ESP_OK);
    assert(strcmp(output, "a?b\n[mcp-status: complete]") == 0);
    assert(valid_utf8(output));

    char tiny[16];
    assert(format_call_json("{\"content\":[{\"type\":\"text\",\"text\":\"x\"}]}",
                            tiny, sizeof(tiny)) == ESP_ERR_INVALID_SIZE);
    assert(strncmp(tiny, "Error:", 6) == 0);
    assert(cap_mcp_format_tool_call(NULL, tiny, sizeof(tiny)) == ESP_ERR_INVALID_ARG);
    assert(cap_mcp_format_tools_list(NULL, tiny, sizeof(tiny)) == ESP_ERR_INVALID_ARG);

    /* Exact-fit and UTF-8 boundary checks for non-ASCII text. */
    snprintf(json, sizeof(json),
             "{\"content\":[{\"type\":\"text\",\"text\":\"%s\"}]}", RU_TEXT);
    size_t fit = 0;
    for (size_t size = 32; size < 1024; ++size) {
        char probe[1024];

        if (format_call_json(json, probe, size) == ESP_OK &&
            strstr(probe, "[mcp-status: complete]") != NULL &&
            strstr(probe, RU_TEXT) != NULL) {
            fit = size;
            break;
        }
    }
    assert(fit > 32);
    assert(format_call_json(json, output, fit - 1) == ESP_OK);
    assert(strstr(output, "[mcp-status: complete]") == NULL);
    assert(strstr(output, "truncated") != NULL);
    assert(valid_utf8(output));
    assert(ends_with_status(output));

    char oversized[1100];
    memset(oversized, 'A', sizeof(oversized) - 1);
    oversized[sizeof(oversized) - 1] = '\0';
    snprintf(json, sizeof(json),
             "{\"content\":[{\"type\":\"text\",\"text\":\"%s\"}]}", oversized);
    assert(format_call_json(json, output, 256) == ESP_OK);
    assert(strstr(output, "truncated") != NULL);
    assert(ends_with_status(output));
    assert(valid_utf8(output));
}

int main(void)
{
    test_validation();
    test_envelopes();
    test_list_outputs();
    test_call_outputs();
    puts("PASS: MCP method schemas, JSON-RPC envelopes, UTF-8 clipping and complete/partial/truncated status");
    return 0;
}
