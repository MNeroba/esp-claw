/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "claw_session_mgr.h"
#include "claw_agent_mgr.h"
#include "claw_memory.h"
#include "claw_event_router.h"
#include "esp_log.h"
#include "claw_utils_file_pin.h"
#include "claw_web_image_path.h"
#include "http_server_attachment_history.h"
#include "llm/media/claw_media_pipeline.h"

#define SESSION_URI "/api/webim/sessions"
#define WEBIM_MESSAGE_MAX 8192
#define WEBIM_FILE_REFERENCE_PREFIX "\n/files"
#define WEBIM_OWNERSHIP_ERROR "Cannot persist attachment ownership"

/* Pins acquired before queueing are owned by the queued request once posting
 * succeeds; only the paths this handler actually acquired are released here. */
static void webim_release_image_pins(const cJSON *resolved, size_t count)
{
    size_t released = 0;
    cJSON *value;

    if (!cJSON_IsArray(resolved)) return;
    cJSON_ArrayForEach(value, resolved) {
        if (released++ >= count) break;
        const char *path = cJSON_GetStringValue(value);
        if (path) claw_utils_file_pin_release(path);
    }
}

static const char *webim_pin_error_detail(esp_err_t err)
{
    switch (err) {
    case ESP_ERR_NOT_FOUND:
        return "Attachment not found";
    case ESP_ERR_INVALID_SIZE:
        return "Image is empty or exceeds the image/aggregate size limit";
    case ESP_ERR_INVALID_STATE:
        return "Attachment changed while it was being queued; upload it again";
    case ESP_ERR_NO_MEM:
        return "Too many queued attachments; retry when the active send completes";
    default:
        return "Failed to read attachment";
    }
}

esp_err_t http_server_webim_error(httpd_req_t *req, esp_err_t err)
{
    const char *status = "500 Internal Server Error", *code = "storage_error";
    if (err == ESP_ERR_NOT_FOUND) { status = "404 Not Found"; code = "session_not_found"; }
    else if (err == ESP_ERR_INVALID_ARG) { status = "400 Bad Request"; code = "invalid_request"; }
    else if (err == ESP_ERR_INVALID_SIZE) { status = "413 Content Too Large"; code = "content_too_large"; }
    else if (err == ESP_ERR_INVALID_STATE) { status = "409 Conflict"; code = "session_busy"; }
    else if (err == ESP_ERR_NOT_SUPPORTED) { status = "409 Conflict"; code = "channel_unavailable"; }
    else if (err == ESP_ERR_NO_MEM || err == ESP_ERR_TIMEOUT) { status = "503 Service Unavailable"; code = "busy_or_full"; }
    cJSON *body = cJSON_CreateObject();
    if (!body) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    cJSON_AddStringToObject(body, "error", code);
    cJSON_AddStringToObject(body, "message", code);
    httpd_resp_set_status(req, status);
    ESP_LOGW("http_sessions", "%s: %s", req->uri, esp_err_to_name(err));
    return http_server_send_json_response(req, body);
}

static const char *reply_channel(const claw_session_info_t *info)
{
    return strcmp(info->channel, "local") == 0 ? "web" : info->channel;
}

/* History annotation is read-only. The manifest status is projected into the
 * response; the stored message text and the attachment bytes are untouched. */
static http_attachment_history_status_t webim_history_attachment_status(
    const char *relative_path, void *ctx)
{
    (void)ctx;
    switch (http_server_attachment_verify_read(relative_path)) {
    case HTTP_ATTACHMENT_READ_OK:
        return HTTP_ATTACHMENT_HISTORY_AVAILABLE;
    case HTTP_ATTACHMENT_READ_MISSING:
        return HTTP_ATTACHMENT_HISTORY_MISSING;
    case HTTP_ATTACHMENT_READ_CHANGED:
        return HTTP_ATTACHMENT_HISTORY_CHANGED;
    case HTTP_ATTACHMENT_READ_INVALID:
        return HTTP_ATTACHMENT_HISTORY_INVALID;
    case HTTP_ATTACHMENT_READ_NOT_TRACKED:
    default:
        return HTTP_ATTACHMENT_HISTORY_UNTRACKED;
    }
}

