/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdlib.h>
#include <string.h>

#include "esp_http_client.h"
#include "esp_mcp_mgr.h"
#include "sdkconfig.h"
#if CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include "esp_crt_bundle.h"
#endif
#include "cap_mcp_client.h"
#include "cap_mcp_response.h"

#include "cap_mcp_client_priv.h"

#define CAP_MCP_HTTP_TIMEOUT_MS    20000

/* Immutable after capability registration. The app loads this at boot. */
static char s_policy[CAP_MCP_POLICY_LEN];
static bool s_policy_set;

esp_err_t cap_mcp_client_set_policy(const char *policy)
{
    if (!cap_mcp_policy_valid(policy)) return ESP_ERR_INVALID_ARG;
    if (s_policy_set) return strcmp(s_policy, policy) == 0 ? ESP_OK : ESP_ERR_INVALID_STATE;
    memcpy(s_policy, policy, strlen(policy) + 1);
    s_policy_set = true;
    return ESP_OK;
}

/* Copy a JSON field only if its entire value fits. Optional fields use
 * their explicit default when absent, not when present with a wrong type. */
static bool read_string(const cJSON *input, const char *key, char *out, size_t capacity,
                        const char *fallback, bool allow_empty)
{
    if (!out || !capacity) return false;
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(input, key);
    const char *value = item ? cJSON_GetStringValue(item) : fallback;
    if (!value || (!allow_empty && !*value) || strlen(value) >= capacity) return false;
    memcpy(out, value, strlen(value) + 1);
    return true;
}

static esp_err_t cap_mcp_parse_common_input(const char *input_json,
                                            char *server_url_buf,
                                            size_t server_url_buf_size,
                                            char *endpoint_buf,
                                            size_t endpoint_buf_size,
                                            char *cursor_buf,
                                            size_t cursor_buf_size,
                                            char *tool_name_buf,
                                            size_t tool_name_buf_size,
                                            cJSON **arguments_out)
{
    if (arguments_out) *arguments_out = NULL;
    cJSON *input = input_json ? cJSON_ParseWithOpts(input_json, NULL, 1) : NULL;
    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (!cJSON_IsObject(input)) goto cleanup;
    if (!read_string(input, "server_url", server_url_buf, server_url_buf_size, NULL, false) ||
        !read_string(input, "endpoint", endpoint_buf, endpoint_buf_size,
                     MCP_MDNS_DEFAULT_ENDPOINT, false) ||
        (cursor_buf && !read_string(input, "cursor", cursor_buf, cursor_buf_size, "", true)) ||
        (tool_name_buf && !read_string(input, "tool_name", tool_name_buf,
                                       tool_name_buf_size, NULL, false))) goto cleanup;

    /* Authorization happens before allocating arguments or opening a socket. */
    if (!cap_mcp_policy_allows(s_policy, server_url_buf, endpoint_buf, tool_name_buf)) {
        err = ESP_ERR_NOT_ALLOWED;
        goto cleanup;
    }
    if (arguments_out) {
        cJSON *arguments = cJSON_GetObjectItemCaseSensitive(input, "arguments");
        if (arguments && !cJSON_IsObject(arguments)) goto cleanup;
        *arguments_out = arguments ? cJSON_DetachItemViaPointer(input, arguments) : cJSON_CreateObject();
        if (!*arguments_out) {
            err = ESP_ERR_NO_MEM;
            goto cleanup;
        }
    }
    err = ESP_OK;
cleanup:
    cJSON_Delete(input);
    return err;
}

/* --- response callback host-test seam -----------------------------------
 * The typed callback below is extracted verbatim by the host test runner so
 * synthetic SDK callback payloads exercise the exact production validation.
 */
typedef struct {
    cJSON *result;
    esp_err_t err;
    cap_mcp_method_t method;
} cap_mcp_response_ctx_t;

