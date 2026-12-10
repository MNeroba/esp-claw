/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include <stdlib.h>
#include <string.h>
#include "cap_im_local.h"
#include "claw_session_mgr.h"
#include "claw_agent_mgr.h"
#include "claw_core.h"
#include "claw_event_router.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define WEBIM_WS_CLIENTS 8
#define WEBIM_WS_WORK_MAX 8

typedef struct {
    httpd_handle_t server;
    int fd;
    uint32_t generation;
    uint64_t lease_id;
} webim_notice_t;

static void clear_subscription(http_server_ws_subscription_t *subscription)
{
    *subscription = (http_server_ws_subscription_t){ .fd = -1 };
}

/* Only touch descriptors that are still an open WebSocket. The subscription
 * record normally dies with close_fn, but this guard keeps an OS-reused
 * descriptor from closing an unrelated HTTP connection. */
static void close_websocket_if_any(httpd_handle_t server, int fd)
{
    if (server && httpd_ws_get_fd_info(server, fd) == HTTPD_WS_CLIENT_WEBSOCKET) {
        (void)httpd_sess_trigger_close(server, fd);
    }
}

static void notify_client(void *arg)
{
    webim_notice_t *job = arg;
    http_server_ctx_t *ctx = http_server_ctx();
    bool deliver = false;
    int stale_fd = -1;
    httpd_handle_t stale_server = NULL;

    xSemaphoreTake(ctx->webim_lock, portMAX_DELAY);
    int64_t now = esp_timer_get_time();
    for (size_t i = 0; i < WEBIM_WS_CLIENTS; i++) {
        http_server_ws_subscription_t *subscription = &ctx->webim_clients[i];
        if (subscription->fd != job->fd ||
                subscription->generation != job->generation ||
                ctx->webim_server != job->server) {
            continue;
        }
        /* The login may have been logged out, rotated or expired after this
         * event was queued. Revalidate the exact lease before every send. */
        if (http_server_ws_subscription_can_receive(subscription,
                                                    job->fd,
                                                    job->generation,
                                                    job->lease_id,
                                                    &ctx->ws_leases,
                                                    now)) {
            deliver = true;
        } else {
            clear_subscription(subscription);
            stale_fd = job->fd;
            stale_server = job->server;
        }
        break;
    }
    if (ctx->webim_work_count) ctx->webim_work_count--;
    xSemaphoreGive(ctx->webim_lock);

    if (stale_fd >= 0) {
        close_websocket_if_any(stale_server, stale_fd);
    }
    if (deliver) {
        if (httpd_ws_get_fd_info(job->server, job->fd) == HTTPD_WS_CLIENT_WEBSOCKET) {
            const char *json = "{\"type\":\"sessions.changed\"}";
            httpd_ws_frame_t packet = {.type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)json, .len = strlen(json)};
            if (httpd_ws_send_frame_async(job->server, job->fd, &packet) != ESP_OK) http_server_webim_ws_fd_remove(job->fd);
        } else {
            /* The descriptor no longer carries this subscription (closed or
             * reused by a plain HTTP connection). Forget it instead of trying
             * again on every catalog change. */
            http_server_webim_ws_fd_remove(job->fd);
        }
    }
    free(job);
}

static void catalog_changed(void *arg)
{
    (void)arg;
    http_server_ctx_t *ctx = http_server_ctx();
    if (!ctx->webim_lock) return;
    xSemaphoreTake(ctx->webim_lock, portMAX_DELAY);
    int64_t now = esp_timer_get_time();
    for (size_t i = 0; ctx->webim_server && i < WEBIM_WS_CLIENTS && ctx->webim_work_count < WEBIM_WS_WORK_MAX; i++) {
        http_server_ws_subscription_t *subscription = &ctx->webim_clients[i];
        if (subscription->fd < 0) continue;
        /* Do not even queue an event for an expired login. This task only reads
         * the per-connection deadline; send-time revalidation still consults
         * the authoritative lease table. */
        if (http_server_ws_subscription_expired(subscription, now)) continue;
        webim_notice_t *job = malloc(sizeof(*job));
        if (!job) { ESP_LOGW("http_webim", "No memory for notification"); break; }
        *job = (webim_notice_t){ctx->webim_server, subscription->fd,
                                subscription->generation, subscription->lease_id};
        if (httpd_queue_work(ctx->webim_server, notify_client, job) != ESP_OK) { free(job); break; }
        ctx->webim_work_count++;
    }
    xSemaphoreGive(ctx->webim_lock);
}

