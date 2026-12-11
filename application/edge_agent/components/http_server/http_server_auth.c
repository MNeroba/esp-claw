/*
 * SPDX-FileCopyrightText: 2026 ESP-Claw contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_check.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"
#include "nvs.h"

#define AUTH_NVS_NAMESPACE "web_auth"
#define AUTH_NVS_KEY       "admin_v1"
#define AUTH_COOKIE_NAME   "espclaw_session"
#define AUTH_PASSWORD_MIN  12
#define AUTH_PASSWORD_MAX  128
#define AUTH_SALT_SIZE     16
#define AUTH_HASH_SIZE     32
#define AUTH_SESSION_COUNT 8
#define AUTH_CHALLENGE_COUNT 8
#define AUTH_CHALLENGE_SIZE 32
#define AUTH_SESSION_TTL_US (12LL * 60LL * 60LL * 1000000LL)
#define AUTH_CHALLENGE_TTL_US (60LL * 1000000LL)
#define AUTH_PBKDF2_ITERATIONS 120000

/* One lease slot is minted for each live session slot; keep the two bounded
 * tables in sync so a login can never succeed without a lease. */
_Static_assert(AUTH_SESSION_COUNT == HTTP_SERVER_WS_LEASE_MAX,
               "auth session count must match the WebSocket lease capacity");

static const char *TAG = "http_auth";

typedef struct {
    uint32_t version;
    uint8_t salt[AUTH_SALT_SIZE];
    uint8_t hash[AUTH_HASH_SIZE];
} auth_credential_t;

typedef struct {
    bool active;
    char token[65];
    char cookie[160];
    int64_t created_us;
    /* Lease minted together with this token and revoked with it. WebSocket
     * subscriptions reference this id, never the token itself. */
    uint64_t ws_lease_id;
} auth_session_t;

typedef struct {
    bool active;
    uint8_t nonce[AUTH_CHALLENGE_SIZE];
    int64_t created_us;
} auth_challenge_t;

static auth_credential_t s_credential;
static bool s_configured;
static auth_session_t s_sessions[AUTH_SESSION_COUNT];
static auth_challenge_t s_challenges[AUTH_CHALLENGE_COUNT];
static uint8_t s_failed_logins;
static int64_t s_login_window_us;

static void secure_zero(void *data, size_t size)
{
    volatile uint8_t *p = (volatile uint8_t *)data;
    while (size--) {
        *p++ = 0;
    }
}

/* Invalidate a session and everything derived from it. Order matters: the
 * lease dies first so an in-flight notification job fails its send-time check,
 * then the token is erased, then subscribed sockets are deauthorized/closed. */
static void drop_auth_session(auth_session_t *session)
{
    if (!session || !session->active) {
        return;
    }
    uint64_t lease_id = session->ws_lease_id;
    (void)http_server_ws_lease_revoke(&http_server_ctx()->ws_leases, lease_id);
    secure_zero(session, sizeof(*session));
    http_server_webim_revoke_lease(lease_id);
}

static void send_error(httpd_req_t *req, const char *status, const char *message)
{
    cJSON *body = cJSON_CreateObject();
    httpd_resp_set_status(req, status);
    if (!body) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return;
    }
    cJSON_AddStringToObject(body, "error", message);
    http_server_send_json_response(req, body);
}

static esp_err_t read_auth_body(httpd_req_t *req, char **out_body, cJSON **out_json)
{
    *out_body = NULL;
    *out_json = NULL;
    if (req->content_len <= 0 || req->content_len > 512) {
        return ESP_ERR_INVALID_SIZE;
    }

    char *body = calloc(1, (size_t)req->content_len + 1);
    if (!body) {
        return ESP_ERR_NO_MEM;
    }

    int received = 0;
    while (received < req->content_len) {
        int n = httpd_req_recv(req, body + received, req->content_len - received);
        if (n <= 0) {
            secure_zero(body, (size_t)req->content_len + 1);
            free(body);
            return (n == HTTPD_SOCK_ERR_TIMEOUT) ? ESP_ERR_TIMEOUT : ESP_FAIL;
        }
        received += n;
    }

    cJSON *json = NULL;
    /* Both authentication mutation bodies (setup and login) are objects. */
    http_server_json_body_result_t parse_result =
        http_server_json_body_parse(body, (size_t)received,
                                    HTTP_SERVER_JSON_ROOT_OBJECT, &json);
    if (parse_result != HTTP_SERVER_JSON_BODY_OK) {
        secure_zero(body, (size_t)req->content_len + 1);
        free(body);
        return ESP_ERR_INVALID_RESPONSE;
    }
    *out_body = body;
    *out_json = json;
    return ESP_OK;
}