static esp_err_t cap_mcp_mgr_response_cb(int error_code,
                                         const char *ep_name,
                                         const char *resp_json,
                                         void *user_ctx,
                                         uint32_t jsonrpc_request_id)
{
    cap_mcp_response_ctx_t *ctx = (cap_mcp_response_ctx_t *)user_ctx;

    (void)ep_name;
    (void)jsonrpc_request_id;

    if (!ctx) {
        return ESP_ERR_INVALID_ARG;
    }
    cJSON_Delete(ctx->result);
    ctx->result = cJSON_CreateObject();
    if (!ctx->result) {
        ctx->err = ESP_ERR_NO_MEM;
        return ctx->err;
    }

    if (error_code == 0 || error_code == 1) {
        if (!resp_json || !resp_json[0]) {
            ctx->err = ESP_ERR_INVALID_RESPONSE;
            return ctx->err;
        }
        {
            cJSON *parsed = cJSON_ParseWithOpts(resp_json, NULL, 1);
            const cJSON *result = NULL;
            const cJSON *jsonrpc_error = NULL;
            cap_mcp_envelope_status_t envelope;

            if (!cJSON_IsObject(parsed)) {
                cJSON_Delete(parsed);
                ctx->err = ESP_ERR_INVALID_RESPONSE;
                return ctx->err;
            }
            envelope = cap_mcp_unwrap_response(parsed, &result, &jsonrpc_error);
            if (envelope == CAP_MCP_ENVELOPE_MALFORMED) {
                cJSON_Delete(parsed);
                ctx->err = ESP_ERR_INVALID_RESPONSE;
                return ctx->err;
            }
            if (envelope == CAP_MCP_ENVELOPE_ERROR) {
                const char *message = cJSON_GetStringValue(
                    cJSON_GetObjectItemCaseSensitive(jsonrpc_error, "message"));

                cJSON_AddStringToObject(ctx->result,
                                        "error_message",
                                        (message && message[0]) ? message : "Unknown MCP protocol error");
                cJSON_Delete(parsed);
                ctx->err = ESP_OK;
                return ESP_OK;
            }
            if (cap_mcp_validate_result(ctx->method, result) ==
                CAP_MCP_RESULT_MALFORMED) {
                cJSON_Delete(parsed);
                ctx->err = ESP_ERR_INVALID_RESPONSE;
                return ctx->err;
            }
            if (result != parsed) {
                cJSON *detached = cJSON_DetachItemViaPointer(parsed, (cJSON *)result);

                cJSON_Delete(parsed);
                parsed = detached;
                if (!parsed) {
                    ctx->err = ESP_ERR_INVALID_RESPONSE;
                    return ctx->err;
                }
            }
            cJSON_Delete(ctx->result);
            ctx->result = parsed;
        }
        ctx->err = ESP_OK;
        return ESP_OK;
    }

    if (error_code < 0) {
        cJSON_AddStringToObject(ctx->result,
                                "error_message",
                                (resp_json && resp_json[0]) ? resp_json : "Unknown MCP protocol error");
        ctx->err = ESP_OK;
        return ESP_OK;
    }

    cJSON_AddStringToObject(ctx->result, "error_message", esp_err_to_name(error_code));
    ctx->err = ESP_OK;
    return ESP_OK;
}
/* --- end response callback host-test seam ------------------------------- */

static esp_err_t cap_mcp_init_remote_session(esp_mcp_mgr_handle_t mgr, const char *endpoint)
{
    cap_mcp_response_ctx_t ctx = {
        .method = CAP_MCP_METHOD_INITIALIZE,
    };
    esp_mcp_mgr_req_t req = {
        .ep_name = endpoint,
        .cb = cap_mcp_mgr_response_cb,
        .user_ctx = &ctx,
        .u.init = {
            .name = "esp-claw",
            .version = "1.0.0",
            .title = "ESP-Claw",
        },
    };
    esp_err_t err = esp_mcp_mgr_post_info_init(mgr, &req);

    if (err == ESP_OK) {
        err = ctx.err;
        if (err == ESP_OK && (!ctx.result ||
            cJSON_GetObjectItemCaseSensitive(ctx.result, "error_message"))) err = ESP_FAIL;
    }
    cJSON_Delete(ctx.result);
    return err;
}

static esp_err_t cap_mcp_mgr_create(const char *server_url,
                                    const char *endpoint,
                                    esp_mcp_mgr_handle_t *mgr_out)
{
    esp_err_t err;
    esp_http_client_config_t http_config = {
        .url = server_url,
        .timeout_ms = CAP_MCP_HTTP_TIMEOUT_MS,
        .buffer_size = 4096,
        /* Do not pool MCP handles: the shared pool can retry an ambiguous
         * POST and may retain a prior caller's transport configuration. */
        .keep_alive_enable = false,
        .disable_auto_redirect = true,
#if CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
        .crt_bundle_attach = esp_crt_bundle_attach,
#endif
    };
    esp_mcp_mgr_config_t mgr_config = {
        .transport = esp_mcp_transport_http_client,
        .config = &http_config,
    };

    if (!server_url || !server_url[0] || !endpoint || !endpoint[0] || !mgr_out) {
        return ESP_ERR_INVALID_ARG;
    }
    *mgr_out = 0;
#if !CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
    if (strncmp(server_url, "https://", 8) == 0) return ESP_ERR_NOT_SUPPORTED;
#endif

    err = esp_mcp_mgr_init(mgr_config, mgr_out);
    if (err != ESP_OK) {
        return err;
    }

    err = esp_mcp_mgr_start(*mgr_out);
    if (err != ESP_OK) {
        esp_mcp_mgr_deinit(*mgr_out);
        *mgr_out = 0;
        return err;
    }

    err = esp_mcp_mgr_register_endpoint(*mgr_out, endpoint, NULL);
    if (err != ESP_OK) {
        esp_mcp_mgr_stop(*mgr_out);
        esp_mcp_mgr_deinit(*mgr_out);
        *mgr_out = 0;
        return err;
    }

    err = cap_mcp_init_remote_session(*mgr_out, endpoint);
    if (err != ESP_OK) {
        esp_mcp_mgr_stop(*mgr_out);
        esp_mcp_mgr_deinit(*mgr_out);
        *mgr_out = 0;
    }
    return err;
}