static esp_err_t outbound(const cap_im_local_message_t *message, void *arg)
{
    if (message && message->channel && strcmp(message->channel, "web") == 0) catalog_changed(arg);
    return ESP_OK;
}

void http_server_webim_ws_fd_remove(int fd)
{
    http_server_ctx_t *ctx = http_server_ctx();
    if (!ctx->webim_lock) return;
    xSemaphoreTake(ctx->webim_lock, portMAX_DELAY);
    for (size_t i = 0; i < WEBIM_WS_CLIENTS; i++) {
        if (ctx->webim_clients[i].fd == fd) clear_subscription(&ctx->webim_clients[i]);
    }
    xSemaphoreGive(ctx->webim_lock);
}

void http_server_webim_revoke_lease(uint64_t lease_id)
{
    if (!lease_id) return;
    http_server_ctx_t *ctx = http_server_ctx();
    if (!ctx->webim_lock) return;

    int stale_fds[WEBIM_WS_CLIENTS];
    size_t stale_count = 0;
    xSemaphoreTake(ctx->webim_lock, portMAX_DELAY);
    httpd_handle_t server = ctx->webim_server;
    for (size_t i = 0; i < WEBIM_WS_CLIENTS; i++) {
        if (ctx->webim_clients[i].fd >= 0 && ctx->webim_clients[i].lease_id == lease_id) {
            stale_fds[stale_count++] = ctx->webim_clients[i].fd;
            clear_subscription(&ctx->webim_clients[i]);
        }
    }
    xSemaphoreGive(ctx->webim_lock);

    for (size_t i = 0; i < stale_count; i++) {
        close_websocket_if_any(server, stale_fds[i]);
    }
}

void http_server_webim_stop(void)
{
    claw_session_mgr_set_change_callback(NULL, NULL);
    http_server_ctx_t *ctx = http_server_ctx();
    if (!ctx->webim_lock) return;
    xSemaphoreTake(ctx->webim_lock, portMAX_DELAY);
    ctx->webim_server = NULL;
    /* Queued work belongs to the server being stopped; drop its accounting
     * with it so a later start is not permanently throttled. */
    ctx->webim_work_count = 0;
    for (size_t i = 0; i < WEBIM_WS_CLIENTS; i++) clear_subscription(&ctx->webim_clients[i]);
    xSemaphoreGive(ctx->webim_lock);
}

esp_err_t http_server_webim_bind_im(void)
{
    claw_session_mgr_set_change_callback(catalog_changed, NULL);
    return cap_im_local_set_outbound_callback(outbound, NULL);
}

static esp_err_t status_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    cJSON *root = cJSON_CreateObject();
    if (!root) return http_server_webim_error(req, ESP_ERR_NO_MEM);
    cJSON_AddBoolToObject(root, "bound", claw_event_router_channel_is_bound("web"));
    cJSON_AddStringToObject(root, "boot_id", http_server_ctx()->boot_id);
    return http_server_send_json_response(req, root);
}

static const char *webim_phase_name(claw_core_agent_loop_phase_t phase)
{
    switch (phase) {
    case CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_BUILD_ITERATION_CONTEXT:
    case CLAW_CORE_AGENT_LOOP_PHASE_BUILDING_ITERATION_CONTEXT:
        return "preparing_context";
    case CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_LLM_HTTP:
    case CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP:
        return "waiting_llm";
    case CLAW_CORE_AGENT_LOOP_PHASE_AFTER_LLM_BEFORE_TOOL:
        return "processing_result";
    case CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL:
        return "executing_tool";
    case CLAW_CORE_AGENT_LOOP_PHASE_FINALIZING:
        return "generating_response";
    case CLAW_CORE_AGENT_LOOP_PHASE_IDLE:
    default:
        return "idle";
    }
}

/** Lightweight per-session progress. Only reports that the request belongs to
 *  the caller's session; no other session id or tool arguments are exposed. */
