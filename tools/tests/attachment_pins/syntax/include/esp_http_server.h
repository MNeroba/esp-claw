#pragma once

/* Minimal esp_http_server surface for the Web Chat/Files syntax checks. It is
 * not a behavior stub: the attachment-pin regression compiles the real handler
 * bodies separately and never links this header. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "esp_err.h"

typedef void *httpd_handle_t;
typedef struct httpd_req httpd_req_t;

struct httpd_req {
    const char *uri;
    size_t content_len;
    int method;
};

typedef enum {
    HTTP_GET = 0,
    HTTP_POST = 1,
    HTTP_DELETE = 2,
    HTTP_PATCH = 3,
} httpd_method_t;

typedef enum {
    HTTPD_400_BAD_REQUEST = 400,
    HTTPD_404_NOT_FOUND = 404,
    HTTPD_409_CONFLICT = 409,
    HTTPD_500_INTERNAL_SERVER_ERROR = 500,
} httpd_err_code_t;

typedef esp_err_t (*httpd_uri_handler_t)(httpd_req_t *req);

typedef struct {
    const char *uri;
    httpd_method_t method;
    httpd_uri_handler_t handler;
} httpd_uri_t;

esp_err_t httpd_register_uri_handler(httpd_handle_t server, const httpd_uri_t *uri);
int httpd_req_recv(httpd_req_t *req, char *buf, size_t buf_len);
esp_err_t httpd_resp_send_err(httpd_req_t *req, httpd_err_code_t error, const char *message);
esp_err_t httpd_resp_send_500(httpd_req_t *req);
esp_err_t httpd_resp_sendstr(httpd_req_t *req, const char *str);
esp_err_t httpd_resp_send_chunk(httpd_req_t *req, const char *buf, ssize_t len);
esp_err_t httpd_resp_set_type(httpd_req_t *req, const char *type);
esp_err_t httpd_resp_set_status(httpd_req_t *req, const char *status);
esp_err_t httpd_resp_set_hdr(httpd_req_t *req, const char *field, const char *value);