static void cap_mcp_mgr_destroy(esp_mcp_mgr_handle_t mgr)
{
    if (mgr != 0) {
        esp_mcp_mgr_stop(mgr);
        esp_mcp_mgr_deinit(mgr);
    }
}

static esp_err_t cap_mcp_capture_result(cap_mcp_response_ctx_t *ctx, cJSON **result_out)
{
    if (!ctx || !result_out) {
        return ESP_ERR_INVALID_ARG;
    }
    if (ctx->err != ESP_OK) {
        cJSON_Delete(ctx->result);
        ctx->result = NULL;
        return ctx->err;
    }
    if (!ctx->result) {
        return ESP_FAIL;
    }

    *result_out = ctx->result;
    ctx->result = NULL;
    return ESP_OK;
}

esp_err_t cap_mcp_list_remote_tools(const char *input_json, cJSON **result_out)
{
    char server_url_buf[256];
    char endpoint_buf[64];
    char cursor_buf[CAP_MCP_CURSOR_MAX + 1];
    esp_mcp_mgr_handle_t mgr = 0;
    cap_mcp_response_ctx_t ctx = {
        .method = CAP_MCP_METHOD_TOOLS_LIST,
    };
    esp_mcp_mgr_req_t req = {0};
    esp_err_t err;

    if (!input_json || !result_out) {
        return ESP_ERR_INVALID_ARG;
    }
    *result_out = NULL;

    err = cap_mcp_parse_common_input(input_json,
                                     server_url_buf,
                                     sizeof(server_url_buf),
                                     endpoint_buf,
                                     sizeof(endpoint_buf),
                                     cursor_buf,
                                     sizeof(cursor_buf),
                                     NULL,
                                     0,
                                     NULL);
    if (err != ESP_OK) {
        return err;
    }

    err = cap_mcp_mgr_create(server_url_buf, endpoint_buf, &mgr);
    if (err != ESP_OK) {
        return err;
    }

    req.ep_name = endpoint_buf;
    req.cb = cap_mcp_mgr_response_cb;
    req.user_ctx = &ctx;
    req.u.list.cursor = cursor_buf[0] ? cursor_buf : NULL;
    req.u.list.limit = -1;

    err = esp_mcp_mgr_post_tools_list(mgr, &req);
    cap_mcp_mgr_destroy(mgr);
    if (err == ESP_OK) {
        err = cap_mcp_capture_result(&ctx, result_out);
    }
    cJSON_Delete(ctx.result);
    return err;
}

esp_err_t cap_mcp_call_remote_tool(const char *input_json, cJSON **result_out)
{
    char server_url_buf[256];
    char endpoint_buf[64];
    char tool_name_buf[128];
    cJSON *arguments = NULL;
    char *arguments_json = NULL;
    esp_mcp_mgr_handle_t mgr = 0;
    cap_mcp_response_ctx_t ctx = {
        .method = CAP_MCP_METHOD_TOOLS_CALL,
    };
    esp_mcp_mgr_req_t req = {0};
    esp_err_t err;

    if (!input_json || !result_out) {
        return ESP_ERR_INVALID_ARG;
    }
    *result_out = NULL;

    err = cap_mcp_parse_common_input(input_json,
                                     server_url_buf,
                                     sizeof(server_url_buf),
                                     endpoint_buf,
                                     sizeof(endpoint_buf),
                                     NULL,
                                     0,
                                     tool_name_buf,
                                     sizeof(tool_name_buf),
                                     &arguments);
    if (err != ESP_OK) {
        cJSON_Delete(arguments);
        return err;
    }

    arguments_json = cJSON_PrintUnformatted(arguments);
    cJSON_Delete(arguments);
    if (!arguments_json) {
        return ESP_ERR_NO_MEM;
    }

    err = cap_mcp_mgr_create(server_url_buf, endpoint_buf, &mgr);
    if (err != ESP_OK) {
        cJSON_free(arguments_json);
        return err;
    }

    req.ep_name = endpoint_buf;
    req.cb = cap_mcp_mgr_response_cb;
    req.user_ctx = &ctx;
    req.u.call.tool_name = tool_name_buf;
    req.u.call.args_json = arguments_json;

    err = esp_mcp_mgr_post_tools_call(mgr, &req);
    cap_mcp_mgr_destroy(mgr);
    cJSON_free(arguments_json);
    if (err == ESP_OK) {
        err = cap_mcp_capture_result(&ctx, result_out);
    }
    cJSON_Delete(ctx.result);
    return err;
}
