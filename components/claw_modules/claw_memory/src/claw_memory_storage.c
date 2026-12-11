/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_memory_internal.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "claw_utils_file.h"

static const char *TAG = "claw_memory";

/* FNV-1a 64. The revision text also carries the byte size, so a truncated or
 * extended log can never collide with the original just because the hash of
 * the prefix is unchanged. */
#define CLAW_MEMORY_FNV1A64_OFFSET 14695981039346656037ULL
#define CLAW_MEMORY_FNV1A64_PRIME  1099511628211ULL
#define CLAW_MEMORY_RECORDS_REVISION_FORMAT "fnv1a64:%016" PRIx64 ":%zu"

void claw_memory_records_revision(const void *data, size_t size,
                                  char *out, size_t out_size)
{
    const unsigned char *bytes = data;
    uint64_t hash = CLAW_MEMORY_FNV1A64_OFFSET;
    size_t i;

    if (!out || out_size == 0) {
        return;
    }
    for (i = 0; i < size && bytes; i++) {
        hash ^= bytes[i];
        hash *= CLAW_MEMORY_FNV1A64_PRIME;
    }
    snprintf(out, out_size, CLAW_MEMORY_RECORDS_REVISION_FORMAT, hash, size);
}

esp_err_t claw_memory_read_records_snapshot(char **out_bytes, size_t *out_size)
{
    FILE *file = NULL;
    long file_size = 0;
    char *buffer = NULL;
    size_t read_bytes;

    if (!out_bytes || !out_size) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_bytes = NULL;
    *out_size = 0;

    file = fopen(s_memory.records_path, "rb");
    if (!file) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    if (fseek(file, 0, SEEK_END) != 0 ||
        (file_size = ftell(file)) < 0 ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return ESP_FAIL;
    }
    buffer = calloc(1, (size_t)file_size + 1);
    if (!buffer) {
        fclose(file);
        return ESP_ERR_NO_MEM;
    }
    read_bytes = file_size > 0 ? fread(buffer, 1, (size_t)file_size, file) : 0;
    if (read_bytes != (size_t)file_size) {
        free(buffer);
        fclose(file);
        return ESP_FAIL;
    }
    if (fclose(file) != 0) {
        free(buffer);
        return ESP_FAIL;
    }
    buffer[file_size] = '\0';
    *out_bytes = buffer;
    *out_size = (size_t)file_size;
    return ESP_OK;
}

