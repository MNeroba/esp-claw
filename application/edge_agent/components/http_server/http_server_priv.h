/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "claw_utils_file_pin.h"
#include "esp_http_server.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "http_server.h"
#include "http_server_json_body.h"
#include "http_server_ws_lease.h"

#define HTTP_SERVER_CTRL_PORT         32769
#define HTTP_SERVER_SCRATCH_SIZE      4096
#define HTTP_SERVER_PATH_MAX          256
#define HTTP_SERVER_UPLOAD_MAX_SIZE   (64 * 1024 * 1024)
#define HTTP_SERVER_JSON_MAX_RESPONSE (256 * 1024)

#define HTTP_WEBIM_RECEIPTS 16
typedef struct {
    char message_id[65];
    char session[33];
    char *text;
    uint32_t run_id;
} http_webim_receipt_t;

typedef struct {
    SemaphoreHandle_t webim_lock;
    httpd_handle_t webim_server;
    /* Fixed-size subscription metadata. Each record is bound to the auth lease
     * that was valid when the client subscribed; see http_server_ws_lease.h. */
    http_server_ws_subscription_t webim_clients[8];
    uint32_t webim_generation;
    size_t webim_work_count;
    /* Bounded registry of live session leases. Owned by http_server_auth.c;
     * after startup it is mutated only by the single HTTP server task. */
    http_server_ws_lease_table_t ws_leases;
    http_webim_receipt_t webim_receipts[HTTP_WEBIM_RECEIPTS];
    size_t webim_receipt_next;
    httpd_handle_t server;
    char boot_id[17];
    /* Durable attachment identity/ownership lives in the process-wide
     * claw_utils attachment store. The HTTP server owns its lifecycle: it is
     * opened in http_server_init() and closed in http_server_stop(). */
    char storage_base_path[HTTP_SERVER_PATH_MAX];
    char firmware_version[32];
    http_server_services_t services;
} http_server_ctx_t;

http_server_ctx_t *http_server_ctx(void);
esp_err_t http_server_auth_init(void);
esp_err_t http_server_register_auth_routes(httpd_handle_t server);
bool http_server_auth_require(httpd_req_t *req);
/** @brief Copy the live lease of the session that authorized this request.
 *  Returns ESP_ERR_INVALID_STATE when the caller is not tied to a live lease.
 *  Call without holding webim_lock: expiry may deauthorize sockets. */
esp_err_t http_server_auth_ws_lease_get(httpd_req_t *req,
                                        uint64_t *out_lease_id,
                                        int64_t *out_expires_us);

char *http_server_alloc_scratch_buffer(void);
bool http_server_path_is_safe(const char *path);
/** Strict UTF-8 validation; rejects overlongs, surrogates and control bytes. */
bool http_server_utf8_is_valid(const char *text);
void http_server_url_decode_inplace(char *value);
/** Percent-decode a URL path; '+' stays a literal plus. */
void http_server_url_decode_path_inplace(char *value);
esp_err_t http_server_query_get(httpd_req_t *req, const char *key, char *value, size_t value_size);
esp_err_t http_server_send_embedded_file(httpd_req_t *req,
                                         const uint8_t *start,
                                         const uint8_t *end,
                                         const char *content_type);
void http_server_json_add_string(cJSON *root, const char *key, const char *value);
esp_err_t http_server_send_json_response(httpd_req_t *req, cJSON *root);
/* Read and parse one JSON mutation request body. The root must be an object:
 * every current JSON mutation route has an object contract, so an array,
 * string, number, boolean or null root is rejected with
 * ESP_ERR_INVALID_ARG before the handler can mutate state. A future route
 * that intentionally accepts another root shape must call
 * http_server_json_body_parse with an explicit http_server_json_root_t
 * rather than relaxing this reader. */
esp_err_t http_server_parse_json_body(httpd_req_t *req, cJSON **out_root);
void http_server_json_read_string(cJSON *root, const char *key, char *buffer, size_t buffer_size);
esp_err_t http_server_resolve_storage_path(const char *relative_path, char *full_path, size_t full_path_size);
bool http_server_build_child_relative_path(const char *base_path,
                                           const char *entry_name,
                                           char *out_path,
                                           size_t out_path_size);

