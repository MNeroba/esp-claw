#pragma once

/* Private HTTP-server surface used by the Web Chat and Files API syntax
 * checks. Only the symbols those two translation units reference are
 * declared; the real header additionally owns the full server context and the
 * service table that this check does not need. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_config.h"
#include "claw_utils_attachment_manifest.h"
#include "claw_utils_file_pin.h"
#include "cJSON.h"
#include "esp_http_server.h"

#define HTTP_SERVER_SCRATCH_SIZE      4096
#define HTTP_SERVER_PATH_MAX          256
#define HTTP_SERVER_UPLOAD_MAX_SIZE   (64U * 1024U * 1024U)

#define HTTP_WEBIM_RECEIPTS 16
typedef struct {
    char message_id[65];
    char session[33];
    char *text;
    uint32_t run_id;
} http_webim_receipt_t;

typedef struct {
    esp_err_t (*load_config)(app_config_t *config);
} http_server_services_t;

typedef struct {
    http_webim_receipt_t webim_receipts[HTTP_WEBIM_RECEIPTS];
    size_t webim_receipt_next;
    char boot_id[17];
    claw_attachment_manifest_handle_t attachment_manifest;
    char storage_base_path[HTTP_SERVER_PATH_MAX];
    http_server_services_t services;
} http_server_ctx_t;

http_server_ctx_t *http_server_ctx(void);

char *http_server_alloc_scratch_buffer(void);
bool http_server_path_is_safe(const char *path);
bool http_server_utf8_is_valid(const char *text);
void http_server_url_decode_inplace(char *value);
void http_server_url_decode_path_inplace(char *value);
esp_err_t http_server_query_get(httpd_req_t *req, const char *key,
                                char *value, size_t value_size);
void http_server_json_add_string(cJSON *root, const char *key, const char *value);
esp_err_t http_server_send_json_response(httpd_req_t *req, cJSON *root);
esp_err_t http_server_parse_json_body(httpd_req_t *req, cJSON **out_root);
esp_err_t http_server_resolve_storage_path(const char *relative_path,
                                           char *full_path,
                                           size_t full_path_size);
bool http_server_build_child_relative_path(const char *base_path,
                                           const char *entry_name,
                                           char *out_path,
                                           size_t out_path_size);
bool http_server_auth_require(httpd_req_t *req);
esp_err_t http_server_webim_error(httpd_req_t *req, esp_err_t err);
esp_err_t http_server_register_webim_session_routes(httpd_handle_t server);

typedef enum {
    HTTP_ATTACHMENT_READ_NOT_TRACKED = 0,
    HTTP_ATTACHMENT_READ_OK,
    HTTP_ATTACHMENT_READ_MISSING,
    HTTP_ATTACHMENT_READ_CHANGED,
    HTTP_ATTACHMENT_READ_INVALID,
} http_attachment_read_t;

http_attachment_read_t http_server_attachment_verify_read(const char *relative_path);
esp_err_t http_server_attachment_track_temporary(
    const char *session, const char *message_id, const char *const *paths,
    const claw_utils_file_identity_t *identities, size_t count);
void http_server_attachment_track_accepted(const char *const *paths, size_t count);
void http_server_attachment_track_unreferenced(const char *const *paths, size_t count);
void http_server_attachment_forget_session(const char *session);