static bool can_send(const claw_session_info_t *info)
{
    return info->agent_id == 0 && claw_event_router_channel_is_bound(reply_channel(info));
}

static cJSON *session_json(const claw_session_info_t *info)
{
    cJSON *item = cJSON_CreateObject();
    if (!item) return NULL;
    cJSON_AddStringToObject(item, "session", info->id);
    cJSON_AddStringToObject(item, "title", info->title);
    cJSON_AddStringToObject(item, "source", info->channel);
    cJSON_AddStringToObject(item, "chat_id", info->chat_id);
    cJSON_AddStringToObject(item, "alias", info->alias);
    cJSON_AddNumberToObject(item, "activity_order", info->activity);
    cJSON_AddNumberToObject(item, "last_message_at", (double)info->last_message_at);
    cJSON_AddBoolToObject(item, "pinned", info->pinned);
    cJSON_AddBoolToObject(item, "title_manual", info->title_manual);
    cJSON_AddBoolToObject(item, "title_generated", info->title_generated);
    cJSON_AddStringToObject(item, "delivery_state", info->delivery_state);
    cJSON_AddStringToObject(item, "reply_channel", reply_channel(info));
    cJSON_AddBoolToObject(item, "can_send", can_send(info));
    cJSON_AddStringToObject(item, "run_state", claw_agent_mgr_session_state(info->session_id));
    cJSON_AddStringToObject(item, "boot_id", http_server_ctx()->boot_id);
    return item;
}

static esp_err_t query_number(httpd_req_t *req, const char *key, size_t fallback, size_t max, size_t *out)
{
    char buf[24];
    *out = fallback;
    if (http_server_query_get(req, key, buf, sizeof(buf)) != ESP_OK) return ESP_OK;
    if (!buf[0]) return ESP_ERR_INVALID_ARG;
    for (const char *p = buf; *p; p++) if (!isdigit((unsigned char)*p)) return ESP_ERR_INVALID_ARG;
    char *end;
    unsigned long value = strtoul(buf, &end, 10);
    if (*end || value > max) return ESP_ERR_INVALID_ARG;
    *out = value;
    return ESP_OK;
}

