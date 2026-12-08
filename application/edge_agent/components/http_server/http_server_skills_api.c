/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Read-only Skills catalog for the Web UI. It exposes the registry that the
 * agent actually uses; no second skill manager is introduced.
 */
#include "http_server_priv.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"

#include "claw_skill.h"

typedef struct {
    cJSON *array;
} skill_catalog_ctx_t;

static esp_err_t catalog_entry(const claw_skill_catalog_entry_t *entry, void *user_ctx)
{
    skill_catalog_ctx_t *ctx = user_ctx;

    if (!ctx || !ctx->array || !entry || !entry->id) return ESP_OK;
    cJSON *item = cJSON_CreateObject();

    if (!item) return ESP_ERR_NO_MEM;
    cJSON_AddStringToObject(item, "id", entry->id);
    cJSON_AddStringToObject(item, "summary", entry->summary ? entry->summary : "");
    cJSON_AddStringToObject(item, "file", entry->file ? entry->file : "");
    cJSON_AddStringToObject(item, "mode",
                            entry->manage_mode == CLAW_SKILL_MANAGE_MODE_RUNTIME ?
                            "runtime" : "system");
    cJSON_AddBoolToObject(item, "runtime",
                          entry->manage_mode == CLAW_SKILL_MANAGE_MODE_RUNTIME);
    const char *dir = entry->skill_dir ? entry->skill_dir : "";
    cJSON_AddStringToObject(item, "source",
                            strncmp(dir, "/system", 7) == 0 ? "system" : "data");
    cJSON *groups = cJSON_CreateArray();

    if (groups) {
        for (size_t i = 0; i < entry->cap_group_count; i++) {
            if (entry->cap_groups && entry->cap_groups[i]) {
                cJSON_AddItemToArray(groups, cJSON_CreateString(entry->cap_groups[i]));
            }
        }
        cJSON_AddItemToObject(item, "cap_groups", groups);
    }
    cJSON_AddItemToArray(ctx->array, item);
    return ESP_OK;
}

static esp_err_t skills_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    cJSON *root = cJSON_CreateObject();
    cJSON *array = cJSON_CreateArray();

    if (!root || !array) {
        cJSON_Delete(root);
        cJSON_Delete(array);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    skill_catalog_ctx_t ctx = {.array = array};
    esp_err_t err = claw_skill_foreach_catalog_entry(catalog_entry, &ctx);

    if (err != ESP_OK) {
        cJSON_Delete(root);
        cJSON_Delete(array);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Skills registry unavailable");
    }
    cJSON_AddItemToObject(root, "skills", array);
    cJSON_AddNumberToObject(root, "count", cJSON_GetArraySize(array));
    return http_server_send_json_response(req, root);
}

/** Read-only SKILL.md body. The registry enforces its own document size limit. */
static esp_err_t skill_content_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    char id[96];
    if (http_server_query_get(req, "id", id, sizeof(id)) != ESP_OK || !id[0]) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "id required");
    }
    const size_t size = 20 * 1024 + 1;
    char *document = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    if (!document) document = malloc(size);
    if (!document) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
    esp_err_t err = claw_skill_read_catalog_document(id, document, size);
    if (err == ESP_ERR_NOT_FOUND) {
        free(document);
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "skill not found");
    }
    if (err != ESP_OK) {
        free(document);
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "skill document unavailable");
    }
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        free(document);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
    }
    cJSON_AddStringToObject(root, "id", id);
    cJSON_AddStringToObject(root, "content", document);
    free(document);
    return http_server_send_json_response(req, root);
}

esp_err_t http_server_register_skills_routes(httpd_handle_t server)
{
    static const httpd_uri_t routes[] = {
        {.uri = "/api/skills", .method = HTTP_GET, .handler = skills_handler},
        {.uri = "/api/skills/content", .method = HTTP_GET, .handler = skill_content_handler},
    };

    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        esp_err_t err = httpd_register_uri_handler(server, &routes[i]);

        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}