esp_err_t claw_memory_read_records_revision(char *out, size_t out_size)
{
    char *bytes = NULL;
    size_t size = 0;
    esp_err_t err;

    if (!out || out_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    err = claw_memory_read_records_snapshot(&bytes, &size);
    if (err == ESP_ERR_NOT_FOUND) {
        claw_memory_records_revision(NULL, 0, out, out_size);
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }
    claw_memory_records_revision(bytes, size, out, out_size);
    free(bytes);
    return ESP_OK;
}


static cJSON *claw_memory_new_index_root(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *summaries = cJSON_CreateArray();
    cJSON *keyword_index = cJSON_CreateObject();

    if (!root || !summaries || !keyword_index) {
        goto fail;
    }
    if (!cJSON_AddNumberToObject(root, "version", 3) ||
        !cJSON_AddNumberToObject(root, "next_summary_id", 1) ||
        !cJSON_AddNumberToObject(root, "last_compact_digest_size", 0)) {
        goto fail;
    }
    if (!cJSON_AddItemToObject(root, "summaries", summaries)) {
        goto fail;
    }
    summaries = NULL;
    if (!cJSON_AddItemToObject(root, "keyword_index", keyword_index)) {
        goto fail;
    }
    keyword_index = NULL;
    return root;

fail:
    cJSON_Delete(root);
    cJSON_Delete(summaries);
    cJSON_Delete(keyword_index);
    return NULL;
}

/* Replace a root member without leaking the fresh node when the add fails:
 * cJSON_AddItemToObject only takes ownership on success. */
static esp_err_t claw_memory_index_replace_item(cJSON *root, const char *key, cJSON *item)
{
    if (!root || !key || !item) {
        cJSON_Delete(item);
        return ESP_ERR_INVALID_ARG;
    }
    cJSON_DeleteItemFromObject(root, key);
    if (!cJSON_AddItemToObject(root, key, item)) {
        cJSON_Delete(item);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static esp_err_t claw_memory_index_replace_number(cJSON *root, const char *key, double value)
{
    if (!root || !key) {
        return ESP_ERR_INVALID_ARG;
    }
    cJSON_DeleteItemFromObject(root, key);
    if (!cJSON_AddNumberToObject(root, key, value)) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static const char *claw_memory_index_records_revision(cJSON *index_root)
{
    const char *revision;

    if (!index_root) {
        return NULL;
    }
    revision = cJSON_GetStringValue(cJSON_GetObjectItem(index_root, "records_revision"));
    if (!revision || !revision[0]) {
        return NULL;
    }
    return revision;
}

esp_err_t claw_memory_index_set_records_revision(cJSON *index_root,
                                                 const char *revision)
{
    if (!index_root || !revision || !revision[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    cJSON_DeleteItemFromObject(index_root, "records_revision");
    if (!cJSON_AddStringToObject(index_root, "records_revision", revision)) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t claw_memory_load_index(cJSON **out_root)
{
    char *raw = NULL;
    cJSON *root = NULL;
    esp_err_t err;

    if (!out_root) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_root = NULL;

    err = read_file_dup(s_memory.index_path, &raw);
    if (err == ESP_ERR_NOT_FOUND) {
        root = claw_memory_new_index_root();
        if (!root) {
            return ESP_ERR_NO_MEM;
        }
        *out_root = root;
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }

    root = cJSON_Parse(raw);
    free(raw);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        ESP_LOGE(TAG, "Failed to parse memory index: %s", s_memory.index_path);
        return ESP_FAIL;
    }

    /* Repair legacy/malformed members without leaking a fresh node when an
     * add fails (cJSON takes ownership only on success). */
    if (!cJSON_IsArray(cJSON_GetObjectItem(root, "summaries"))) {
        err = claw_memory_index_replace_item(root, "summaries", cJSON_CreateArray());
        if (err != ESP_OK) {
            cJSON_Delete(root);
            return err;
        }
    }
    if (!cJSON_IsNumber(cJSON_GetObjectItem(root, "next_summary_id"))) {
        err = claw_memory_index_replace_number(root, "next_summary_id", 1);
        if (err != ESP_OK) {
            cJSON_Delete(root);
            return err;
        }
    }
    if (!cJSON_IsNumber(cJSON_GetObjectItem(root, "last_compact_digest_size"))) {
        err = claw_memory_index_replace_number(root, "last_compact_digest_size", 0);
        if (err != ESP_OK) {
            cJSON_Delete(root);
            return err;
        }
    }
    if (!cJSON_IsObject(cJSON_GetObjectItem(root, "keyword_index"))) {
        err = claw_memory_index_replace_item(root, "keyword_index", cJSON_CreateObject());
        if (err != ESP_OK) {
            cJSON_Delete(root);
            return err;
        }
    }
    {
        /* An absent revision is a legacy/first-boot index and forces boot
         * reconciliation. A non-string value is never accepted as proof. */
        cJSON *revision = cJSON_GetObjectItem(root, "records_revision");

        if (revision && (!cJSON_IsString(revision) || !revision->valuestring[0])) {
            cJSON_DeleteItemFromObject(root, "records_revision");
        }
    }
    {
        cJSON *summaries = cJSON_GetObjectItem(root, "summaries");
        int i;

        for (i = cJSON_GetArraySize(summaries) - 1; i >= 0; i--) {
            cJSON *summary = cJSON_GetArrayItem(summaries, i);
            cJSON *clean = NULL;
            cJSON *summary_id_item = cJSON_GetObjectItem(summary, "summary_id");
            cJSON *ref_count_item = cJSON_GetObjectItem(summary, "ref_count");
            const char *label = cJSON_GetStringValue(cJSON_GetObjectItem(summary, "label"));
            int summary_id = cJSON_IsNumber(summary_id_item) ? summary_id_item->valueint : 0;
            int ref_count = cJSON_IsNumber(ref_count_item) ? ref_count_item->valueint : 0;

            if (!label || !label[0]) {
                cJSON_DeleteItemFromArray(summaries, i);
                continue;
            }

            clean = cJSON_CreateObject();
            if (!clean ||
                !cJSON_AddNumberToObject(clean, "summary_id", summary_id > 0 ? summary_id : 0) ||
                !cJSON_AddStringToObject(clean, "label", label) ||
                !cJSON_AddNumberToObject(clean, "ref_count", ref_count > 0 ? ref_count : 0)) {
                cJSON_Delete(clean);
                cJSON_Delete(root);
                return ESP_ERR_NO_MEM;
            }
            if (!cJSON_ReplaceItemInArray(summaries, i, clean)) {
                cJSON_Delete(clean);
                cJSON_Delete(root);
                return ESP_ERR_NO_MEM;
            }
        }
    }

    *out_root = root;
    return ESP_OK;
}

esp_err_t claw_memory_publish_index_markdown(cJSON *index_root, const char *markdown)
{
    char *index_text;
    esp_err_t err;

    if (!index_root || !markdown) {
        return ESP_ERR_INVALID_ARG;
    }
    index_text = cJSON_PrintUnformatted(index_root);
    if (!index_text) {
        return ESP_ERR_NO_MEM;
    }
    err = claw_utils_file_pair_publish(s_memory.index_path,
                                       index_text, strlen(index_text),
                                       s_memory.markdown_path,
                                       markdown, strlen(markdown));
    free(index_text);
    return err;
}

esp_err_t claw_memory_recover_pair_publication(void)
{
    claw_utils_file_pair_recovery_t action = CLAW_UTILS_FILE_PAIR_RETAINED;
    esp_err_t err = claw_utils_file_pair_txn_recover(s_memory.index_path,
                                                     s_memory.markdown_path,
                                                     &action);

    if (err == ESP_ERR_NOT_FOUND) {
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG,
                 "Memory index/MEMORY.md pair recovery did not resolve (action=%d): %s",
                 (int)action,
                 esp_err_to_name(err));
        return err;
    }
    ESP_LOGW(TAG,
             "Recovered memory index/MEMORY.md pair action=%d",
             (int)action);
    return ESP_OK;
}

cJSON *claw_memory_find_summary_by_label(cJSON *index_root, const char *label)
{
    cJSON *summaries;
    cJSON *item;

    if (!index_root || !label || !label[0]) {
        return NULL;
    }
    summaries = cJSON_GetObjectItem(index_root, "summaries");
    cJSON_ArrayForEach(item, summaries) {
        const char *existing = cJSON_GetStringValue(cJSON_GetObjectItem(item, "label"));
        if (existing && strcmp(existing, label) == 0) {
            return item;
        }
    }
    return NULL;
}

cJSON *claw_memory_find_summary_by_id(cJSON *index_root, int summary_id)
{
    cJSON *summaries;
    cJSON *item;

    if (!index_root || summary_id <= 0) {
        return NULL;
    }
    summaries = cJSON_GetObjectItem(index_root, "summaries");
    cJSON_ArrayForEach(item, summaries) {
        cJSON *id = cJSON_GetObjectItem(item, "summary_id");
        if (cJSON_IsNumber(id) && id->valueint == summary_id) {
            return item;
        }
    }
    return NULL;
}

static int claw_memory_next_summary_id(cJSON *index_root)
{
    cJSON *item = cJSON_GetObjectItem(index_root, "next_summary_id");

    if (!cJSON_IsNumber(item) || item->valueint <= 0) {
        if (claw_memory_index_replace_number(index_root, "next_summary_id", 1) != ESP_OK) {
            return 0;
        }
        item = cJSON_GetObjectItem(index_root, "next_summary_id");
    }
    return cJSON_IsNumber(item) ? item->valueint : 0;
}

static esp_err_t claw_memory_set_next_summary_id(cJSON *index_root, int next_id)
{
    return claw_memory_index_replace_number(index_root, "next_summary_id", next_id);
}

esp_err_t claw_memory_ensure_summary_label(cJSON *index_root,
                                           const char *label,
                                           int preferred_id,
                                           int *out_summary_id)
{
    cJSON *summary;
    cJSON *summaries;
    cJSON *summary_id_item;
    int next_id;
    int current_next_id;

    if (!index_root || !label || !label[0] || !out_summary_id) {
        return ESP_ERR_INVALID_ARG;
    }

    summary = claw_memory_find_summary_by_label(index_root, label);
    if (summary) {
        summary_id_item = cJSON_GetObjectItem(summary, "summary_id");
        if (!cJSON_IsNumber(summary_id_item) || summary_id_item->valueint <= 0) {
            return ESP_FAIL;
        }
        *out_summary_id = summary_id_item->valueint;
        return ESP_OK;
    }

    summaries = cJSON_GetObjectItem(index_root, "summaries");
    if (!cJSON_IsArray(summaries)) {
        return ESP_FAIL;
    }

    current_next_id = claw_memory_next_summary_id(index_root);
    if (current_next_id <= 0) {
        return ESP_ERR_NO_MEM;
    }
    next_id = current_next_id;
    if (preferred_id > 0 && !claw_memory_find_summary_by_id(index_root, preferred_id)) {
        next_id = preferred_id;
    }

    summary = cJSON_CreateObject();
    if (!summary) {
        return ESP_ERR_NO_MEM;
    }
    if (!cJSON_AddNumberToObject(summary, "summary_id", next_id) ||
        !cJSON_AddStringToObject(summary, "label", label) ||
        !cJSON_AddNumberToObject(summary, "ref_count", 0)) {
        cJSON_Delete(summary);
        return ESP_ERR_NO_MEM;
    }
    if (next_id >= current_next_id &&
        claw_memory_set_next_summary_id(index_root, next_id + 1) != ESP_OK) {
        cJSON_Delete(summary);
        return ESP_ERR_NO_MEM;
    }
    if (!cJSON_AddItemToArray(summaries, summary)) {
        cJSON_Delete(summary);
        return ESP_ERR_NO_MEM;
    }
    *out_summary_id = next_id;
    return ESP_OK;
}

esp_err_t claw_memory_adjust_summary_stats(cJSON *index_root,
                                           const claw_memory_item_t *item,
                                           int ref_delta)
{
    size_t i;

    if (!index_root || !item) {
        return ESP_ERR_INVALID_ARG;
    }

    for (i = 0; i < item->summary_id_count && i < CLAW_MEMORY_MAX_SUMMARIES; i++) {
        cJSON *summary = claw_memory_find_summary_by_id(index_root, item->summary_ids[i]);
        cJSON *ref_count;

        if (!summary) {
            continue;
        }
        ref_count = cJSON_GetObjectItem(summary, "ref_count");
        if (!cJSON_IsNumber(ref_count)) {
            if (claw_memory_index_replace_number(summary, "ref_count", 0) != ESP_OK) {
                return ESP_ERR_NO_MEM;
            }
            ref_count = cJSON_GetObjectItem(summary, "ref_count");
            if (!cJSON_IsNumber(ref_count)) {
                return ESP_FAIL;
            }
        }

        ref_count->valueint += ref_delta;
        if (ref_count->valueint < 0) {
            ref_count->valueint = 0;
        }
        ref_count->valuedouble = (double)ref_count->valueint;
    }
    return ESP_OK;
}

void claw_memory_remove_unused_summaries(cJSON *index_root)
{
    cJSON *summaries;
    int i;

    if (!index_root) {
        return;
    }

    summaries = cJSON_GetObjectItem(index_root, "summaries");
    if (!cJSON_IsArray(summaries)) {
        return;
    }

    for (i = cJSON_GetArraySize(summaries) - 1; i >= 0; i--) {
        cJSON *item = cJSON_GetArrayItem(summaries, i);
        cJSON *ref_count = cJSON_GetObjectItem(item, "ref_count");
        if (!cJSON_IsNumber(ref_count) || ref_count->valueint <= 0) {
            cJSON_DeleteItemFromArray(summaries, i);
        }
    }
}

void claw_memory_item_list_free(claw_memory_item_list_t *list)
{
    if (!list) {
        return;
    }
    free(list->items);
    memset(list, 0, sizeof(*list));
}

esp_err_t claw_memory_item_list_push(claw_memory_item_list_t *list,
                                     const claw_memory_item_t *item)
{
    claw_memory_item_t *new_items;
    size_t new_capacity;

    if (!list || !item) {
        return ESP_ERR_INVALID_ARG;
    }
    if (list->count < list->capacity) {
        list->items[list->count++] = *item;
        return ESP_OK;
    }

    new_capacity = list->capacity == 0 ? 8 : list->capacity * 2;
    new_items = realloc(list->items, new_capacity * sizeof(*new_items));
    if (!new_items) {
        return ESP_ERR_NO_MEM;
    }
    list->items = new_items;
    list->capacity = new_capacity;
    list->items[list->count++] = *item;
    return ESP_OK;
}

int claw_memory_find_item_index(const claw_memory_item_list_t *list, const char *memory_id)
{
    size_t i;

    if (!list || !memory_id || !memory_id[0]) {
        return -1;
    }
    for (i = 0; i < list->count; i++) {
        if (strcmp(list->items[i].id, memory_id) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static void claw_memory_read_item_field_string(cJSON *json,
                                               const char *key,
                                               char *dst,
                                               size_t dst_size)
{
    const char *value = cJSON_GetStringValue(cJSON_GetObjectItem(json, key));

    if (value) {
        safe_copy(dst, dst_size, value);
    }
}

static uint32_t claw_memory_json_u32(cJSON *json, const char *name, uint32_t fallback)
{
    cJSON *value = cJSON_GetObjectItem(json, name);
    double number;

    if (!cJSON_IsNumber(value)) {
        return fallback;
    }
    number = cJSON_GetNumberValue(value);
    /* NaN compares false, so test the positive bound explicitly. */
    if (!(number >= 0.0) || number > (double)UINT32_MAX) {
        return fallback;
    }
    return (uint32_t)number;
}

static void claw_memory_item_from_json(cJSON *json, claw_memory_item_t *item)
{
    cJSON *summary_ids;
    size_t i;

    memset(item, 0, sizeof(*item));
    claw_memory_read_item_field_string(json, "id", item->id, sizeof(item->id));
    claw_memory_read_item_field_string(json, "source", item->source, sizeof(item->source));
    claw_memory_read_item_field_string(json, "content", item->content, sizeof(item->content));
    claw_memory_read_item_field_string(json, "tags", item->tags, sizeof(item->tags));
    claw_memory_read_item_field_string(json, "keywords", item->keywords, sizeof(item->keywords));
    item->created_at = claw_memory_json_u32(json, "created_at", 0);
    item->updated_at = claw_memory_json_u32(json, "updated_at", 0);
    item->access_count = (uint16_t)claw_memory_json_u32(json, "access_count", 0);
    if (item->access_count > UINT16_MAX) {
        item->access_count = UINT16_MAX;
    }
    item->deleted = (uint8_t)cJSON_IsTrue(cJSON_GetObjectItem(json, "deleted"));

    summary_ids = cJSON_GetObjectItem(json, "summary_ids");
    if (cJSON_IsArray(summary_ids)) {
        item->summary_id_count = (uint8_t)cJSON_GetArraySize(summary_ids);
        if (item->summary_id_count > CLAW_MEMORY_MAX_SUMMARIES) {
            item->summary_id_count = CLAW_MEMORY_MAX_SUMMARIES;
        }
        for (i = 0; i < item->summary_id_count; i++) {
            cJSON *entry = cJSON_GetArrayItem(summary_ids, (int)i);
            item->summary_ids[i] = (uint16_t)cJSON_GetNumberValue(entry);
        }
    }
}

/* The append-log schema. Every cJSON creation/adoption is checked so a failed
 * allocation can never produce a truncated or half-populated record. */
static cJSON *claw_memory_item_record_to_json(const claw_memory_item_t *item)
{
    cJSON *json = NULL;
    cJSON *summary_ids = NULL;
    size_t i;

    if (!item) {
        return NULL;
    }

    json = cJSON_CreateObject();
    summary_ids = cJSON_CreateArray();
    if (!json || !summary_ids) {
        goto fail;
    }
    if (!cJSON_AddStringToObject(json, "id", item->id) ||
        !cJSON_AddStringToObject(json, "source", item->source) ||
        !cJSON_AddStringToObject(json, "content", item->content) ||
        !cJSON_AddStringToObject(json, "tags", item->tags) ||
        !cJSON_AddStringToObject(json, "keywords", item->keywords) ||
        !cJSON_AddNumberToObject(json, "created_at", item->created_at) ||
        !cJSON_AddNumberToObject(json, "updated_at", item->updated_at) ||
        !cJSON_AddNumberToObject(json, "access_count", item->access_count) ||
        !cJSON_AddBoolToObject(json, "deleted", item->deleted != 0)) {
        goto fail;
    }

    for (i = 0; i < item->summary_id_count && i < CLAW_MEMORY_MAX_SUMMARIES; i++) {
        cJSON *entry = cJSON_CreateNumber(item->summary_ids[i]);

        if (!entry || !cJSON_AddItemToArray(summary_ids, entry)) {
            cJSON_Delete(entry);
            goto fail;
        }
    }
    if (!cJSON_AddItemToObject(json, "summary_ids", summary_ids)) {
        goto fail;
    }
    summary_ids = NULL;
    return json;

fail:
    cJSON_Delete(json);
    cJSON_Delete(summary_ids);
    return NULL;
}

cJSON *claw_memory_item_to_json(const claw_memory_item_t *item, cJSON *index_root)
{
    cJSON *json = NULL;
    cJSON *summary_labels = NULL;
    size_t i;

    if (!item) {
        return NULL;
    }

    json = claw_memory_item_record_to_json(item);
    summary_labels = cJSON_CreateArray();
    if (!json || !summary_labels) {
        goto fail;
    }

    for (i = 0; i < item->summary_id_count && i < CLAW_MEMORY_MAX_SUMMARIES; i++) {
        cJSON *summary = index_root ? claw_memory_find_summary_by_id(index_root, item->summary_ids[i]) : NULL;
        const char *label = summary ? cJSON_GetStringValue(cJSON_GetObjectItem(summary, "label")) : NULL;

        if (label) {
            cJSON *entry = cJSON_CreateString(label);

            if (!entry || !cJSON_AddItemToArray(summary_labels, entry)) {
                cJSON_Delete(entry);
                goto fail;
            }
        }
    }
    if (!cJSON_AddItemToObject(json, "summary_labels", summary_labels)) {
        goto fail;
    }
    summary_labels = NULL;
    return json;

fail:
    cJSON_Delete(json);
    cJSON_Delete(summary_labels);
    return NULL;
}

esp_err_t claw_memory_append_record(const claw_memory_item_t *item)
{
    cJSON *json = NULL;
    char *text = NULL;
    char *line = NULL;
    size_t size_before;
    size_t line_size;
    esp_err_t err;

    if (!item) {
        return ESP_ERR_INVALID_ARG;
    }

    json = claw_memory_item_record_to_json(item);
    if (!json) {
        return ESP_ERR_NO_MEM;
    }
    text = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    if (!text) {
        return ESP_ERR_NO_MEM;
    }

    line = dup_printf("%s\n", text);
    free(text);
    if (!line) {
        return ESP_ERR_NO_MEM;
    }
    line_size = strlen(line);

    /* Verify that the append retained exactly the bytes built above. The
     * revision published by the caller is computed from the file after this
     * check, so a partial append can never be paired with a derived document
     * that claims a complete record. */
    size_before = file_size_bytes(s_memory.records_path);
    err = append_file_text(s_memory.records_path, line);
    free(line);
    if (err != ESP_OK) {
        return err;
    }
    if (file_size_bytes(s_memory.records_path) != size_before + line_size) {
        ESP_LOGE(TAG, "Memory append size verification failed: %s", s_memory.records_path);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t claw_memory_load_record_line(claw_memory_item_list_t *list,
                                              const char *line,
                                              claw_memory_item_t *item)
{
    cJSON *json;
    int idx;

    if (!line || !line[0] || !list || !item) {
        return ESP_ERR_INVALID_STATE;
    }

    json = cJSON_Parse(line);
    if (!json) {
        ESP_LOGE(TAG, "Malformed memory record in %s", s_memory.records_path);
        return ESP_ERR_INVALID_STATE;
    }
    claw_memory_item_from_json(json, item);
    cJSON_Delete(json);
    if (!item->id[0]) {
        ESP_LOGE(TAG, "Memory record without id in %s", s_memory.records_path);
        return ESP_ERR_INVALID_STATE;
    }

    idx = claw_memory_find_item_index(list, item->id);
    if (idx >= 0) {
        list->items[idx] = *item;
        return ESP_OK;
    }
    return claw_memory_item_list_push(list, item);
}

esp_err_t claw_memory_parse_items_buffer(const char *bytes, size_t size,
                                         claw_memory_item_list_t *out_list)
{
    claw_memory_item_t *item = NULL;
    claw_memory_item_list_t list = {0};
    claw_memory_text_buffer_t line = {0};
    size_t offset;
    esp_err_t err = ESP_OK;

    if (!out_list || (!bytes && size > 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_list, 0, sizeof(*out_list));

    item = calloc(1, sizeof(*item));
    if (!item) {
        return ESP_ERR_NO_MEM;
    }
    claw_memory_text_buffer_init(&line, CLAW_MEMORY_RECORD_LINE_MAX);

    for (offset = 0; offset < size; offset++) {
        char ch = bytes[offset];

        if (ch == '\n') {
            if (line.length > 0 && line.data[line.length - 1] == '\r') {
                line.data[--line.length] = '\0';
            }
            /* Blank records are malformed; a trailing newline at EOF is
             * consumed here and never becomes an empty record. */
            if (line.length == 0) {
                err = ESP_ERR_INVALID_STATE;
                goto out;
            }
            err = claw_memory_load_record_line(&list, line.data, item);
            if (err != ESP_OK) {
                goto out;
            }
            claw_memory_text_buffer_reset(&line);
            continue;
        }
        if (ch == '\0') {
            err = ESP_ERR_INVALID_STATE;
            goto out;
        }
        err = claw_memory_text_buffer_append(&line, &ch, 1);
        if (err != ESP_OK) {
            goto out;
        }
    }

    /* A final record without its newline is a torn/partial append. Compaction
     * must fail closed rather than silently dropping or accepting it. */
    if (line.length > 0) {
        ESP_LOGE(TAG, "Partial memory record at end of %s", s_memory.records_path);
        err = ESP_ERR_INVALID_STATE;
        goto out;
    }

out:
    claw_memory_text_buffer_free(&line);
    free(item);
    if (err != ESP_OK) {
        claw_memory_item_list_free(&list);
        return err;
    }
    *out_list = list;
    return ESP_OK;
}

esp_err_t claw_memory_load_current_items(claw_memory_item_list_t *out_list)
{
    char *bytes = NULL;
    size_t size = 0;
    esp_err_t err;

    if (!out_list) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_list, 0, sizeof(*out_list));

    err = claw_memory_read_records_snapshot(&bytes, &size);
    if (err == ESP_ERR_NOT_FOUND) {
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to read memory records: %s", s_memory.records_path);
        return err;
    }
    err = claw_memory_parse_items_buffer(bytes, size, out_list);
    free(bytes);
    return err;
}

int claw_memory_sort_by_priority_desc(const void *a, const void *b)
{
    const claw_memory_item_t *ia = (const claw_memory_item_t *)a;
    const claw_memory_item_t *ib = (const claw_memory_item_t *)b;

    if (ia->access_count != ib->access_count) {
        return (int)ib->access_count - (int)ia->access_count;
    }
    if (ia->updated_at != ib->updated_at) {
        return (ib->updated_at > ia->updated_at) ? 1 : -1;
    }
    return strcmp(ia->id, ib->id);
}

static void claw_memory_format_timestamp(uint32_t ts, char *buf, size_t buf_size)
{
    time_t raw_ts;
    struct tm tm_info;

    if (!buf || buf_size == 0) {
        return;
    }

    buf[0] = '\0';
    if (ts == 0) {
        safe_copy(buf, buf_size, "-");
        return;
    }

    raw_ts = (time_t)ts;
    if (!localtime_r(&raw_ts, &tm_info) ||
        strftime(buf, buf_size, "%Y-%m-%d %H:%M:%S", &tm_info) == 0) {
        snprintf(buf, buf_size, "%" PRIu32, ts);
    }
}

void claw_memory_append_digest_line(const char *action,
                                    const claw_memory_item_t *item,
                                    const char *extra)
{
    char timestamp[16];
    char *line;

    snprintf(timestamp, sizeof(timestamp), "%" PRIu32, claw_memory_now_sec());
    line = dup_printf("%s\t%s\t%s%s%s\n",
                      timestamp,
                      action ? action : "unknown",
                      item && item->id[0] ? item->id : "-",
                      extra ? "\t" : "",
                      extra ? extra : "");
    if (!line) {
        return;
    }
    append_file_text(s_memory.digest_path, line);
    free(line);
}

static esp_err_t claw_memory_keyword_index_add_term(cJSON *keyword_index,
                                                    const char *memory_id,
                                                    const char *term)
{
    cJSON *entry = NULL;
    cJSON *id_item = NULL;
    char normalized[48];
    bool exists = false;

    if (!keyword_index || !memory_id || !memory_id[0] || !term || !term[0]) {
        return ESP_OK;
    }

    safe_copy(normalized, sizeof(normalized), term);
    trim_whitespace(normalized);
    if (!normalized[0]) {
        return ESP_OK;
    }

    entry = cJSON_GetObjectItem(keyword_index, normalized);
    if (!cJSON_IsArray(entry)) {
        entry = cJSON_CreateArray();
        if (!entry) {
            return ESP_ERR_NO_MEM;
        }
        if (!cJSON_AddItemToObject(keyword_index, normalized, entry)) {
            cJSON_Delete(entry);
            return ESP_ERR_NO_MEM;
        }
    }

    cJSON_ArrayForEach(id_item, entry) {
        const char *existing = cJSON_GetStringValue(id_item);
        if (existing && strcmp(existing, memory_id) == 0) {
            exists = true;
            break;
        }
    }
    if (!exists) {
        cJSON *value = cJSON_CreateString(memory_id);

        if (!value || !cJSON_AddItemToArray(entry, value)) {
            cJSON_Delete(value);
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}

static esp_err_t claw_memory_keyword_index_add_csv(cJSON *keyword_index,
                                                   const char *memory_id,
                                                   const char *csv_text)
{
    char csv_copy[160];
    char *token = NULL;
    char *saveptr = NULL;

    if (!keyword_index || !memory_id || !memory_id[0] || !csv_text || !csv_text[0]) {
        return ESP_OK;
    }

    safe_copy(csv_copy, sizeof(csv_copy), csv_text);
    token = strtok_r(csv_copy, ",;/|", &saveptr);
    while (token) {
        esp_err_t err = claw_memory_keyword_index_add_term(keyword_index, memory_id, token);

        if (err != ESP_OK) {
            return err;
        }
        token = strtok_r(NULL, ",;/|", &saveptr);
    }
    return ESP_OK;
}

esp_err_t claw_memory_rebuild_keyword_index(cJSON *index_root,
                                            const claw_memory_item_list_t *items)
{
    cJSON *keyword_index = cJSON_CreateObject();
    esp_err_t err;
    size_t i;

    if (!index_root || !keyword_index) {
        cJSON_Delete(keyword_index);
        return ESP_ERR_NO_MEM;
    }

    for (i = 0; items && i < items->count; i++) {
        const claw_memory_item_t *item = &items->items[i];

        if (item->deleted || !item->id[0]) {
            continue;
        }
        err = claw_memory_keyword_index_add_csv(keyword_index, item->id, item->keywords);
        if (err == ESP_OK && !item->keywords[0]) {
            err = claw_memory_keyword_index_add_csv(keyword_index, item->id, item->tags);
        }
        if (err != ESP_OK) {
            cJSON_Delete(keyword_index);
            return err;
        }
    }
    err = claw_memory_index_replace_item(index_root, "keyword_index", keyword_index);
    return err;
}

esp_err_t claw_memory_export_markdown_internal(char **out_markdown,
                                               const claw_memory_item_list_t *items,
                                               cJSON *index_root)
{
    cJSON *summaries = NULL;
    cJSON *summary = NULL;
    claw_memory_text_buffer_t buffer = {0};
    claw_memory_item_list_t sorted = {0};
    esp_err_t err = ESP_OK;
    size_t i;

    if (!out_markdown) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_markdown = NULL;

    claw_memory_text_buffer_init(&buffer, CLAW_MEMORY_MARKDOWN_TEXT_MAX);

    err = claw_memory_text_buffer_append_cstr(&buffer, "# Long-term Memory\n\n");
    if (err != ESP_OK) {
        goto out;
    }

    summaries = index_root ? cJSON_GetObjectItem(index_root, "summaries") : NULL;
    if (cJSON_IsArray(summaries) && cJSON_GetArraySize(summaries) > 0) {
        err = claw_memory_text_buffer_append_cstr(&buffer, "## Summary Labels\n\n");
        if (err != ESP_OK) {
            goto out;
        }
        cJSON_ArrayForEach(summary, summaries) {
            cJSON *ref_count_item = cJSON_GetObjectItem(summary, "ref_count");
            const char *label = cJSON_GetStringValue(cJSON_GetObjectItem(summary, "label"));
            int ref_count = cJSON_IsNumber(ref_count_item) ? ref_count_item->valueint : 0;

            if (!label) {
                continue;
            }
            err = claw_memory_text_buffer_appendf(&buffer,
                                                  "- %s (refs=%d)\n",
                                                  label,
                                                  ref_count);
            if (err != ESP_OK) {
                goto out;
            }
        }
        err = claw_memory_text_buffer_append_cstr(&buffer, "\n");
        if (err != ESP_OK) {
            goto out;
        }
    }

    if (!items || items->count == 0) {
        err = claw_memory_text_buffer_append_cstr(
            &buffer,
            "(empty - Claw will write memories here as it learns)\n");
        goto out;
    }

    sorted.capacity = items->count;
    sorted.count = items->count;
    sorted.items = calloc(items->count, sizeof(*sorted.items));
    if (!sorted.items) {
        err = ESP_ERR_NO_MEM;
        goto out;
    }
    memcpy(sorted.items, items->items, items->count * sizeof(*sorted.items));
    qsort(sorted.items, sorted.count, sizeof(*sorted.items), claw_memory_sort_by_priority_desc);

    err = claw_memory_text_buffer_append_cstr(&buffer, "## Active Memories\n\n");
    if (err != ESP_OK) {
        goto out;
    }
    for (i = 0; i < sorted.count; i++) {
        cJSON *item_json;
        char *labels_json;
        char updated_at_text[24];
        const claw_memory_item_t *item = &sorted.items[i];

        if (item->deleted) {
            continue;
        }
        item_json = claw_memory_item_to_json(item, index_root);
        labels_json = item_json
            ? cJSON_PrintUnformatted(cJSON_GetObjectItem(item_json, "summary_labels"))
            : NULL;
        if (!item_json || !labels_json) {
            free(labels_json);
            cJSON_Delete(item_json);
            err = ESP_ERR_NO_MEM;
            goto out;
        }
        claw_memory_format_timestamp(item->updated_at, updated_at_text, sizeof(updated_at_text));
        err = claw_memory_text_buffer_appendf(&buffer,
                                              "- `%s` %s\n"
                                              "  time=%s access=%u labels=%s\n",
                                              item->id,
                                              item->content,
                                              updated_at_text,
                                              (unsigned)item->access_count,
                                              labels_json);
        free(labels_json);
        cJSON_Delete(item_json);
        if (err != ESP_OK) {
            goto out;
        }
    }

out:
    claw_memory_item_list_free(&sorted);
    if (err == ESP_OK) {
        char *text = claw_memory_text_buffer_take(&buffer);

        if (!text) {
            err = buffer.error != ESP_OK ? buffer.error : ESP_FAIL;
        } else {
            *out_markdown = text;
        }
    }
    claw_memory_text_buffer_free(&buffer);
    return err;
}

static int claw_memory_capacity_score(const claw_memory_item_t *item)
{
    int score = 0;

    if (!item) {
        return -1000000;
    }
    score += (int)item->access_count * 3;
    score += (int)(item->updated_at / 3600U);
    return score;
}

static void claw_memory_trim_to_capacity(claw_memory_item_list_t *items)
{
    while (items && items->count > CLAW_MEMORY_MAX_ACTIVE_ITEMS) {
        size_t i;
        size_t remove_idx = 0;
        int lowest_score = claw_memory_capacity_score(&items->items[0]);

        for (i = 1; i < items->count; i++) {
            int score = claw_memory_capacity_score(&items->items[i]);
            if (score < lowest_score) {
                lowest_score = score;
                remove_idx = i;
            }
        }
        if (remove_idx + 1 < items->count) {
            memmove(&items->items[remove_idx],
                    &items->items[remove_idx + 1],
                    (items->count - remove_idx - 1) * sizeof(*items->items));
        }
        items->count--;
    }
}

static size_t claw_memory_index_last_compact_digest_size(cJSON *index_root)
{
    cJSON *item;

    if (!index_root) {
        return 0;
    }
    item = cJSON_GetObjectItem(index_root, "last_compact_digest_size");
    if (!cJSON_IsNumber(item) || item->valuedouble < 0) {
        return 0;
    }
    return (size_t)item->valuedouble;
}

static esp_err_t claw_memory_set_index_last_compact_digest_size(cJSON *index_root, size_t size)
{
    if (!index_root) {
        return ESP_ERR_INVALID_ARG;
    }
    return claw_memory_index_replace_number(index_root,
                                            "last_compact_digest_size",
                                            (double)size);
}

void claw_memory_mark_records_degraded(esp_err_t err, const char *detail)
{
    s_memory.records_degraded = true;
    s_memory.records_last_error = err;
    if (s_memory.records_failure_count < UINT32_MAX) {
        s_memory.records_failure_count++;
    }
    snprintf(s_memory.records_health_detail,
             sizeof(s_memory.records_health_detail),
             "%s",
             detail ? detail : "records/derived divergence");
    ESP_LOGE(TAG,
             "Long-term memory degraded (%s): %s; writes require reconciliation",
             esp_err_to_name(err),
             s_memory.records_health_detail);
}

void claw_memory_mark_records_healthy(void)
{
    s_memory.records_degraded = false;
    s_memory.records_last_error = ESP_OK;
    s_memory.records_health_detail[0] = '\0';
}

/* Seed the rebuilt index with the old summary label/ID catalog. Ref counts are
 * recomputed from records, while IDs, labels, next_summary_id and the digest
 * watermark are retained so callers see stable IDs after a repair. */
static esp_err_t claw_memory_seed_index_metadata(cJSON *new_index, cJSON *old_index)
{
    cJSON *old_summaries = old_index ? cJSON_GetObjectItem(old_index, "summaries") : NULL;
    cJSON *new_summaries = cJSON_GetObjectItem(new_index, "summaries");
    cJSON *summary;
    int max_id = 0;
    int next_id = 1;
    size_t digest_size;

    if (!cJSON_IsArray(new_summaries)) {
        return ESP_FAIL;
    }

    cJSON_ArrayForEach(summary, old_summaries) {
        cJSON *id_item = cJSON_GetObjectItem(summary, "summary_id");
        const char *label = cJSON_GetStringValue(cJSON_GetObjectItem(summary, "label"));
        cJSON *copy;
        int summary_id;

        if (!cJSON_IsNumber(id_item) || !label || !label[0]) {
            continue;
        }
        summary_id = id_item->valueint;
        if (summary_id <= 0) {
            continue;
        }
        /* Keep the historical catalog deterministic: first label/ID wins. */
        if (claw_memory_find_summary_by_label(new_index, label) ||
            claw_memory_find_summary_by_id(new_index, summary_id)) {
            continue;
        }
        copy = cJSON_CreateObject();
        if (!copy ||
            !cJSON_AddNumberToObject(copy, "summary_id", summary_id) ||
            !cJSON_AddStringToObject(copy, "label", label) ||
            !cJSON_AddNumberToObject(copy, "ref_count", 0)) {
            cJSON_Delete(copy);
            return ESP_ERR_NO_MEM;
        }
        if (!cJSON_AddItemToArray(new_summaries, copy)) {
            cJSON_Delete(copy);
            return ESP_ERR_NO_MEM;
        }
        if (summary_id > max_id) {
            max_id = summary_id;
        }
    }

    if (old_index) {
        cJSON *old_next = cJSON_GetObjectItem(old_index, "next_summary_id");

        if (cJSON_IsNumber(old_next) && old_next->valueint > next_id) {
            next_id = old_next->valueint;
        }
    }
    if (next_id <= max_id) {
        next_id = max_id + 1;
    }
    if (claw_memory_set_next_summary_id(new_index, next_id) != ESP_OK) {
        return ESP_ERR_NO_MEM;
    }

    digest_size = file_size_bytes(s_memory.digest_path);
    {
        size_t offset = claw_memory_index_last_compact_digest_size(old_index);

        if (offset > digest_size) {
            offset = digest_size;
        }
        return claw_memory_set_index_last_compact_digest_size(new_index, offset);
    }
}

static bool claw_memory_labels_contain(char labels[][CLAW_MEMORY_MAX_LABEL_TEXT],
                                       size_t count,
                                       const char *label)
{
    size_t i;

    for (i = 0; i < count; i++) {
        if (strcmp(labels[i], label) == 0) {
            return true;
        }
    }
    return false;
}

static void claw_memory_labels_add(char labels[][CLAW_MEMORY_MAX_LABEL_TEXT],
                                   size_t *count,
                                   const char *label)
{
    if (!count || *count >= CLAW_MEMORY_MAX_SUMMARIES ||
        !label || !label[0] || claw_memory_labels_contain(labels, *count, label)) {
        return;
    }
    safe_copy(labels[*count], CLAW_MEMORY_MAX_LABEL_TEXT, label);
    (*count)++;
}

/* Resolve an item's summary labels against the retained catalog first, then
 * fall back to the item's tag-derived labels when the numeric IDs cannot be
 * mapped (for example after a lost/corrupt old index). */
static void claw_memory_resolve_item_labels(cJSON *index_root,
                                            const claw_memory_item_t *item,
                                            char labels[][CLAW_MEMORY_MAX_LABEL_TEXT],
                                            size_t *label_count)
{
    char derived[CLAW_MEMORY_MAX_SUMMARIES][CLAW_MEMORY_MAX_LABEL_TEXT];
    size_t derived_count = 0;
    size_t i;

    *label_count = 0;
    for (i = 0; i < item->summary_id_count && i < CLAW_MEMORY_MAX_SUMMARIES; i++) {
        cJSON *summary = claw_memory_find_summary_by_id(index_root, item->summary_ids[i]);
        const char *label = summary
            ? cJSON_GetStringValue(cJSON_GetObjectItem(summary, "label"))
            : NULL;

        claw_memory_labels_add(labels, label_count, label);
    }
    if (*label_count > 0) {
        return;
    }
    claw_memory_collect_summary_labels(item, derived, &derived_count);
    for (i = 0; i < derived_count; i++) {
        claw_memory_labels_add(labels, label_count, derived[i]);
    }
}

static esp_err_t claw_memory_rebuild_derived_locked(cJSON *old_index,
                                                    const claw_memory_item_list_t *items,
                                                    const char *revision,
                                                    cJSON **out_index,
                                                    char **out_markdown)
{
    cJSON *new_index = NULL;
    claw_memory_item_list_t active = {0};
    char *markdown = NULL;
    size_t i;
    esp_err_t err;

    if (!items || !revision || !out_index || !out_markdown) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_index = NULL;
    *out_markdown = NULL;

    for (i = 0; i < items->count; i++) {
        if (items->items[i].deleted) {
            continue;
        }
        err = claw_memory_item_list_push(&active, &items->items[i]);
        if (err != ESP_OK) {
            goto out;
        }
    }

    new_index = claw_memory_new_index_root();
    if (!new_index) {
        err = ESP_ERR_NO_MEM;
        goto out;
    }
    err = claw_memory_seed_index_metadata(new_index, old_index);
    if (err != ESP_OK) {
        goto out;
    }

    for (i = 0; i < active.count; i++) {
        claw_memory_item_t *item = &active.items[i];
        char labels[CLAW_MEMORY_MAX_SUMMARIES][CLAW_MEMORY_MAX_LABEL_TEXT];
        size_t label_count = 0;
        size_t j;

        claw_memory_resolve_item_labels(new_index, item, labels, &label_count);
        item->summary_id_count = 0;
        for (j = 0; j < label_count && j < CLAW_MEMORY_MAX_SUMMARIES; j++) {
            int summary_id = 0;

            err = claw_memory_ensure_summary_label(new_index, labels[j], 0, &summary_id);
            if (err != ESP_OK) {
                goto out;
            }
            item->summary_ids[item->summary_id_count++] = (uint16_t)summary_id;
        }
        err = claw_memory_adjust_summary_stats(new_index, item, 1);
        if (err != ESP_OK) {
            goto out;
        }
    }

    err = claw_memory_rebuild_keyword_index(new_index, &active);
    if (err != ESP_OK) {
        goto out;
    }
    err = claw_memory_index_set_records_revision(new_index, revision);
    if (err != ESP_OK) {
        goto out;
    }
    err = claw_memory_export_markdown_internal(&markdown, &active, new_index);
    if (err != ESP_OK) {
        goto out;
    }
    if (!markdown || !markdown[0]) {
        err = ESP_ERR_INVALID_STATE;
        goto out;
    }

    *out_index = new_index;
    *out_markdown = markdown;
    new_index = NULL;
    markdown = NULL;
    err = ESP_OK;

out:
    free(markdown);
    cJSON_Delete(new_index);
    claw_memory_item_list_free(&active);
    return err;
}

static esp_err_t claw_memory_reconcile_snapshot_locked(const char *bytes,
                                                       size_t size,
                                                       const char *revision,
                                                       const char *reason)
{
    claw_memory_item_list_t items = {0};
    cJSON *old_index = NULL;
    cJSON *new_index = NULL;
    char *markdown = NULL;
    esp_err_t err;

    err = claw_memory_load_index(&old_index);
    if (err != ESP_OK) {
        /* A corrupt old index must not block rebuilding the derived pair; the
         * append log remains the source of truth and loses no records. */
        ESP_LOGW(TAG,
                 "Rebuilding derived memory without old index metadata (%s): %s",
                 esp_err_to_name(err),
                 reason ? reason : "records changed");
        cJSON_Delete(old_index);
        old_index = NULL;
    }

    err = claw_memory_parse_items_buffer(bytes, size, &items);
    if (err != ESP_OK) {
        claw_memory_item_list_free(&items);
        cJSON_Delete(old_index);
        claw_memory_mark_records_degraded(err, "append log is unreadable/corrupt");
        return err;
    }

    err = claw_memory_rebuild_derived_locked(old_index, &items, revision,
                                             &new_index, &markdown);
    if (err == ESP_OK) {
        err = claw_memory_publish_index_markdown(new_index, markdown);
    }
    if (err == ESP_OK) {
        claw_memory_mark_records_healthy();
        ESP_LOGW(TAG,
                 "Reconciled derived memory from records (%s): revision=%s items=%u",
                 reason ? reason : "unspecified",
                 revision,
                 (unsigned)items.count);
    } else {
        claw_memory_mark_records_degraded(err, "derived rebuild/publication failed");
    }

    free(markdown);
    cJSON_Delete(new_index);
    cJSON_Delete(old_index);
    claw_memory_item_list_free(&items);
    return err;
}

esp_err_t claw_memory_ensure_records_consistent(const char *reason,
                                                bool force_rebuild,
                                                bool *out_reconciled)
{
    char *bytes = NULL;
    size_t size = 0;
    char revision[CLAW_MEMORY_RECORDS_REVISION_TEXT_MAX];
    cJSON *index_root = NULL;
    bool matches = false;
    esp_err_t err;

    if (out_reconciled) {
        *out_reconciled = false;
    }

    /* Resolve any interrupted pair publication before comparing. A retained
     * transaction is an explicit error: publishing or exposing a mixed pair
     * would be worse than failing writes until an operator recovers it. */
    err = claw_memory_recover_pair_publication();
    if (err != ESP_OK) {
        claw_memory_mark_records_degraded(err, "pair transaction requires recovery");
        return err;
    }

    err = claw_memory_read_records_snapshot(&bytes, &size);
    if (err == ESP_ERR_NOT_FOUND) {
        bytes = NULL;
        size = 0;
        err = ESP_OK;
    }
    if (err != ESP_OK) {
        claw_memory_mark_records_degraded(err, "append log cannot be read");
        return err;
    }
    claw_memory_records_revision(bytes, size, revision, sizeof(revision));

    err = claw_memory_load_index(&index_root);
    if (err == ESP_OK) {
        const char *published = claw_memory_index_records_revision(index_root);

        matches = published && strcmp(published, revision) == 0;
    }
    cJSON_Delete(index_root);
    index_root = NULL;

    if (!force_rebuild && matches) {
        /* A previous transient read/parse failure is resolved once the exact
         * revision is proven again. */
        claw_memory_mark_records_healthy();
        free(bytes);
        return ESP_OK;
    }

    err = claw_memory_reconcile_snapshot_locked(bytes, size, revision,
                                                reason ? reason : "records/index mismatch");
    free(bytes);
    if (err == ESP_OK && out_reconciled) {
        *out_reconciled = true;
    }
    return err;
}

static esp_err_t claw_memory_apply_digest_recall_deltas(claw_memory_item_list_t *items,
                                                        cJSON *index_root,
                                                        size_t digest_size)
{
    FILE *file = NULL;
    char line[256];
    size_t start_offset;
    size_t i;

    if (!items || !index_root) {
        return ESP_ERR_INVALID_ARG;
    }

    start_offset = claw_memory_index_last_compact_digest_size(index_root);
    if (start_offset >= digest_size) {
        return claw_memory_set_index_last_compact_digest_size(index_root, digest_size);
    }

    file = fopen(s_memory.digest_path, "r");
    if (!file) {
        return claw_memory_set_index_last_compact_digest_size(index_root, digest_size);
    }
    if (fseek(file, (long)start_offset, SEEK_SET) != 0) {
        fclose(file);
        return claw_memory_set_index_last_compact_digest_size(index_root, digest_size);
    }

    while (fgets(line, sizeof(line), file)) {
        char *fields[5] = {0};
        char *saveptr = NULL;
        char *token = strtok_r(line, "\t\r\n", &saveptr);
        int field_count = 0;

        while (token && field_count < 5) {
            fields[field_count++] = token;
            token = strtok_r(NULL, "\t\r\n", &saveptr);
        }
        if (field_count < 4) {
            continue;
        }
        if (strcmp(fields[1], "recall") != 0 || strcmp(fields[3], "access_count+1") != 0) {
            continue;
        }

        for (i = 0; i < items->count; i++) {
            claw_memory_item_t *item = &items->items[i];

            if (strcmp(item->id, fields[2]) != 0) {
                continue;
            }
            if (item->access_count < UINT16_MAX) {
                item->access_count++;
            }
            if (fields[0] && fields[0][0]) {
                unsigned long ts = strtoul(fields[0], NULL, 10);

                if (ts > item->updated_at) {
                    item->updated_at = (uint32_t)ts;
                }
            }
            break;
        }
    }

    fclose(file);
    return claw_memory_set_index_last_compact_digest_size(index_root, digest_size);
}

esp_err_t claw_memory_compact_internal(bool append_digest)
{
    claw_memory_item_list_t items = {0};
    claw_memory_item_list_t compacted = {0};
    cJSON *old_index = NULL;
    cJSON *new_index = NULL;
    claw_memory_text_buffer_t records = {0};
    claw_memory_item_t *scratch_item = NULL;
    char *records_text = NULL;
    char *markdown = NULL;
    char records_revision[CLAW_MEMORY_RECORDS_REVISION_TEXT_MAX];
    size_t digest_size = 0;
    size_t serialized_count = 0;
    size_t i;
    esp_err_t err = ESP_FAIL;

    /* Resolve an interrupted pair first: a retry after a publication failure
     * must not be blocked forever by a retained transaction directory. */
    err = claw_memory_recover_pair_publication();
    if (err != ESP_OK) {
        claw_memory_mark_records_degraded(err, "pair recovery before compaction failed");
        return err;
    }

    scratch_item = calloc(1, sizeof(*scratch_item));
    if (!scratch_item) {
        return ESP_ERR_NO_MEM;
    }

    err = claw_memory_load_current_items(&items);
    if (err != ESP_OK) {
        /* The append log is the source of truth: an unreadable/corrupt log is
         * an explicit degraded state, not a silent reset. */
        claw_memory_mark_records_degraded(err, "append log is unreadable/corrupt");
        goto out;
    }
    err = claw_memory_load_index(&old_index);
    if (err != ESP_OK) {
        /* Labels/IDs can be restored from record tags; do not block the
         * records rewrite on a damaged derived index. */
        ESP_LOGW(TAG,
                 "Compaction rebuilding without old index metadata: %s",
                 esp_err_to_name(err));
        cJSON_Delete(old_index);
        old_index = NULL;
        err = ESP_OK;
    }
    digest_size = file_size_bytes(s_memory.digest_path);
    err = claw_memory_apply_digest_recall_deltas(&items, old_index, digest_size);
    if (err != ESP_OK) {
        goto out;
    }

    for (i = 0; i < items.count; i++) {
        const claw_memory_item_t *src_item = &items.items[i];
        char dedup_key[80];
        int existing;

        if (src_item->deleted) {
            continue;
        }

        *scratch_item = *src_item;
        claw_memory_build_item_key(scratch_item, dedup_key, sizeof(dedup_key));
        if (!dedup_key[0]) {
            normalize_text_for_key(scratch_item->content, dedup_key, sizeof(dedup_key));
        }
        existing = -1;
        if (dedup_key[0]) {
            size_t j;
            for (j = 0; j < compacted.count; j++) {
                char other_key[80];

                claw_memory_build_item_key(&compacted.items[j], other_key, sizeof(other_key));
                if (!other_key[0]) {
                    normalize_text_for_key(compacted.items[j].content, other_key, sizeof(other_key));
                }
                if (strcmp(other_key, dedup_key) == 0) {
                    existing = (int)j;
                    break;
                }
            }
        }

        if (existing >= 0) {
            claw_memory_item_t *dst = &compacted.items[existing];

            if (scratch_item->access_count > dst->access_count) {
                dst->access_count = scratch_item->access_count;
            }
            if (scratch_item->updated_at > dst->updated_at) {
                dst->updated_at = scratch_item->updated_at;
                safe_copy(dst->content, sizeof(dst->content), scratch_item->content);
                safe_copy(dst->tags, sizeof(dst->tags), scratch_item->tags);
                safe_copy(dst->source, sizeof(dst->source), scratch_item->source);
            }
            if (scratch_item->created_at &&
                (!dst->created_at || scratch_item->created_at < dst->created_at)) {
                dst->created_at = scratch_item->created_at;
            }
        } else {
            err = claw_memory_item_list_push(&compacted, scratch_item);
            if (err != ESP_OK) {
                goto out;
            }
        }
    }

    claw_memory_trim_to_capacity(&compacted);
    new_index = claw_memory_new_index_root();
    if (!new_index) {
        err = ESP_ERR_NO_MEM;
        goto out;
    }

    for (i = 0; i < compacted.count; i++) {
        claw_memory_item_t *item = &compacted.items[i];
        char labels[CLAW_MEMORY_MAX_SUMMARIES][CLAW_MEMORY_MAX_LABEL_TEXT];
        size_t label_count = 0;
        size_t j;

        item->summary_id_count = 0;
        claw_memory_collect_summary_labels(item, labels, &label_count);
        for (j = 0; j < label_count && j < CLAW_MEMORY_MAX_SUMMARIES; j++) {
            int old_id = 0;
            int new_id = 0;

            if (old_index) {
                cJSON *old_summary = claw_memory_find_summary_by_label(old_index, labels[j]);
                cJSON *old_id_item = old_summary
                    ? cJSON_GetObjectItem(old_summary, "summary_id")
                    : NULL;

                if (cJSON_IsNumber(old_id_item) && old_id_item->valueint > 0) {
                    old_id = old_id_item->valueint;
                }
            }
            err = claw_memory_ensure_summary_label(new_index, labels[j], old_id, &new_id);
            if (err != ESP_OK) {
                goto out;
            }
            item->summary_ids[item->summary_id_count++] = (uint16_t)new_id;
        }
        err = claw_memory_adjust_summary_stats(new_index, item, 1);
        if (err != ESP_OK) {
            goto out;
        }
    }
    err = claw_memory_rebuild_keyword_index(new_index, &compacted);
    if (err != ESP_OK) {
        goto out;
    }
    err = claw_memory_set_index_last_compact_digest_size(new_index, digest_size);
    if (err != ESP_OK) {
        goto out;
    }

    /* Serialize each retained item exactly once. Any cJSON/print/append failure
     * aborts before a live file is touched. */
    claw_memory_text_buffer_init(&records, CLAW_MEMORY_RECORDS_TEXT_MAX);
    for (i = 0; i < compacted.count; i++) {
        cJSON *json = claw_memory_item_to_json(&compacted.items[i], NULL);
        char *text;

        if (!json) {
            err = ESP_ERR_NO_MEM;
            goto out;
        }
        text = cJSON_PrintUnformatted(json);
        cJSON_Delete(json);
        if (!text) {
            err = ESP_ERR_NO_MEM;
            goto out;
        }
        err = claw_memory_text_buffer_append_cstr(&records, text);
        free(text);
        if (err != ESP_OK) {
            goto out;
        }
        err = claw_memory_text_buffer_append_cstr(&records, "\n");
        if (err != ESP_OK) {
            goto out;
        }
        serialized_count++;
    }
    if (serialized_count != compacted.count ||
        (compacted.count > 0 && records.length == 0)) {
        ESP_LOGE(TAG,
                 "Compaction serialized %u of %u records",
                 (unsigned)serialized_count,
                 (unsigned)compacted.count);
        err = ESP_ERR_INVALID_STATE;
        goto out;
    }
    records_text = claw_memory_text_buffer_take(&records);
    if (!records_text) {
        err = records.error != ESP_OK ? records.error : ESP_FAIL;
        goto out;
    }

    /* The published revision is computed from the exact bytes handed to the
     * atomic records rewrite below, never from a later re-serialization. */
    claw_memory_records_revision(records_text, strlen(records_text),
                                 records_revision, sizeof(records_revision));
    err = claw_memory_index_set_records_revision(new_index, records_revision);
    if (err != ESP_OK) {
        goto out;
    }

    err = claw_memory_export_markdown_internal(&markdown, &compacted, new_index);
    if (err != ESP_OK) {
        goto out;
    }
    if (!markdown || !markdown[0]) {
        err = ESP_ERR_INVALID_STATE;
        goto out;
    }

    /* Publication order is explicit: the derived pair (index + MEMORY.md) is
     * replaced first, then the append log. All documents are fully built above,
     * so any build/validation error leaves every live file untouched. If the
     * final log rewrite fails the prior (superset) append log is retained while
     * the published index carries the new revision; the next boot/operation
     * detects the mismatch and reconciles from those retained records. */
    err = claw_memory_publish_index_markdown(new_index, markdown);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Memory pair publication failed: %s", esp_err_to_name(err));
        goto out;
    }
    err = write_file_text(s_memory.records_path, records_text);
    if (err != ESP_OK) {
        ESP_LOGE(TAG,
                 "Index/MEMORY.md published but records rewrite failed (%s); "
                 "prior records retained",
                 esp_err_to_name(err));
        claw_memory_mark_records_degraded(err,
                                          "compaction pair published before records rewrite");
        goto out;
    }
    if (file_size_bytes(s_memory.records_path) != strlen(records_text)) {
        ESP_LOGE(TAG, "Records size verification failed: %s", s_memory.records_path);
        err = ESP_FAIL;
        claw_memory_mark_records_degraded(err, "compaction records size verification failed");
        goto out;
    }

    if (append_digest) {
        claw_memory_append_digest_line("compact", NULL, "rebuild=index+markdown");
    }
    s_memory.write_changes_since_compact = 0;
    claw_memory_mark_records_healthy();

out:
    free(records_text);
    free(markdown);
    free(scratch_item);
    cJSON_Delete(old_index);
    cJSON_Delete(new_index);
    claw_memory_item_list_free(&items);
    claw_memory_item_list_free(&compacted);
    claw_memory_text_buffer_free(&records);
    return err;
}

esp_err_t claw_memory_maybe_compact(void)
{
    if (s_memory.write_changes_since_compact >= CLAW_MEMORY_COMPACT_CHANGE_THRESHOLD ||
        file_size_bytes(s_memory.records_path) >= CLAW_MEMORY_COMPACT_SIZE_THRESHOLD) {
        return claw_memory_compact_internal(true);
    }
    return ESP_OK;
}