static esp_err_t sessions_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    claw_session_info_t *info = calloc(1, sizeof(*info));
    cJSON *result = NULL;
    if (!info) return http_server_webim_error(req, ESP_ERR_NO_MEM);
    esp_err_t err = ESP_OK;
    if (req->method == HTTP_POST) {
        err = claw_session_mgr_catalog_create(info);
        if (err == ESP_OK) { result = session_json(info); httpd_resp_set_status(req, "201 Created"); }
    } else {
        size_t offset = 0, limit = 30;
        char source[16] = "all";
        http_server_query_get(req, "source", source, sizeof(source));
        err = query_number(req, "cursor", 0, 100000, &offset);
        if (err == ESP_OK) err = query_number(req, "limit", 30, 50, &limit);
        if (err == ESP_OK) err = claw_session_mgr_catalog_list(source, offset, limit, &result);
        cJSON *items = cJSON_GetObjectItem(result, "items");
        for (cJSON *item = items ? items->child : NULL; item;) {
            cJSON *next = item->next;
            const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(item, "session"));
            err = claw_session_mgr_catalog_get(id, info);
            if (err != ESP_OK) break;
            if (!info->title[0]) {
                cJSON *history = NULL;
                esp_err_t read_err = claw_memory_read_session_messages(info->session_id, 0, 30, &history);
                if (read_err == ESP_OK && cJSON_GetNumberValue(cJSON_GetObjectItem(history, "total")) == 0) {
                    cJSON_Delete(history);
                    cJSON_Delete(cJSON_DetachItemViaPointer(items, item));
                    item = next;
                    continue;
                }
                cJSON *message;
                cJSON_ArrayForEach(message, cJSON_GetObjectItem(history, "messages")) {
                    const char *role = cJSON_GetStringValue(cJSON_GetObjectItem(message, "role"));
                    const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(message, "text"));
                    if (!role || strcmp(role, "user") != 0 || !text || !text[0]) continue;
                    size_t n = strnlen(text, sizeof(info->title) - 1);
                    while (n && ((unsigned char)text[n] & 0xc0) == 0x80) n--;
                    memcpy(info->title, text, n); info->title[n] = 0;
                    if (claw_session_mgr_catalog_set_title_for_session(info->session_id, info->title, false) != ESP_OK) ESP_LOGW("http_sessions", "Cannot save history title");
                    cJSON_ReplaceItemInObject(item, "title", cJSON_CreateString(info->title));
                    break;
                }
                cJSON_Delete(history);
            }
            cJSON_AddStringToObject(item, "reply_channel", reply_channel(info));
            cJSON_AddNumberToObject(item, "last_message_at", (double)info->last_message_at);
            cJSON_AddBoolToObject(item, "pinned", info->pinned);
            cJSON_AddBoolToObject(item, "title_manual", info->title_manual);
            cJSON_AddBoolToObject(item, "title_generated", info->title_generated);
            cJSON_AddBoolToObject(item, "can_send", can_send(info));
            cJSON_AddStringToObject(item, "run_state", claw_agent_mgr_session_state(info->session_id));
            item = next;
        }
        if (result) cJSON_AddStringToObject(result, "boot_id", http_server_ctx()->boot_id);
    }
    free(info);
    if (err != ESP_OK || !result) { cJSON_Delete(result); return http_server_webim_error(req, err != ESP_OK ? err : ESP_ERR_NO_MEM); }
    return http_server_send_json_response(req, result);
}

static esp_err_t session_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    const char *path = req->uri + strlen(SESSION_URI) + 1;
    size_t length = strcspn(path, "/?");
    if (length != CLAW_SESSION_PUBLIC_ID_SIZE - 1) return http_server_webim_error(req, ESP_ERR_INVALID_ARG);
    char id[CLAW_SESSION_PUBLIC_ID_SIZE];
    memcpy(id, path, length); id[length] = 0;
    for (size_t i = 0; i < length; i++) if (!isxdigit((unsigned char)id[i])) return http_server_webim_error(req, ESP_ERR_INVALID_ARG);
    const char *suffix = path + length;
    bool messages = strncmp(suffix, "/messages", 9) == 0 && (suffix[9] == 0 || suffix[9] == '?');
    if (!messages && *suffix && *suffix != '?') return http_server_webim_error(req, ESP_ERR_NOT_FOUND);
    claw_session_info_t *info = calloc(1, sizeof(*info));
    if (!info) return http_server_webim_error(req, ESP_ERR_NO_MEM);
    esp_err_t err = claw_session_mgr_catalog_get(id, info);
    cJSON *result = NULL, *body = NULL;
    if (err == ESP_OK && messages && req->method == HTTP_GET) {
        size_t before = 0, limit = 30;
        err = query_number(req, "before", 0, 1000000, &before);
        if (err == ESP_OK) err = query_number(req, "limit", 30, 50, &limit);
        if (err == ESP_OK) err = claw_memory_read_session_messages(info->session_id, before, limit, &result);
        if (err == ESP_OK) {
            /* Do not rewrite raw history: annotate the response in memory so a
             * tracked attachment that disappeared or changed is reported. */
            http_server_attachment_annotate_history(
                result, webim_history_attachment_status, NULL);
            cJSON_AddStringToObject(result, "delivery_state", info->delivery_state);
            cJSON_AddStringToObject(result, "run_state", claw_agent_mgr_session_state(info->session_id));
            cJSON_AddStringToObject(result, "boot_id", http_server_ctx()->boot_id);
        }
    } else if (err == ESP_OK && !messages) {
        if (req->method == HTTP_PATCH) {
            err = http_server_parse_json_body(req, &body);
            cJSON *title_json = cJSON_GetObjectItem(body, "title");
            cJSON *pinned_json = cJSON_GetObjectItem(body, "pinned");
            const char *title = cJSON_GetStringValue(title_json);
            if (err == ESP_OK && cJSON_IsString(title_json)) {
                err = claw_session_mgr_catalog_rename(id, title);
                if (err == ESP_OK) {
                    strlcpy(info->title, title, sizeof(info->title));
                    info->title_manual = true;
                }
            }
            if (err == ESP_OK && cJSON_IsBool(pinned_json)) {
                err = claw_session_mgr_catalog_set_pinned(id, cJSON_IsTrue(pinned_json));
                if (err == ESP_OK) info->pinned = cJSON_IsTrue(pinned_json);
            }
            if (err == ESP_OK && !cJSON_IsString(title_json) && !cJSON_IsBool(pinned_json)) {
                err = ESP_ERR_INVALID_ARG;
            }
            if (err == ESP_OK) result = session_json(info);
        } else if (req->method == HTTP_DELETE) {
            err = claw_agent_mgr_delete_session(id);
            if (err == ESP_OK) {
                /* The owned history is gone; drop only this positive Web Chat
                 * session's manifest metadata. Attachment files are never
                 * deleted by this path. */
                http_server_attachment_forget_session(id);
                result = cJSON_CreateObject();
                cJSON_AddBoolToObject(result, "ok", true);
            }
        } else result = session_json(info);
    } else if (err == ESP_OK) err = ESP_ERR_INVALID_ARG;
    free(info); cJSON_Delete(body);
    if (err != ESP_OK || !result) { cJSON_Delete(result); return http_server_webim_error(req, err != ESP_OK ? err : ESP_ERR_NO_MEM); }
    return http_server_send_json_response(req, result);
}