esp_err_t http_server_register_assets_routes(httpd_handle_t server);
esp_err_t http_server_register_capabilities_routes(httpd_handle_t server);
esp_err_t http_server_register_skills_routes(httpd_handle_t server);
esp_err_t http_server_register_lua_modules_routes(httpd_handle_t server);
esp_err_t http_server_register_config_routes(httpd_handle_t server);
esp_err_t http_server_register_status_routes(httpd_handle_t server);
esp_err_t http_server_register_llm_routes(httpd_handle_t server);
esp_err_t http_server_register_automation_routes(httpd_handle_t server);

/* Result of the last successful diagnostic capability check. Kept in RAM only and
 * bound to the model/provider identity it was measured against, so a configuration
 * change invalidates it instead of reporting a stale "verified". */
#define HTTP_SERVER_VERIFIED_MODEL_MAX 64
#define HTTP_SERVER_VERIFIED_PROVIDER_MAX 24

typedef struct {
    bool valid;
    /* "tested" distinguishes a failed check (false) from a capability that was
     * never checked for this model/provider pair (reported as null). */
    bool tools_tested;
    bool tools_passed;
    bool vision_tested;
    bool vision_passed;
    int64_t verified_at_unix_seconds;
    char model[HTTP_SERVER_VERIFIED_MODEL_MAX];
    char provider_identity[HTTP_SERVER_VERIFIED_PROVIDER_MAX];
} http_server_llm_verified_t;

/** @brief Record the outcome of a finished capability test (worker task context).
 *  @param check "tools" or "vision"; other checks do not change the store. */
void http_server_llm_verified_note(const char *check, bool passed,
                                   const char *model, const char *provider_identity);
/** @brief Copy the stored verification result; false when nothing was verified. */
bool http_server_llm_verified_get(http_server_llm_verified_t *out);
esp_err_t http_server_register_files_routes(httpd_handle_t server);
#if CONFIG_APP_CLAW_LUA_MODULE_HTTP_SERVER
esp_err_t http_server_register_lua_app_routes(httpd_handle_t server);
#endif
esp_err_t http_server_register_webim_routes(httpd_handle_t server);
esp_err_t http_server_register_tg_routes(httpd_handle_t server);
void http_server_webim_ws_fd_remove(int fd);
/** @brief Deauthorize and close every WebSocket subscribed with this lease.
 *  Called from the auth module on logout and on observed session expiry; safe
 *  to call from an HTTP handler, but never while holding webim_lock. */
void http_server_webim_revoke_lease(uint64_t lease_id);
esp_err_t http_server_captive_404_handler(httpd_req_t *req, httpd_err_code_t error);

esp_err_t http_server_register_webim_session_routes(httpd_handle_t server);
esp_err_t http_server_webim_send_session(httpd_req_t *req);
esp_err_t http_server_webim_error(httpd_req_t *req, esp_err_t err);

/* Durable attachment identity. The process-wide store is opened and its
 * manifest reconciled once in http_server_init(), before any handler runs. */
typedef enum {
    HTTP_ATTACHMENT_READ_NOT_TRACKED = 0,  /* Legacy path: preserve behavior. */
    HTTP_ATTACHMENT_READ_OK,
    HTTP_ATTACHMENT_READ_MISSING,
    HTTP_ATTACHMENT_READ_CHANGED,
    HTTP_ATTACHMENT_READ_INVALID,
} http_attachment_read_t;

esp_err_t http_server_attachment_manifest_start(void);
void http_server_attachment_manifest_stop(void);
/** Verify a DATA-relative path at read time. Tracked bytes that disappeared or
 *  changed map to an explicit unavailable state instead of new content. */
http_attachment_read_t http_server_attachment_verify_read(const char *relative_path);
/** Persist newly accepted image identities as temporary and referenced. */
esp_err_t http_server_attachment_track_temporary(
    const char *session, const char *message_id, const char *const *paths,
    const claw_utils_file_identity_t *identities, size_t count);
/** Promote queued image identities to accepted (non-temporary) records. */
void http_server_attachment_track_accepted(const char *const *paths, size_t count);
/** Keep failed-send identities temporary but unreferenced for later TTL. */
void http_server_attachment_track_unreferenced(const char *const *paths, size_t count);
/** Drop positive Web Chat ownership records when their session is deleted. */
void http_server_attachment_forget_session(const char *session);
size_t http_server_attachment_record_count(void);

void http_server_webim_stop(void);