static esp_err_t progress_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    char session[CLAW_CORE_ACTIVE_SESSION_ID_SIZE];
    if (http_server_query_get(req, "session", session, sizeof(session)) != ESP_OK ||
            !session[0]) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "session required");
    }
    claw_session_info_t *info = calloc(1, sizeof(*info));
    if (!info) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
    esp_err_t lookup = claw_session_mgr_catalog_get(session, info);
    if (lookup != ESP_OK) {
        free(info);
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "session not found");
    }
    claw_core_handle_t core = claw_agent_mgr_get_root_core();
    claw_core_diagnostics_t diag = {0};
    if (!core || claw_core_get_diagnostics(core, &diag) != ESP_OK) {
        free(info);
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "agent unavailable");
    }
    bool active = diag.active_session_id[0] &&
                  strcmp(diag.active_session_id, info->session_id) == 0;
    free(info);
    cJSON *root = cJSON_CreateObject();
    if (!root) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
    cJSON_AddBoolToObject(root, "active", active);
    cJSON_AddStringToObject(root, "phase", active ? webim_phase_name(diag.phase) : "idle");
    if (active && diag.phase == CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL && diag.current_tool[0]) {
        cJSON_AddStringToObject(root, "tool", diag.current_tool);
    } else {
        cJSON_AddNullToObject(root, "tool");
    }
    cJSON_AddStringToObject(root, "model", diag.model);
    cJSON_AddNumberToObject(root, "iterations", active ? diag.active_iterations : 0);
    cJSON_AddNumberToObject(root, "tool_calls", active ? diag.active_tool_calls : 0);
    cJSON_AddNumberToObject(root, "queue_depth", diag.queue_depth);
    return http_server_send_json_response(req, root);
}

/** Cancel the in-flight request of one session only. */
static esp_err_t cancel_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    cJSON *body = NULL;
    esp_err_t err = http_server_parse_json_body(req, &body);
    const char *session = cJSON_GetStringValue(cJSON_GetObjectItem(body, "session"));
    if (err == ESP_OK && (!session || strlen(session) < 16 || strlen(session) > 120)) {
        err = ESP_ERR_INVALID_ARG;
    }
    claw_session_info_t *info = NULL;
    if (err == ESP_OK) {
        info = calloc(1, sizeof(*info));
        if (!info) err = ESP_ERR_NO_MEM;
        else err = claw_session_mgr_catalog_get(session, info);
    }
    claw_core_handle_t core = claw_agent_mgr_get_root_core();
    if (err == ESP_OK && !core) err = ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) err = claw_core_cancel_session(core, info->session_id);
    free(info);
    cJSON *root = cJSON_CreateObject();
    if (!root) { cJSON_Delete(body); return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory"); }
    cJSON_AddBoolToObject(root, "ok", err == ESP_OK);
    if (err != ESP_OK) {
        cJSON_AddStringToObject(root, "error",
                                err == ESP_ERR_NOT_FOUND ? "not_running" : esp_err_to_name(err));
        httpd_resp_set_status(req, err == ESP_ERR_NOT_FOUND ? "409 Conflict" :
                              err == ESP_ERR_INVALID_ARG ? "400 Bad Request" :
                              "503 Service Unavailable");
    }
    cJSON_Delete(body);
    return http_server_send_json_response(req, root);
}