static esp_err_t webim_image_error(httpd_req_t *req, esp_err_t err, const char *detail)
{
    const char *status = "400 Bad Request";
    const char *code = "attachment_invalid";
    if (detail && strncmp(detail, WEBIM_OWNERSHIP_ERROR,
                          sizeof(WEBIM_OWNERSHIP_ERROR) - 1) == 0) {
        status = "503 Service Unavailable";
        code = "attachment_storage_unavailable";
    }
    else if (err == ESP_ERR_NOT_FOUND) { status = "404 Not Found"; code = "attachment_not_found"; }
    else if (err == ESP_ERR_INVALID_SIZE) { status = "413 Content Too Large"; code = "attachment_too_large"; }
    else if (err == ESP_ERR_NOT_SUPPORTED) {
        status = "415 Unsupported Media Type";
        code = detail && strncmp(detail, "Vision unavailable", 18) == 0
               ? "attachment_vision_unavailable" : "attachment_unsupported";
    }
    else if (err == ESP_ERR_INVALID_STATE) { status = "409 Conflict"; code = "attachment_changed"; }
    else if (err == ESP_FAIL) { status = "500 Internal Server Error"; code = "attachment_failed"; }
    else if (err == ESP_ERR_NO_MEM || err == ESP_ERR_TIMEOUT) { status = "503 Service Unavailable"; code = "attachment_busy"; }
    cJSON *json = cJSON_CreateObject();
    if (!json) return http_server_webim_error(req, ESP_ERR_NO_MEM);
    cJSON_AddStringToObject(json, "error", code);
    cJSON_AddStringToObject(json, "message", code);
    cJSON_AddStringToObject(json, "detail", detail ? detail : "");
    httpd_resp_set_status(req, status);
    return http_server_send_json_response(req, json);
}

