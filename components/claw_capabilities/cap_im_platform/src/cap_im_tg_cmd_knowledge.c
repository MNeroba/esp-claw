/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Knowledge commands: /search and /recall.
 *
 * Both call existing subsystems directly: web search through the configured
 * provider capability and long-term memory through the stored item list. No
 * LLM round trip is involved.
 */
#include "cap_im_tg_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_memory.h"
#include "esp_log.h"

#define CAP_IM_TG_SEARCH_MAX      3500
#define CAP_IM_TG_SEARCH_BUF      4096
#define CAP_IM_TG_RECALL_MAX      5
#define CAP_IM_TG_RECALL_LINE     180
#define CAP_IM_TG_RECALL_BUF      1600

esp_err_t cap_im_tg_cmd_search(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *query = cap_im_tg_trim(ctx->args);
    char *input_json;
    char *output;
    cJSON *body;
    char reply[512];
    esp_err_t err;

    if (!query[0]) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SEARCH_USAGE));
    }
    body = cJSON_CreateObject();
    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(body, "query", query);
    input_json = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!input_json) {
        return ESP_ERR_NO_MEM;
    }
    output = calloc(1, CAP_IM_TG_SEARCH_BUF);
    if (!output) {
        free(input_json);
        return ESP_ERR_NO_MEM;
    }
    err = cap_im_tg_call_cap("web_search", input_json, output, CAP_IM_TG_SEARCH_BUF);
    free(input_json);
    if (err != ESP_OK || !output[0]) {
        cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, CAP_IM_TG_STR_SEARCH_FAILED,
                      err == ESP_OK ? "empty response" : esp_err_to_name(err));
        free(output);
        return cap_im_tg_reply(ctx, reply);
    }
    char *text = calloc(1, CAP_IM_TG_SEARCH_MAX + 64);

    if (!text) {
        free(output);
        return ESP_ERR_NO_MEM;
    }
    cap_im_tg_fmt(text, CAP_IM_TG_SEARCH_MAX + 64, ctx->lang, CAP_IM_TG_STR_SEARCH_TITLE, query);
    size_t used = strlen(text);

    snprintf(text + used, CAP_IM_TG_SEARCH_MAX + 64 - used, "\n\n%s", output);
    free(output);
    err = cap_im_tg_reply(ctx, text);
    free(text);
    return err;
}

static bool cap_im_tg_recall_matches(const char *text, const char *needle)
{
    size_t needle_len;

    if (!text || !needle || !needle[0]) {
        return false;
    }
    needle_len = strlen(needle);
    for (const char *cursor = text; *cursor; cursor++) {
        size_t i = 0;

        while (i < needle_len && cursor[i] &&
                tolower((unsigned char)cursor[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == needle_len) {
            return true;
        }
    }
    return false;
}

esp_err_t cap_im_tg_cmd_recall(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *query = cap_im_tg_trim(ctx->args);
    char *json = NULL;
    cJSON *root;
    size_t used = 0;
    char line[CAP_IM_TG_RECALL_LINE + 32];
    int matches = 0;
    esp_err_t err;

    if (!query[0]) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_RECALL_USAGE));
    }
    if (!claw_memory_is_ready()) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_MEMORY_UNAVAILABLE));
    }
    err = claw_memory_list(&json);
    if (err != ESP_OK) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_MEMORY_UNAVAILABLE));
    }
    root = cJSON_Parse(json);
    free(json);
    if (!cJSON_IsArray(root)) {
        cJSON_Delete(root);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_MEMORY_UNAVAILABLE));
    }
    char *lines = calloc(1, CAP_IM_TG_RECALL_BUF);
    char *text = calloc(1, CAP_IM_TG_RECALL_BUF + 64);

    if (!lines || !text) {
        free(lines);
        free(text);
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    cJSON *item = NULL;

    cJSON_ArrayForEach(item, root) {
        const char *content = cJSON_GetStringValue(cJSON_GetObjectItem(item, "content"));
        const char *tags = cJSON_GetStringValue(cJSON_GetObjectItem(item, "tags"));
        const char *keywords = cJSON_GetStringValue(cJSON_GetObjectItem(item, "keywords"));

        if (matches >= CAP_IM_TG_RECALL_MAX) {
            break;
        }
        if (!cap_im_tg_recall_matches(content, query) &&
                !cap_im_tg_recall_matches(tags, query) &&
                !cap_im_tg_recall_matches(keywords, query)) {
            continue;
        }
        snprintf(line, sizeof(line), "\n• %.150s", content ? content : "");
        if (used + strlen(line) + 8 < CAP_IM_TG_RECALL_BUF) {
            snprintf(lines + used, CAP_IM_TG_RECALL_BUF - used, "%s", line);
            used = strlen(lines);
        }
        matches++;
    }
    cJSON_Delete(root);
    if (matches == 0) {
        free(lines);
        free(text);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_RECALL_EMPTY));
    }
    cap_im_tg_fmt(text, CAP_IM_TG_RECALL_BUF + 64, ctx->lang, CAP_IM_TG_STR_RECALL_TITLE, matches);
    size_t text_used = strlen(text);

    snprintf(text + text_used, CAP_IM_TG_RECALL_BUF + 64 - text_used, "%s", lines);
    text_used = strlen(text);
    if (text_used + 80 < CAP_IM_TG_RECALL_BUF + 64) {
        snprintf(text + text_used, CAP_IM_TG_RECALL_BUF + 64 - text_used, "\n\n%s",
                 cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_RECALL_HINT));
    }
    free(lines);
    err = cap_im_tg_reply(ctx, text);
    free(text);
    return err;
}