static const char *json_password(cJSON *json, const char *key)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(json, key);
    return cJSON_IsString(item) ? item->valuestring : NULL;
}

static void destroy_auth_body(httpd_req_t *req, char *body, cJSON *json)
{
    if (json) {
        cJSON *item = NULL;
        cJSON_ArrayForEach(item, json) {
            if (cJSON_IsString(item) && item->valuestring) {
                secure_zero(item->valuestring, strlen(item->valuestring));
            }
        }
        cJSON_Delete(json);
    }
    if (body) {
        secure_zero(body, (size_t)req->content_len + 1);
        free(body);
    }
}

static esp_err_t derive_password_hash(const char *password,
                                     size_t password_len,
                                     const uint8_t salt[AUTH_SALT_SIZE],
                                     uint8_t out_hash[AUTH_HASH_SIZE])
{
    int rc = mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256,
                                           (const unsigned char *)password,
                                           password_len,
                                           salt,
                                           AUTH_SALT_SIZE,
                                           AUTH_PBKDF2_ITERATIONS,
                                           AUTH_HASH_SIZE,
                                           out_hash);
    return rc == 0 ? ESP_OK : ESP_FAIL;
}

static bool hash_equal(const uint8_t *a, const uint8_t *b, size_t size)
{
    uint8_t diff = 0;
    for (size_t i = 0; i < size; ++i) {
        diff |= a[i] ^ b[i];
    }
    return diff == 0;
}

static bool request_origin_matches_host(httpd_req_t *req)
{
    char origin[160];
    char host[96];
    if (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK ||
            httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) {
        return false;
    }
    const char *authority = strstr(origin, "://");
    if (!authority || (strncmp(origin, "http://", 7) != 0 && strncmp(origin, "https://", 8) != 0)) {
        return false;
    }
    authority += 3;
    return strcmp(authority, host) == 0;
}

static esp_err_t load_credential(void)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(AUTH_NVS_NAMESPACE, NVS_READONLY, &nvs);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        s_configured = false;
        memset(&s_credential, 0, sizeof(s_credential));
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }

    size_t size = sizeof(s_credential);
    err = nvs_get_blob(nvs, AUTH_NVS_KEY, &s_credential, &size);
    nvs_close(nvs);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        s_configured = false;
        memset(&s_credential, 0, sizeof(s_credential));
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }
    if (size != sizeof(s_credential) || s_credential.version != 1) {
        secure_zero(&s_credential, sizeof(s_credential));
        return ESP_ERR_INVALID_VERSION;
    }
    s_configured = true;
    return ESP_OK;
}

esp_err_t http_server_auth_init(void)
{
    memset(s_sessions, 0, sizeof(s_sessions));
    memset(s_challenges, 0, sizeof(s_challenges));
    http_server_ws_lease_table_init(&http_server_ctx()->ws_leases);
    s_failed_logins = 0;
    s_login_window_us = esp_timer_get_time();
    return load_credential();
}

static void make_token(char token[65])
{
    uint8_t bytes[32];
    static const char hex[] = "0123456789abcdef";
    esp_fill_random(bytes, sizeof(bytes));
    for (size_t i = 0; i < sizeof(bytes); ++i) {
        token[i * 2] = hex[bytes[i] >> 4];
        token[i * 2 + 1] = hex[bytes[i] & 0x0f];
    }
    token[64] = '\0';
    secure_zero(bytes, sizeof(bytes));
}

static void encode_hex(const uint8_t *input, size_t size, char *output)
{
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < size; ++i) {
        output[i * 2] = hex[input[i] >> 4];
        output[i * 2 + 1] = hex[input[i] & 0x0f];
    }
    output[size * 2] = '\0';
}