esp_err_t http_server_webim_send_session(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    cJSON *body = NULL;
    cJSON *image_input = NULL;
    char *image_input_json = NULL;
    char *image_error = NULL;
    bool image_failed = false;
    esp_err_t err = http_server_parse_json_body(req, &body);
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(body, "session"));
    const char *message_id = cJSON_GetStringValue(cJSON_GetObjectItem(body, "client_message_id"));
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(body, "text"));
    cJSON *files = cJSON_GetObjectItem(body, "files");
    char *combined = NULL;
    claw_session_info_t *info = NULL;
    size_t text_len = 0;
    size_t combined_len = 0;
    size_t pinned_paths = 0;
    bool pins_owned = false;
    const char *manifest_paths[CLAW_WEB_IMAGE_MAX_COUNT] = {0};
    claw_utils_file_identity_t *manifest_identities = NULL;
    bool manifest_tracked = false;
    bool queued = false;
    const size_t file_prefix_len = sizeof(WEBIM_FILE_REFERENCE_PREFIX) - 1;
    if (err == ESP_OK && (!id || strlen(id) != 32 || !message_id || !message_id[0] || strlen(message_id) > 64 || !text)) err = ESP_ERR_INVALID_ARG;
    if (err == ESP_OK) {
        text_len = strlen(text);
        if (text_len > WEBIM_MESSAGE_MAX) err = ESP_ERR_INVALID_SIZE;
        else combined_len = text_len;
    }
    if (err == ESP_OK && files && (!cJSON_IsArray(files) ||
            cJSON_GetArraySize(files) > (int)CLAW_WEB_IMAGE_MAX_COUNT)) err = ESP_ERR_INVALID_ARG;
    cJSON *file;
    cJSON_ArrayForEach(file, files) {
        if (err != ESP_OK) break;
        const char *path = cJSON_GetStringValue(file);
        if (!claw_web_image_relative_path_valid(path) || !http_server_path_is_safe(path)) {
            err = ESP_ERR_INVALID_ARG; image_failed = true; break;
        }
        size_t path_len = strlen(path);
        size_t remaining = WEBIM_MESSAGE_MAX - combined_len;
        if (file_prefix_len > remaining || path_len > remaining - file_prefix_len) {
            err = ESP_ERR_INVALID_SIZE;
            break;
        }
        combined_len += file_prefix_len + path_len;
    }
    if (err == ESP_OK && combined_len == 0) err = ESP_ERR_INVALID_ARG;
    if (err == ESP_OK) {
        /* Accepted receipts retain this allocation. Reserve only the text and
         * compact display references, not the full message limit per receipt. */
        combined = malloc(combined_len + 1);
        info = calloc(1, sizeof(*info));
        if (!combined || !info) err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        char *cursor = combined;
        memcpy(cursor, text, text_len);
        cursor += text_len;
        cJSON_ArrayForEach(file, files) {
            const char *path = cJSON_GetStringValue(file);
            size_t path_len = strlen(path);
            memcpy(cursor, WEBIM_FILE_REFERENCE_PREFIX, file_prefix_len);
            cursor += file_prefix_len;
            memcpy(cursor, path, path_len);
            cursor += path_len;
        }
        *cursor = '\0';
    }
    if (err == ESP_OK) err = claw_session_mgr_catalog_get(id, info);
    if (err == ESP_OK && !can_send(info)) err = ESP_ERR_NOT_SUPPORTED;
    http_server_ctx_t *ctx = http_server_ctx();
    claw_core_message_receipt_t receipt = {0};
    bool duplicate = false;
    if (err == ESP_OK) {
        for (size_t i = 0; i < HTTP_WEBIM_RECEIPTS; i++) {
            http_webim_receipt_t *old = &ctx->webim_receipts[i];
            if (strcmp(old->message_id, message_id) != 0) continue;
            duplicate = true;
            if (strcmp(old->session, id) != 0 || !old->text || strcmp(old->text, combined) != 0) err = ESP_ERR_INVALID_STATE;
            else receipt.run_id = old->run_id;
            break;
        }
    }
    /* Deduplicate before touching files: an accepted send may be retried
     * after the local copy is gone. Never rerun Vision in that case. */
    if (err == ESP_OK && !duplicate && cJSON_GetArraySize(files) > 0) {
        claw_core_diagnostics_t diag = {0};
        claw_core_handle_t core = claw_agent_mgr_get_root_core();
        app_config_t *config = calloc(1, sizeof(*config));
        size_t image_limit = CLAW_WEB_IMAGE_MAX_BYTES;
        if (!config) err = ESP_ERR_NO_MEM;
        else if (!core || claw_core_get_diagnostics(core, &diag) != ESP_OK) err = ESP_ERR_TIMEOUT;
        else if (!diag.supports_vision) {
            err = ESP_ERR_NOT_SUPPORTED;
            image_error = strdup("Vision unavailable");
        } else if (ctx->services.load_config(config) != ESP_OK) err = ESP_FAIL;
        else if (strcmp(config->llm_backend_type, "openai_compatible") != 0 ||
                strcmp(config->llm_image_remote_url_only, "true") == 0 ||
                strcmp(config->llm_image_remote_url_only, "1") == 0) {
            err = ESP_ERR_NOT_SUPPORTED;
            image_error = strdup("Vision unavailable for local images on the selected backend");
        } else {
            unsigned long configured = strtoul(config->llm_default_image_max_bytes, NULL, 10);
            if (configured && configured < image_limit) image_limit = (size_t)configured;
        }
        if (config) { memset(config, 0, sizeof(*config)); free(config); }
        if (err == ESP_OK) {
            manifest_identities = calloc(CLAW_WEB_IMAGE_MAX_COUNT,
                                         sizeof(*manifest_identities));
            if (!manifest_identities) err = ESP_ERR_NO_MEM;
        }
        if (err == ESP_OK) {
            image_input = cJSON_CreateObject();
            cJSON *resolved = image_input ? cJSON_AddArrayToObject(image_input, "paths") : NULL;
            if (!resolved || !cJSON_AddStringToObject(image_input, "prompt",
                    text[0] ? text : "Describe the attached image(s) in the conversation language.")) err = ESP_ERR_NO_MEM;
            cJSON_ArrayForEach(file, files) {
                if (err != ESP_OK) break;
                char full_path[HTTP_SERVER_PATH_MAX];
                err = http_server_resolve_storage_path(cJSON_GetStringValue(file), full_path, sizeof(full_path));
                if (err == ESP_OK) {
                    cJSON *value = cJSON_CreateString(full_path);
                    if (!value || !cJSON_AddItemToArray(resolved, value)) {
                        cJSON_Delete(value);
                        err = ESP_ERR_NO_MEM;
                    }
                }
            }
            if (err == ESP_OK) {
                cJSON *resolved_path;
                size_t identity_index = 0;
                cJSON_ArrayForEach(resolved_path, resolved) {
                    if (identity_index >= CLAW_WEB_IMAGE_MAX_COUNT) {
                        err = ESP_ERR_INVALID_SIZE;
                        break;
                    }
                    err = claw_utils_file_pin_acquire(
                            cJSON_GetStringValue(resolved_path),
                            &manifest_identities[identity_index]);
                    if (err != ESP_OK) break;
                    pinned_paths++;
                    identity_index++;
                }
                if (err == ESP_OK) {
                    pins_owned = true;
                } else {
                    webim_release_image_pins(resolved, pinned_paths);
                    pinned_paths = 0;
                    image_error = strdup(webim_pin_error_detail(err));
                }
            }
            if (err == ESP_OK) err = claw_media_validate_web_images(resolved, image_limit, NULL, &image_error);
            if (err == ESP_OK) {
                size_t path_index = 0;
                cJSON_ArrayForEach(file, files) {
                    if (path_index >= pinned_paths) {
                        err = ESP_ERR_INVALID_STATE;
                        break;
                    }
                    manifest_paths[path_index++] = cJSON_GetStringValue(file);
                }
                if (err == ESP_OK && path_index != pinned_paths) err = ESP_ERR_INVALID_STATE;
            }
            if (err == ESP_OK) {
                /* Bind the accepted Web Chat references to durable identity
                 * before the request becomes visible to the queue. */
                err = http_server_attachment_track_temporary(
                        id, message_id, manifest_paths, manifest_identities,
                        pinned_paths);
                if (err == ESP_OK) {
                    manifest_tracked = true;
                } else {
                    image_error = strdup(WEBIM_OWNERSHIP_ERROR);
                }
            }
            if (err == ESP_OK) {
                image_input_json = cJSON_PrintUnformatted(image_input);
                if (!image_input_json) err = ESP_ERR_NO_MEM;
            }
        }
        image_failed = err != ESP_OK;
    }
    if (err == ESP_OK && !duplicate) {
        err = claw_agent_mgr_post_session_images(id, combined, message_id,
                strcmp(reply_channel(info), "web") != 0, image_input_json, &receipt);
        if (err == ESP_OK) {
            queued = true;
            http_webim_receipt_t *slot = &ctx->webim_receipts[ctx->webim_receipt_next++ % HTTP_WEBIM_RECEIPTS];
            free(slot->text); slot->text = combined; combined = NULL;
            strlcpy(slot->message_id, message_id, sizeof(slot->message_id));
            strlcpy(slot->session, id, sizeof(slot->session));
            slot->run_id = receipt.run_id;
            /* The user message is now owned by history; keep the identity
             * durable but stop it from being a TTL candidate. */
            if (manifest_tracked) {
                http_server_attachment_track_accepted(manifest_paths,
                                                      pinned_paths);
            }
        }
    }
    /* A tracked record whose queue publication never happened (queue error,
     * JSON print failure or any later pre-queue exit) becomes a temporary,
     * unreferenced TTL candidate instead of an indefinite pin. */
    if (manifest_tracked && !queued && err != ESP_OK) {
        http_server_attachment_track_unreferenced(manifest_paths, pinned_paths);
    }
    cJSON *result = NULL;
    if (err == ESP_OK) {
        result = cJSON_CreateObject();
        cJSON_AddNumberToObject(result, "run_id", receipt.run_id);
        cJSON_AddStringToObject(result, "client_message_id", message_id);
        cJSON_AddStringToObject(result, "state", "queued");
        cJSON_AddStringToObject(result, "boot_id", ctx->boot_id);
        httpd_resp_set_status(req, "202 Accepted");
    }
    /* A successful post transfers pin ownership to the queued request. Any
     * other exit releases only the pins this handler acquired. */
    if (pins_owned && err != ESP_OK) {
        webim_release_image_pins(
                cJSON_GetObjectItemCaseSensitive(image_input, "paths"),
                pinned_paths);
        pinned_paths = 0;
    }
    cJSON_Delete(body); cJSON_Delete(image_input); free(image_input_json);
    free(manifest_identities);
    free(combined); free(info);
    if (image_failed) {
        cJSON_Delete(result);
        esp_err_t reply = webim_image_error(req, err, image_error);
        free(image_error);
        return reply;
    }
    free(image_error);
    if (err != ESP_OK || !result) return http_server_webim_error(req, err != ESP_OK ? err : ESP_ERR_NO_MEM);
    return http_server_send_json_response(req, result);
}

esp_err_t http_server_register_webim_session_routes(httpd_handle_t server)
{
    static const httpd_uri_t routes[] = {
        {.uri = SESSION_URI, .method = HTTP_GET, .handler = sessions_handler},
        {.uri = SESSION_URI, .method = HTTP_POST, .handler = sessions_handler},
        {.uri = SESSION_URI "/*", .method = HTTP_GET, .handler = session_handler},
        {.uri = SESSION_URI "/*", .method = HTTP_PATCH, .handler = session_handler},
        {.uri = SESSION_URI "/*", .method = HTTP_DELETE, .handler = session_handler},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        esp_err_t err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}