static esp_err_t ws_handler(httpd_req_t *req)
{
    int fd = httpd_req_to_sockfd(req);
    if (fd < 0) return ESP_ERR_INVALID_STATE;
    if (!http_server_auth_require(req)) {
        /* A socket whose login expired, was revoked or was never valid must not
         * keep a subscription. WebSocket upgrades are completed by the HTTP
         * server before the handler runs, so close the unauthenticated socket
         * instead of letting it occupy a bounded server slot. */
        http_server_webim_ws_fd_remove(fd);
        (void)httpd_sess_trigger_close(req->handle, fd);
        return ESP_OK;
    }
    if (req->method == HTTP_GET) {
        /* A fresh upgrade on this descriptor cannot belong to an earlier
         * connection. Drop any record left behind if close_fn was missed so an
         * OS-reused fd can never inherit a subscription. */
        http_server_webim_ws_fd_remove(fd);
        return ESP_OK;
    }
    httpd_ws_frame_t packet = {0};
    esp_err_t err = httpd_ws_recv_frame(req, &packet, 0);
    if (err != ESP_OK) return err;
    if (packet.type == HTTPD_WS_TYPE_CLOSE) { http_server_webim_ws_fd_remove(fd); return ESP_OK; }
    if (packet.len > 512) { httpd_sess_trigger_close(req->handle, fd); return ESP_ERR_INVALID_SIZE; }
    uint8_t *data = calloc(1, packet.len + 1);
    if (!data) return ESP_ERR_NO_MEM;
    packet.payload = data;
    err = httpd_ws_recv_frame(req, &packet, packet.len);
    cJSON *json = err == ESP_OK ? cJSON_Parse((char *)data) : NULL;
    free(data);
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItem(json, "type"));
    const char *scope = cJSON_GetStringValue(cJSON_GetObjectItem(json, "scope"));
    bool subscribe = type && scope && strcmp(type, "subscribe") == 0 && strcmp(scope, "webim") == 0;
    cJSON_Delete(json);
    if (!subscribe) return err;

    /* Copy the lease of the authenticating session before taking webim_lock:
     * lease acquisition may lazily expire sessions and close sockets, which
     * also takes webim_lock. */
    uint64_t lease_id = 0;
    int64_t lease_expires_us = 0;
    if (http_server_auth_ws_lease_get(req, &lease_id, &lease_expires_us) != ESP_OK) {
        http_server_webim_ws_fd_remove(fd);
        (void)httpd_sess_trigger_close(req->handle, fd);
        return ESP_ERR_INVALID_STATE;
    }

    http_server_ctx_t *ctx = http_server_ctx();
    bool registered = false;
    xSemaphoreTake(ctx->webim_lock, portMAX_DELAY);
    int available = -1;
    for (size_t i = 0; i < WEBIM_WS_CLIENTS; i++) {
        if (ctx->webim_clients[i].fd == fd) { available = i; break; }
        if (ctx->webim_clients[i].fd < 0 && available < 0) available = i;
    }
    if (available >= 0) {
        /* Refresh even when the fd is already present: an OS-reused descriptor
         * must never inherit the previous connection's generation or lease. */
        uint32_t generation = ++ctx->webim_generation;
        if (generation == 0) generation = ++ctx->webim_generation;
        ctx->webim_clients[available] = (http_server_ws_subscription_t){
            .fd = fd,
            .generation = generation,
            .lease_id = lease_id,
            .lease_expires_us = lease_expires_us,
        };
        registered = true;
    }
    xSemaphoreGive(ctx->webim_lock);
    if (!registered) { (void)httpd_sess_trigger_close(req->handle, fd); return ESP_ERR_NO_MEM; }
    char response[96];
    snprintf(response, sizeof(response), "{\"type\":\"subscribed\",\"boot_id\":\"%s\"}", ctx->boot_id);
    packet = (httpd_ws_frame_t){.type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)response, .len = strlen(response)};
    err = httpd_ws_send_frame(req, &packet);
    if (err != ESP_OK) http_server_webim_ws_fd_remove(fd);
    return err;
}

esp_err_t http_server_register_webim_routes(httpd_handle_t server)
{
    http_server_ctx_t *ctx = http_server_ctx();
    if (!ctx->webim_lock) ctx->webim_lock = xSemaphoreCreateMutex();
    if (!ctx->webim_lock) return ESP_ERR_NO_MEM;
    ctx->webim_server = server;
    for (size_t i = 0; i < WEBIM_WS_CLIENTS; i++) clear_subscription(&ctx->webim_clients[i]);
    static const httpd_uri_t routes[] = {
        {.uri = "/api/webim/status", .method = HTTP_GET, .handler = status_handler},
        {.uri = "/api/webim/send", .method = HTTP_POST, .handler = http_server_webim_send_session},
        {.uri = "/api/webim/progress", .method = HTTP_GET, .handler = progress_handler},
        {.uri = "/api/webim/cancel", .method = HTTP_POST, .handler = cancel_handler},
        {.uri = "/ws/webim", .method = HTTP_GET, .handler = ws_handler, .is_websocket = true},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        esp_err_t err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}