static int decode_hex_nibble(char value)
{
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

static bool decode_hex(const char *input, size_t output_size, uint8_t *output)
{
    if (!input || strlen(input) != output_size * 2) {
        return false;
    }
    for (size_t i = 0; i < output_size; ++i) {
        int high = decode_hex_nibble(input[i * 2]);
        int low = decode_hex_nibble(input[i * 2 + 1]);
        if (high < 0 || low < 0) {
            secure_zero(output, output_size);
            return false;
        }
        output[i] = (uint8_t)((high << 4) | low);
    }
    return true;
}

static bool consume_auth_challenge(const uint8_t nonce[AUTH_CHALLENGE_SIZE])
{
    int64_t now = esp_timer_get_time();
    for (size_t i = 0; i < AUTH_CHALLENGE_COUNT; ++i) {
        auth_challenge_t *challenge = &s_challenges[i];
        if (challenge->active && now - challenge->created_us > AUTH_CHALLENGE_TTL_US) {
            secure_zero(challenge, sizeof(*challenge));
            continue;
        }
        if (challenge->active && hash_equal(challenge->nonce, nonce, AUTH_CHALLENGE_SIZE)) {
            secure_zero(challenge, sizeof(*challenge));
            return true;
        }
    }
    return false;
}

static esp_err_t create_auth_session(httpd_req_t *req)
{
    int64_t now = esp_timer_get_time();
    auth_session_t *slot = NULL;
    for (size_t i = 0; i < AUTH_SESSION_COUNT; ++i) {
        if (!s_sessions[i].active || now - s_sessions[i].created_us >= AUTH_SESSION_TTL_US) {
            slot = &s_sessions[i];
            break;
        }
    }
    if (!slot) {
        return ESP_ERR_NO_MEM;
    }

    /* Reusing an expired slot must also invalidate its old lease and any
     * WebSocket still subscribed through it. */
    drop_auth_session(slot);
    memset(slot, 0, sizeof(*slot));
    make_token(slot->token);
    slot->active = true;
    slot->created_us = now;
    slot->ws_lease_id = http_server_ws_lease_grant(&http_server_ctx()->ws_leases,
                                                   now + AUTH_SESSION_TTL_US);
    if (!slot->ws_lease_id) {
        secure_zero(slot, sizeof(*slot));
        return ESP_ERR_NO_MEM;
    }

    char cookie[sizeof(slot->cookie)];
    int cookie_len = snprintf(cookie,
             sizeof(cookie),
             AUTH_COOKIE_NAME "=%s; Path=/; HttpOnly; SameSite=Strict; Max-Age=43200",
             slot->token);
    if (cookie_len < 0 || (size_t)cookie_len >= sizeof(slot->cookie)) {
        drop_auth_session(slot);
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(slot->cookie, cookie, (size_t)cookie_len + 1);
    secure_zero(cookie, sizeof(cookie));
    esp_err_t err = httpd_resp_set_hdr(req, "Set-Cookie", slot->cookie);
    if (err != ESP_OK) {
        drop_auth_session(slot);
        return err;
    }
    return ESP_OK;
}

static bool get_cookie_token(httpd_req_t *req, char token[65])
{
    size_t needed = httpd_req_get_hdr_value_len(req, "Cookie");
    if (needed == 0 || needed >= 512) {
        return false;
    }
    char cookie[512];
    if (httpd_req_get_hdr_value_str(req, "Cookie", cookie, sizeof(cookie)) != ESP_OK) {
        return false;
    }

    const char *p = cookie;
    const size_t name_len = sizeof(AUTH_COOKIE_NAME) - 1;
    while (*p) {
        while (*p == ' ' || *p == ';') ++p;
        if (strncmp(p, AUTH_COOKIE_NAME "=", name_len + 1) == 0) {
            p += name_len + 1;
            if (strlen(p) < 64) return false;
            memcpy(token, p, 64);
            token[64] = '\0';
            return true;
        }
        p = strchr(p, ';');
        if (!p) break;
    }
    return false;
}

static auth_session_t *find_session(httpd_req_t *req)
{
    char token[65];
    if (!get_cookie_token(req, token)) {
        return NULL;
    }
    int64_t now = esp_timer_get_time();
    auth_session_t *found = NULL;
    for (size_t i = 0; i < AUTH_SESSION_COUNT; ++i) {
        auth_session_t *session = &s_sessions[i];
        /* Same exclusive deadline as the WebSocket lease, so an authenticated
         * request and its subscription never disagree about expiry. */
        if (session->active && now - session->created_us >= AUTH_SESSION_TTL_US) {
            /* Expiry is revocation: kill the lease and any subscribed socket. */
            drop_auth_session(session);
            continue;
        }
        if (session->active && hash_equal((const uint8_t *)session->token,
                                          (const uint8_t *)token,
                                          64)) {
            found = session;
        }
    }
    secure_zero(token, sizeof(token));
    return found;
}

bool http_server_auth_is_authenticated(httpd_req_t *req)
{
    return s_configured && find_session(req) != NULL;
}

esp_err_t http_server_auth_ws_lease_get(httpd_req_t *req,
                                        uint64_t *out_lease_id,
                                        int64_t *out_expires_us)
{
    if (!out_lease_id || !out_expires_us) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_lease_id = 0;
    *out_expires_us = 0;
    auth_session_t *session = find_session(req);
    if (!session || !session->ws_lease_id) {
        return ESP_ERR_INVALID_STATE;
    }
    /* A subscription may only exist while the token that authorized it is
     * still live; a revoked or expired lease fails closed here. */
    if (!http_server_ws_lease_is_live(&http_server_ctx()->ws_leases,
                                      session->ws_lease_id,
                                      esp_timer_get_time())) {
        return ESP_ERR_INVALID_STATE;
    }
    *out_lease_id = session->ws_lease_id;
    *out_expires_us = session->created_us + AUTH_SESSION_TTL_US;
    return ESP_OK;
}

bool http_server_auth_require(httpd_req_t *req)
{
    size_t origin_len = httpd_req_get_hdr_value_len(req, "Origin");
    if ((req->method != HTTP_GET && !request_origin_matches_host(req)) ||
            (origin_len > 0 && !request_origin_matches_host(req))) {
        send_error(req, "403 Forbidden", "Request origin is not allowed");
        return false;
    }
    if (http_server_auth_is_authenticated(req)) {
        return true;
    }
    send_error(req, "401 Unauthorized", s_configured ? "Authentication required" : "Administrator setup required");
    return false;
}

static esp_err_t auth_status_handler(httpd_req_t *req)
{
    cJSON *body = cJSON_CreateObject();
    if (!body) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddBoolToObject(body, "configured", s_configured);
    cJSON_AddBoolToObject(body, "authenticated", http_server_auth_is_authenticated(req));
    return http_server_send_json_response(req, body);
}

static esp_err_t auth_challenge_handler(httpd_req_t *req)
{
    if (!s_configured) {
        send_error(req, "409 Conflict", "Create an administrator password first");
        return ESP_OK;
    }

    int64_t now = esp_timer_get_time();
    auth_challenge_t *slot = NULL;
    auth_challenge_t *oldest = NULL;
    for (size_t i = 0; i < AUTH_CHALLENGE_COUNT; ++i) {
        auth_challenge_t *challenge = &s_challenges[i];
        if (challenge->active && now - challenge->created_us > AUTH_CHALLENGE_TTL_US) {
            secure_zero(challenge, sizeof(*challenge));
        }
        if (!challenge->active) {
            slot = challenge;
            break;
        }
        if (!oldest || challenge->created_us < oldest->created_us) {
            oldest = challenge;
        }
    }
    if (!slot) {
        slot = oldest;
    }
    if (!slot) {
        return httpd_resp_send_500(req);
    }

    memset(slot, 0, sizeof(*slot));
    esp_fill_random(slot->nonce, sizeof(slot->nonce));
    slot->created_us = now;
    slot->active = true;

    char nonce_hex[AUTH_CHALLENGE_SIZE * 2 + 1];
    char salt_hex[AUTH_SALT_SIZE * 2 + 1];
    encode_hex(slot->nonce, sizeof(slot->nonce), nonce_hex);
    encode_hex(s_credential.salt, sizeof(s_credential.salt), salt_hex);

    cJSON *body = cJSON_CreateObject();
    if (!body) {
        secure_zero(slot, sizeof(*slot));
        return httpd_resp_send_500(req);
    }
    cJSON_AddStringToObject(body, "challenge", nonce_hex);
    cJSON_AddStringToObject(body, "salt", salt_hex);
    cJSON_AddNumberToObject(body, "iterations", AUTH_PBKDF2_ITERATIONS);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return http_server_send_json_response(req, body);
}

static esp_err_t auth_setup_handler(httpd_req_t *req)
{
    if (!request_origin_matches_host(req)) {
        send_error(req, "403 Forbidden", "Request origin is not allowed");
        return ESP_OK;
    }
    if (s_configured) {
        send_error(req, "409 Conflict", "Administrator is already configured");
        return ESP_OK;
    }

    char *body = NULL;
    cJSON *json = NULL;
    esp_err_t err = read_auth_body(req, &body, &json);
    if (err != ESP_OK) {
        send_error(req, "400 Bad Request", "Invalid request body");
        return ESP_OK;
    }
    const char *password = json_password(json, "password");
    const char *confirmation = json_password(json, "confirmation");
    size_t password_len = password ? strlen(password) : 0;
    if (!password || password_len < AUTH_PASSWORD_MIN || password_len > AUTH_PASSWORD_MAX) {
        destroy_auth_body(req, body, json);
        send_error(req, "400 Bad Request", "Password must be 12 to 128 bytes");
        return ESP_OK;
    }
    if (!confirmation || strcmp(password, confirmation) != 0) {
        destroy_auth_body(req, body, json);
        send_error(req, "400 Bad Request", "Passwords do not match");
        return ESP_OK;
    }

    auth_credential_t credential = { .version = 1 };
    esp_fill_random(credential.salt, sizeof(credential.salt));
    err = derive_password_hash(password, password_len, credential.salt, credential.hash);
    destroy_auth_body(req, body, json);
    if (err != ESP_OK) {
        secure_zero(&credential, sizeof(credential));
        send_error(req, "500 Internal Server Error", "Could not hash password");
        return ESP_OK;
    }

    nvs_handle_t nvs;
    err = nvs_open(AUTH_NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        size_t existing_size = 0;
        esp_err_t existing = nvs_get_blob(nvs, AUTH_NVS_KEY, NULL, &existing_size);
        if (existing == ESP_OK) {
            err = ESP_ERR_INVALID_STATE;
        } else if (existing != ESP_ERR_NVS_NOT_FOUND) {
            err = existing;
        } else {
            err = nvs_set_blob(nvs, AUTH_NVS_KEY, &credential, sizeof(credential));
            if (err == ESP_OK) err = nvs_commit(nvs);
        }
        nvs_close(nvs);
    }
    secure_zero(&credential, sizeof(credential));
    if (err != ESP_OK) {
        (void)load_credential();
        if (s_configured) {
            send_error(req, "409 Conflict", "Administrator is already configured");
        } else {
            ESP_LOGE(TAG, "Could not save administrator verifier: %s", esp_err_to_name(err));
            send_error(req, "500 Internal Server Error", "Could not save administrator password");
        }
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(load_credential(), TAG, "Could not reload administrator verifier");
    err = create_auth_session(req);
    if (err != ESP_OK) {
        send_error(req, "503 Service Unavailable", "Password was created, but a login session could not be opened");
        return ESP_OK;
    }
    cJSON *response = cJSON_CreateObject();
    if (!response) return httpd_resp_send_500(req);
    cJSON_AddBoolToObject(response, "ok", true);
    return http_server_send_json_response(req, response);
}

static esp_err_t auth_login_handler(httpd_req_t *req)
{
    if (!request_origin_matches_host(req)) {
        send_error(req, "403 Forbidden", "Request origin is not allowed");
        return ESP_OK;
    }
    if (!s_configured) {
        send_error(req, "409 Conflict", "Create an administrator password first");
        return ESP_OK;
    }
    int64_t now = esp_timer_get_time();
    if (now - s_login_window_us >= 60000000LL) {
        s_login_window_us = now;
        s_failed_logins = 0;
    }
    if (s_failed_logins >= 5) {
        send_error(req, "429 Too Many Requests", "Too many login attempts. Wait one minute.");
        return ESP_OK;
    }

    char *body = NULL;
    cJSON *json = NULL;
    esp_err_t err = read_auth_body(req, &body, &json);
    if (err != ESP_OK) {
        send_error(req, "400 Bad Request", "Invalid request body");
        return ESP_OK;
    }
    const char *password = json_password(json, "password");
    const char *challenge_hex = json_password(json, "challenge");
    const char *proof_hex = json_password(json, "proof");
    uint8_t candidate[AUTH_HASH_SIZE] = {0};
    uint8_t nonce[AUTH_CHALLENGE_SIZE] = {0};
    uint8_t proof[AUTH_HASH_SIZE] = {0};
    uint8_t expected[AUTH_HASH_SIZE] = {0};
    bool valid = false;

    if (password) {
        size_t password_len = strlen(password);
        bool valid_length = password_len >= AUTH_PASSWORD_MIN && password_len <= AUTH_PASSWORD_MAX;
        if (valid_length) {
            err = derive_password_hash(password, password_len, s_credential.salt, candidate);
            valid = err == ESP_OK && hash_equal(candidate, s_credential.hash, sizeof(candidate));
        }
    } else if (decode_hex(challenge_hex, sizeof(nonce), nonce) &&
               decode_hex(proof_hex, sizeof(proof), proof) &&
               consume_auth_challenge(nonce)) {
        const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
        err = md ? mbedtls_md_hmac(md,
                                   s_credential.hash,
                                   sizeof(s_credential.hash),
                                   nonce,
                                   sizeof(nonce),
                                   expected) : MBEDTLS_ERR_MD_FEATURE_UNAVAILABLE;
        valid = err == 0 && hash_equal(proof, expected, sizeof(proof));
    }
    destroy_auth_body(req, body, json);
    secure_zero(candidate, sizeof(candidate));
    secure_zero(nonce, sizeof(nonce));
    secure_zero(proof, sizeof(proof));
    secure_zero(expected, sizeof(expected));
    if (!valid) {
        ++s_failed_logins;
        send_error(req, "401 Unauthorized", "Incorrect password");
        return ESP_OK;
    }

    s_failed_logins = 0;
    err = create_auth_session(req);
    if (err != ESP_OK) {
        send_error(req, "503 Service Unavailable", "Too many active sessions");
        return ESP_OK;
    }
    cJSON *response = cJSON_CreateObject();
    if (!response) return httpd_resp_send_500(req);
    cJSON_AddBoolToObject(response, "ok", true);
    return http_server_send_json_response(req, response);
}

static esp_err_t auth_logout_handler(httpd_req_t *req)
{
    if (!request_origin_matches_host(req)) {
        send_error(req, "403 Forbidden", "Request origin is not allowed");
        return ESP_OK;
    }
    auth_session_t *session = find_session(req);
    /* Logout revokes the lease and closes subscribed WebSocket clients before
     * the token is forgotten, so no queued notification can still be sent. */
    drop_auth_session(session);
    httpd_resp_set_hdr(req, "Set-Cookie", AUTH_COOKIE_NAME "=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0");
    cJSON *response = cJSON_CreateObject();
    if (!response) return httpd_resp_send_500(req);
    cJSON_AddBoolToObject(response, "ok", true);
    return http_server_send_json_response(req, response);
}

esp_err_t http_server_register_auth_routes(httpd_handle_t server)
{
    static const httpd_uri_t routes[] = {
        { .uri = "/api/auth/status", .method = HTTP_GET, .handler = auth_status_handler },
        { .uri = "/api/auth/challenge", .method = HTTP_GET, .handler = auth_challenge_handler },
        { .uri = "/api/auth/setup", .method = HTTP_POST, .handler = auth_setup_handler },
        { .uri = "/api/auth/login", .method = HTTP_POST, .handler = auth_login_handler },
        { .uri = "/api/auth/logout", .method = HTTP_POST, .handler = auth_logout_handler },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        esp_err_t err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}
