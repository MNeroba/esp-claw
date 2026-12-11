/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_memory_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"

#define CLAW_MEMORY_RELEVANT_MAX_ITEMS 8
#define CLAW_MEMORY_RELEVANT_LINE_OVERHEAD (sizeof("- \n") - 1)
/* Each fact contains at most sizeof(content) - 1 bytes, followed by a newline. */
#define CLAW_MEMORY_RELEVANT_OUTPUT_SIZE \
    (CLAW_MEMORY_RELEVANT_MAX_ITEMS * \
     (sizeof(((claw_memory_item_t *)0)->content) - 1 + CLAW_MEMORY_RELEVANT_LINE_OVERHEAD) + 1)

static const char *TAG = "claw_memory";

claw_memory_state_t s_memory = {0};

/* Serialized writers call this under the recursive write lock (boot calls it
 * single-threaded). It repairs a stale derived pair before any mutation and is
 * what makes a duplicate-store early return safe: the operation either starts
 * from a reconciled index/MEMORY.md pair or fails explicitly. */
static esp_err_t claw_memory_prepare_write_locked(void)
{
    return claw_memory_ensure_records_consistent("write", false, NULL);
}

/* Append a formatted chunk into buf[off..buf_size) and return the number of
 * bytes ACTUALLY written (never the snprintf "would-have-written" value), so
 * a running offset can never advance past the buffer. */
static size_t claw_memory_append(char *buf, size_t buf_size, size_t off,
                                 const char *fmt, ...)
{
    va_list ap;
    int n;

    if (!buf || off >= buf_size) {
        return 0;
    }
    va_start(ap, fmt);
    n = vsnprintf(buf + off, buf_size - off, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return 0;
    }
    if ((size_t)n >= buf_size - off) {
        return buf_size - off - 1; /* truncated: filled to the last byte */
    }
    return (size_t)n;
}

static void claw_memory_fill_defaults(claw_memory_item_t *item)
{
    if (!item) {
        return;
    }
    if (!item->source[0]) {
        safe_copy(item->source, sizeof(item->source), "manual");
    }
}

static esp_err_t claw_memory_store_prepared_item_internal(claw_memory_item_t *item,
                                                          const char *digest_action,
                                                          const char *digest_extra,
                                                          const char *ignore_existing_id,
                                                          bool *out_changed)
{
    claw_memory_item_list_t items = {0};
    cJSON *index_root = NULL;
    char labels[CLAW_MEMORY_MAX_SUMMARIES][CLAW_MEMORY_MAX_LABEL_TEXT];
    char item_key[48];
    size_t label_count = 0;
    size_t i;
    esp_err_t err;

    if (!item || !item->content[0]) {
        return ESP_ERR_INVALID_ARG;
    }

    if (out_changed) {
        *out_changed = false;
    }

    trim_whitespace(item->content);
    trim_whitespace(item->tags);
    trim_whitespace(item->keywords);
    claw_memory_normalize_item_metadata(item);
    if (!item->content[0]) {
        return ESP_ERR_INVALID_ARG;
    }

    claw_memory_fill_defaults(item);

    if (!item->id[0]) {
        claw_memory_make_id(item->id, sizeof(item->id));
    }

    if (!item->created_at) {
        item->created_at = claw_memory_now_sec();
    }
    item->updated_at = claw_memory_now_sec();
    claw_memory_build_item_key(item, item_key, sizeof(item_key));

    err = claw_memory_load_current_items(&items);
    if (err != ESP_OK) {
        return err;
    }
    for (i = 0; i < items.count; i++) {
        if (ignore_existing_id && ignore_existing_id[0] &&
            strcmp(items.items[i].id, ignore_existing_id) == 0) {
            continue;
        }
        if (!items.items[i].deleted) {
            char existing_key[48];

            claw_memory_build_item_key(&items.items[i], existing_key, sizeof(existing_key));
            if (existing_key[0] && strcmp(existing_key, item_key) == 0) {
                safe_copy(item->id, sizeof(item->id), items.items[i].id);
                *item = items.items[i];
                claw_memory_item_list_free(&items);
                return ESP_OK;
            }
        }
        if (claw_memory_items_semantically_match(&items.items[i], item)) {
            safe_copy(item->id, sizeof(item->id), items.items[i].id);
            *item = items.items[i];
            claw_memory_item_list_free(&items);
            return ESP_OK;
        }
    }

    err = claw_memory_load_index(&index_root);
    if (err != ESP_OK) {
        claw_memory_item_list_free(&items);
        return err;
    }

    claw_memory_collect_summary_labels(item, labels, &label_count);
    item->summary_id_count = 0;
    for (i = 0; i < label_count && i < CLAW_MEMORY_MAX_SUMMARIES; i++) {
        int summary_id = 0;

        err = claw_memory_ensure_summary_label(index_root, labels[i], 0, &summary_id);
        if (err != ESP_OK) {
            cJSON_Delete(index_root);
            claw_memory_item_list_free(&items);
            return err;
        }
        item->summary_ids[item->summary_id_count++] = (uint16_t)summary_id;
    }

    err = claw_memory_append_record(item);
    if (err == ESP_OK) {
        char records_revision[CLAW_MEMORY_RECORDS_REVISION_TEXT_MAX];
        char *markdown = NULL;

        /* Publish the revision of the bytes actually retained by the append. */
        err = claw_memory_read_records_revision(records_revision,
                                                sizeof(records_revision));
        if (err == ESP_OK) {
            err = claw_memory_index_set_records_revision(index_root, records_revision);
        }
        if (err == ESP_OK) {
            err = claw_memory_adjust_summary_stats(index_root, item, 1);
        }
        if (err == ESP_OK) {
            err = claw_memory_item_list_push(&items, item);
        }
        if (err == ESP_OK) {
            err = claw_memory_rebuild_keyword_index(index_root, &items);
        }
        if (err == ESP_OK) {
            err = claw_memory_export_markdown_internal(&markdown, &items, index_root);
        }
        if (err == ESP_OK) {
            err = claw_memory_publish_index_markdown(index_root, markdown);
        }
        free(markdown);
        if (err != ESP_OK) {
            /* The record is durable but the derived pair is not. Failure is
             * explicit; the next write/boot reconciles before trusting the
             * index or MEMORY.md again. */
            claw_memory_mark_records_degraded(err,
                                              "store append published, derived pair failed");
        }
    }
    if (err == ESP_OK) {
        claw_memory_append_digest_line(digest_action, item, digest_extra);
        s_memory.write_changes_since_compact++;
        claw_memory_mark_records_healthy();
        if (out_changed) {
            *out_changed = true;
        }
    }

    cJSON_Delete(index_root);
    claw_memory_item_list_free(&items);
    if (err == ESP_OK) {
        err = claw_memory_maybe_compact();
    }
    return err;
}

static esp_err_t claw_memory_store_prepared_item(claw_memory_item_t *item,
                                                 const char *digest_action,
                                                 const char *digest_extra,
                                                 bool *out_changed)
{
    return claw_memory_store_prepared_item_internal(item,
                                                    digest_action,
                                                    digest_extra,
                                                    NULL,
                                                    out_changed);
}

static void claw_memory_apply_update_patch(claw_memory_item_t *dst,
                                           const claw_memory_item_t *patch)
{
    if (!dst || !patch) {
        return;
    }

    if (patch->source[0]) {
        safe_copy(dst->source, sizeof(dst->source), patch->source);
    }
    if (patch->content[0]) {
        safe_copy(dst->content, sizeof(dst->content), patch->content);
    }
    if (patch->tags[0]) {
        safe_copy(dst->tags, sizeof(dst->tags), patch->tags);
    }
    if (patch->keywords[0]) {
        safe_copy(dst->keywords, sizeof(dst->keywords), patch->keywords);
    }
}

static esp_err_t claw_memory_prepare_updated_replacement(const claw_memory_item_t *existing,
                                                         const claw_memory_item_t *patch,
                                                         claw_memory_item_t *replacement)
{
    if (!existing || !patch || !replacement) {
        return ESP_ERR_INVALID_ARG;
    }

    *replacement = *existing;
    memset(replacement->id, 0, sizeof(replacement->id));
    memset(replacement->summary_ids, 0, sizeof(replacement->summary_ids));
    replacement->summary_id_count = 0;
    replacement->deleted = 0;
    replacement->access_count = 0;
    replacement->created_at = 0;
    replacement->updated_at = 0;

    claw_memory_apply_update_patch(replacement, patch);
    trim_whitespace(replacement->content);
    trim_whitespace(replacement->tags);
    trim_whitespace(replacement->keywords);
    claw_memory_normalize_item_metadata(replacement);
    claw_memory_fill_defaults(replacement);
    if (!replacement->content[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

static bool claw_memory_item_matches_summary_ids(const claw_memory_item_t *item,
                                                 const int *summary_ids,
                                                 size_t summary_id_count)
{
    size_t i;
    size_t j;

    if (!item || summary_id_count == 0) {
        return true;
    }
    for (i = 0; i < summary_id_count; i++) {
        for (j = 0; j < item->summary_id_count && j < CLAW_MEMORY_MAX_SUMMARIES; j++) {
            if ((int)item->summary_ids[j] == summary_ids[i]) {
                return true;
            }
        }
    }
    return false;
}

static esp_err_t claw_memory_render_item_list_json(const claw_memory_item_list_t *items,
                                                   cJSON *index_root,
                                                   char **out_json)
{
    cJSON *array = NULL;
    char *text = NULL;
    size_t i;

    if (!out_json) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_json = NULL;

    array = cJSON_CreateArray();
    if (!array) {
        return ESP_ERR_NO_MEM;
    }

    for (i = 0; items && i < items->count; i++) {
        cJSON *json = claw_memory_item_to_json(&items->items[i], index_root);
        if (json) {
            cJSON_AddItemToArray(array, json);
        }
    }

    text = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    if (!text) {
        return ESP_ERR_NO_MEM;
    }
    *out_json = text;
    return ESP_OK;
}

static void claw_memory_append_recall_state_updates(const claw_memory_item_list_t *items)
{
    size_t i;

    for (i = 0; items && i < items->count; i++) {
        claw_memory_append_digest_line("recall", &items->items[i], "access_count+1");
    }
}

esp_err_t claw_memory_init(const claw_memory_config_t *config)
{
    static const char *const default_markdown =
        "# Long-term Memory\n\n"
        "(empty - ESP-Claw will write memories here as it learns)\n";
    static const char *const default_index =
        "{\"version\":3,\"next_summary_id\":1,\"last_compact_digest_size\":0,\"summaries\":[],\"keyword_index\":{}}\n";

    if (!config || !config->session_root_dir || !config->memory_root_dir ||
        !config->memory_root_dir[0]) {
        return ESP_ERR_INVALID_ARG;
    }

    SemaphoreHandle_t history_lock = s_memory.history_lock;
    SemaphoreHandle_t write_lock = s_memory.write_lock;
    memset(&s_memory, 0, sizeof(s_memory));
    s_memory.history_lock = history_lock ? history_lock : xSemaphoreCreateRecursiveMutex();
    s_memory.write_lock = write_lock ? write_lock : xSemaphoreCreateRecursiveMutex();
    if (!s_memory.history_lock || !s_memory.write_lock) return ESP_ERR_NO_MEM;
    safe_copy(s_memory.session_root_dir, sizeof(s_memory.session_root_dir), config->session_root_dir);
    safe_copy(s_memory.memory_root_dir,
              sizeof(s_memory.memory_root_dir),
              config->memory_root_dir);
    s_memory.max_message_chars = config->max_message_chars ?
        config->max_message_chars : CLAW_MEMORY_DEFAULT_MAX_MESSAGE_CHARS;
    s_memory.max_tool_iterations = config->max_tool_iterations ?
        config->max_tool_iterations : CLAW_MEMORY_DEFAULT_MAX_TOOL_ITERATIONS;
    s_memory.backend_format = claw_memory_backend_format_from_type(config->llm.backend_type);
    s_memory.next_memory_seq = claw_memory_now_sec() % 10000U;
    s_memory.recent_messages = config->recent_messages ? config->recent_messages : 12;
    if (s_memory.recent_messages > 48) s_memory.recent_messages = 48;
    s_memory.context_target_tokens = config->context_target_tokens <= 131072U ?
                                     config->context_target_tokens : 16384U;
    s_memory.summary_budget = config->summary_budget >= 128 && config->summary_budget <= 1024 ?
                              config->summary_budget : 512U;
    s_memory.auto_compaction = config->auto_compaction;

    if (claw_memory_join_path(s_memory.markdown_path,
                              sizeof(s_memory.markdown_path),
                              s_memory.memory_root_dir,
                              CLAW_MEMORY_MARKDOWN_FILE) != ESP_OK ||
        claw_memory_join_path(s_memory.records_path,
                              sizeof(s_memory.records_path),
                              s_memory.memory_root_dir,
                              CLAW_MEMORY_RECORDS_FILE) != ESP_OK ||
        claw_memory_join_path(s_memory.index_path,
                              sizeof(s_memory.index_path),
                              s_memory.memory_root_dir,
                              CLAW_MEMORY_INDEX_FILE) != ESP_OK ||
        claw_memory_join_path(s_memory.digest_path,
                              sizeof(s_memory.digest_path),
                              s_memory.memory_root_dir,
                              CLAW_MEMORY_DIGEST_FILE) != ESP_OK) {
        return ESP_ERR_INVALID_SIZE;
    }

    if (ensure_dir_recursive(s_memory.session_root_dir) != ESP_OK ||
        ensure_dir_recursive(s_memory.memory_root_dir) != ESP_OK) {
        return ESP_FAIL;
    }

    /* Resolve an interrupted index/MEMORY.md pair before either file is read
     * or defaulted.  A retained (ambiguous) transaction fails initialization
     * instead of exposing a possibly mixed pair. */
    {
        esp_err_t recover_err = claw_memory_recover_pair_publication();

        if (recover_err != ESP_OK) {
            return recover_err;
        }
    }

    if (claw_memory_profile_init_defaults() != ESP_OK) {
        return ESP_FAIL;
    }

    if (ensure_file_with_default(s_memory.records_path, "") != ESP_OK ||
        ensure_file_with_default(s_memory.index_path, default_index) != ESP_OK ||
        ensure_file_with_default(s_memory.digest_path, "") != ESP_OK ||
        ensure_file_with_default(s_memory.markdown_path, default_markdown) != ESP_OK) {
        return ESP_FAIL;
    }

    s_memory.initialized = 1;

    /* The append log (memory_records.jsonl) is the source of truth; the
     * index/MEMORY.md pair is derived. Reconcile after pair recovery and file
     * ensure so a crash after an append or after a compaction pair publication
     * cannot expose stale derived files. A failed rebuild does not abort boot:
     * it is reported through claw_memory_get_health(), makes reads/writes fail
     * explicitly, and is retried on the next boot or write. */
    {
        bool reconciled = false;
        esp_err_t reconcile_err =
            claw_memory_ensure_records_consistent("boot", false, &reconciled);

        if (reconcile_err != ESP_OK) {
            ESP_LOGE(TAG,
                     "Long-term memory boot reconciliation failed (%s); "
                     "running degraded until a later repair succeeds",
                     esp_err_to_name(reconcile_err));
        } else if (reconciled) {
            ESP_LOGW(TAG, "Long-term memory derived files rebuilt from records at boot");
        }
    }

    {
        esp_err_t async_err = claw_memory_async_extract_init(config);

        if (async_err != ESP_OK) {
            return async_err;
        }
    }
    ESP_LOGI(TAG, "Initialized memory root=%s", s_memory.memory_root_dir);
    return ESP_OK;
}

uint32_t claw_memory_items_generation(void)
{
    return s_memory.items_generation;
}

esp_err_t claw_memory_get_health(claw_memory_health_t *out)
{
    bool locked = false;

    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    /* Status is read from the HTTP task while a writer may be updating the
     * detail string. The write lock is recursive, so this also works if a
     * future caller already holds it. Before init the lock is NULL. */
    if (s_memory.write_lock) {
        locked = xSemaphoreTakeRecursive(s_memory.write_lock, portMAX_DELAY) == 1;
    }
    out->failure_count = s_memory.records_failure_count;
    if (!s_memory.initialized) {
        out->state = CLAW_MEMORY_HEALTH_DEGRADED;
        out->last_error = ESP_ERR_INVALID_STATE;
        snprintf(out->detail, sizeof(out->detail), "%s", "not initialized");
    } else if (s_memory.records_degraded) {
        out->state = CLAW_MEMORY_HEALTH_DEGRADED;
        out->last_error = s_memory.records_last_error;
        snprintf(out->detail, sizeof(out->detail), "%s",
                 s_memory.records_health_detail[0]
                     ? s_memory.records_health_detail
                     : "records/derived divergence");
    } else {
        out->state = CLAW_MEMORY_HEALTH_OK;
        out->last_error = ESP_OK;
    }
    if (locked) {
        xSemaphoreGiveRecursive(s_memory.write_lock);
    }
    return ESP_OK;
}

uint32_t claw_memory_write_revision(void)
{
    return __atomic_load_n(&s_memory.write_revision, __ATOMIC_RELAXED);
}

void claw_memory_write_revision_bump(void)
{
    __atomic_add_fetch(&s_memory.write_revision, 1, __ATOMIC_RELAXED);
}

uint32_t claw_memory_write_guard_begin(void)
{
    if (s_memory.write_lock) xSemaphoreTakeRecursive(s_memory.write_lock, portMAX_DELAY);
    return claw_memory_write_revision();
}

void claw_memory_write_guard_end(void)
{
    if (s_memory.write_lock) xSemaphoreGiveRecursive(s_memory.write_lock);
}

bool claw_memory_has_pinned_hint(void)
{
    return s_memory.pinned_hint;
}

void claw_memory_set_pinned_hint(bool present)
{
    s_memory.pinned_hint = present;
}

static esp_err_t claw_memory_store_unlocked(const claw_memory_item_t *item)
{
    claw_memory_item_t *prepared = NULL;
    esp_err_t err;

    if (!s_memory.initialized || !item) {
        return ESP_ERR_INVALID_STATE;
    }
    prepared = calloc(1, sizeof(*prepared));
    if (!prepared) {
        return ESP_ERR_NO_MEM;
    }
    *prepared = *item;
    err = claw_memory_store_prepared_item(prepared, "store", NULL, NULL);
    if (err == ESP_OK) {
        s_memory.items_generation++;
        if (strstr(prepared->tags, "pinned")) {
            s_memory.pinned_hint = true;
        }
    }
    free(prepared);
    return err;
}

static esp_err_t claw_memory_store_with_result_unlocked(claw_memory_item_t *item, bool *out_changed)
{
    if (!s_memory.initialized || !item) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = claw_memory_store_prepared_item(item, "store", NULL, out_changed);

    if (err == ESP_OK) {
        s_memory.items_generation++;
        if (strstr(item->tags, "pinned")) {
            s_memory.pinned_hint = true;
        }
    }
    return err;
}

static esp_err_t claw_memory_recall_unlocked(const claw_memory_query_t *query, char **out_json)
{
    claw_memory_item_list_t items = {0};
    claw_memory_item_list_t matches = {0};
    cJSON *index_root = NULL;
    int summary_ids[CLAW_MEMORY_MAX_SUMMARIES] = {0};
    size_t resolved_summary_count = 0;
    size_t limit;
    size_t i;
    esp_err_t err;

    if (!query || !out_json) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_memory.initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    err = claw_memory_load_index(&index_root);
    if (err != ESP_OK) {
        return err;
    }
    for (i = 0; i < query->summary_label_count && i < CLAW_MEMORY_MAX_SUMMARIES; i++) {
        cJSON *summary = claw_memory_find_summary_by_label(index_root, query->summary_labels[i]);
        if (summary) {
            summary_ids[resolved_summary_count++] =
                cJSON_GetObjectItem(summary, "summary_id")->valueint;
        }
    }
    if (query->summary_label_count > 0 && resolved_summary_count == 0) {
        err = claw_memory_render_item_list_json(NULL, index_root, out_json);
        cJSON_Delete(index_root);
        return err;
    }

    err = claw_memory_load_current_items(&items);
    if (err != ESP_OK) {
        cJSON_Delete(index_root);
        return err;
    }

    limit = query->limit ? query->limit : CLAW_MEMORY_RECALL_DEFAULT_LIMIT;
    for (i = 0; i < items.count; i++) {
        claw_memory_item_t item = items.items[i];

        if (item.deleted) {
            continue;
        }
        if (!claw_memory_item_matches_summary_ids(&item, summary_ids, resolved_summary_count)) {
            continue;
        }
        if (claw_memory_item_list_push(&matches, &item) != ESP_OK) {
            cJSON_Delete(index_root);
            claw_memory_item_list_free(&items);
            claw_memory_item_list_free(&matches);
            return ESP_ERR_NO_MEM;
        }
    }

    if (matches.count > 1) {
        qsort(matches.items, matches.count, sizeof(*matches.items), claw_memory_sort_by_priority_desc);
    }
    if (matches.count > limit) {
        matches.count = limit;
    }

    err = claw_memory_render_item_list_json(&matches, index_root, out_json);
    if (err == ESP_OK) {
        claw_memory_append_recall_state_updates(&matches);
    }

    cJSON_Delete(index_root);
    claw_memory_item_list_free(&items);
    claw_memory_item_list_free(&matches);
    return err;
}

esp_err_t claw_memory_update(const claw_memory_item_t *item)
{
    claw_memory_item_t *updated_item = NULL;
    esp_err_t err;

    if (!item) {
        return ESP_ERR_INVALID_ARG;
    }

    updated_item = calloc(1, sizeof(*updated_item));
    if (!updated_item) {
        return ESP_ERR_NO_MEM;
    }
    *updated_item = *item;
    err = claw_memory_update_with_result(updated_item, NULL);
    free(updated_item);
    return err;
}

static esp_err_t claw_memory_update_with_result_unlocked(claw_memory_item_t *item, bool *out_changed)
{
    claw_memory_item_list_t items = {0};
    claw_memory_item_t *replacement = NULL;
    claw_memory_item_t *forgotten = NULL;
    bool stored_changed = false;
    bool forgotten_changed = false;
    int idx;
    esp_err_t err;

    if (!item || !item->id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_memory.initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (out_changed) {
        *out_changed = false;
    }

    replacement = calloc(1, sizeof(*replacement));
    forgotten = calloc(1, sizeof(*forgotten));
    if (!replacement || !forgotten) {
        free(replacement);
        free(forgotten);
        return ESP_ERR_NO_MEM;
    }

    err = claw_memory_load_current_items(&items);
    if (err != ESP_OK) {
        free(replacement);
        free(forgotten);
        return err;
    }
    idx = claw_memory_find_item_index(&items, item->id);
    if (idx < 0 || items.items[idx].deleted) {
        claw_memory_item_list_free(&items);
        free(replacement);
        free(forgotten);
        return ESP_ERR_NOT_FOUND;
    }

    err = claw_memory_prepare_updated_replacement(&items.items[idx], item, replacement);
    if (err == ESP_OK &&
        claw_memory_items_equivalent_for_update(&items.items[idx], replacement)) {
        *item = items.items[idx];
        claw_memory_item_list_free(&items);
        free(replacement);
        free(forgotten);
        return ESP_OK;
    }
    claw_memory_item_list_free(&items);
    if (err != ESP_OK) {
        free(replacement);
        free(forgotten);
        return err;
    }

    err = claw_memory_store_prepared_item_internal(replacement,
                                                   "update_store",
                                                   item->id,
                                                   item->id,
                                                   &stored_changed);
    if (err != ESP_OK) {
        free(replacement);
        free(forgotten);
        return err;
    }

    err = claw_memory_forget_with_result(item->id, forgotten, &forgotten_changed);
    if (err != ESP_OK) {
        free(replacement);
        free(forgotten);
        return err;
    }

    claw_memory_append_digest_line("update", replacement, forgotten->id);
    *item = *replacement;
    if (out_changed) {
        *out_changed = stored_changed || forgotten_changed;
    }
    s_memory.items_generation++;
    if (strstr(replacement->tags, "pinned")) {
        s_memory.pinned_hint = true;
    }

    err = claw_memory_maybe_compact();
    free(replacement);
    free(forgotten);
    return err;
}

esp_err_t claw_memory_forget(const char *memory_id)
{
    return claw_memory_forget_with_result(memory_id, NULL, NULL);
}

static esp_err_t claw_memory_forget_with_result_unlocked(const char *memory_id,
                                         claw_memory_item_t *out_item,
                                         bool *out_changed)
{
    claw_memory_item_list_t items = {0};
    cJSON *index_root = NULL;
    claw_memory_item_t *forgotten = NULL;
    int idx;
    esp_err_t err;

    if (!memory_id || !memory_id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_memory.initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (out_changed) {
        *out_changed = false;
    }

    forgotten = calloc(1, sizeof(*forgotten));
    if (!forgotten) {
        return ESP_ERR_NO_MEM;
    }

    err = claw_memory_load_current_items(&items);
    if (err != ESP_OK) {
        free(forgotten);
        return err;
    }
    idx = claw_memory_find_item_index(&items, memory_id);
    if (idx < 0 || items.items[idx].deleted) {
        claw_memory_item_list_free(&items);
        free(forgotten);
        return ESP_ERR_NOT_FOUND;
    }

    *forgotten = items.items[idx];
    forgotten->deleted = 1;
    forgotten->updated_at = claw_memory_now_sec();
    if (out_item) {
        *out_item = items.items[idx];
    }

    err = claw_memory_append_record(forgotten);
    if (err != ESP_OK) {
        claw_memory_item_list_free(&items);
        free(forgotten);
        return err;
    }

    err = claw_memory_load_index(&index_root);
    if (err == ESP_OK) {
        char records_revision[CLAW_MEMORY_RECORDS_REVISION_TEXT_MAX];

        err = claw_memory_read_records_revision(records_revision,
                                                sizeof(records_revision));
        if (err == ESP_OK) {
            err = claw_memory_index_set_records_revision(index_root, records_revision);
        }
    }
    if (err == ESP_OK) {
        items.items[idx] = *forgotten;
        err = claw_memory_adjust_summary_stats(index_root, forgotten, -1);
    }
    if (err == ESP_OK) {
        claw_memory_remove_unused_summaries(index_root);
        err = claw_memory_rebuild_keyword_index(index_root, &items);
    }
    if (err == ESP_OK) {
        claw_memory_item_list_t active = {0};
        char *markdown = NULL;
        size_t i;

        for (i = 0; i < items.count; i++) {
            if (!items.items[i].deleted) {
                err = claw_memory_item_list_push(&active, &items.items[i]);
                if (err != ESP_OK) break;
            }
        }
        if (err == ESP_OK) {
            err = claw_memory_export_markdown_internal(&markdown, &active, index_root);
        }
        if (err == ESP_OK) {
            err = claw_memory_publish_index_markdown(index_root, markdown);
        }
        free(markdown);
        claw_memory_item_list_free(&active);
    }
    if (err == ESP_OK) {
        claw_memory_append_digest_line("forget", forgotten, NULL);
        s_memory.write_changes_since_compact++;
        claw_memory_mark_records_healthy();
        if (out_changed) {
            *out_changed = true;
        }
    } else {
        claw_memory_mark_records_degraded(err,
                                          "forget append published, derived pair failed");
    }

    cJSON_Delete(index_root);
    claw_memory_item_list_free(&items);
    if (err == ESP_OK) {
        s_memory.items_generation++;
        err = claw_memory_maybe_compact();
    }
    free(forgotten);
    return err;
}

static esp_err_t claw_memory_list_unlocked(char **out_json)
{
    claw_memory_item_list_t items = {0};
    claw_memory_item_list_t filtered = {0};
    cJSON *index_root = NULL;
    size_t i;
    esp_err_t err;

    if (!out_json) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_memory.initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    err = claw_memory_load_current_items(&items);
    if (err != ESP_OK) {
        return err;
    }
    for (i = 0; i < items.count; i++) {
        if (items.items[i].deleted) {
            continue;
        }
        if (claw_memory_item_list_push(&filtered, &items.items[i]) != ESP_OK) {
            claw_memory_item_list_free(&items);
            claw_memory_item_list_free(&filtered);
            return ESP_ERR_NO_MEM;
        }
    }
    if (filtered.count > 1) {
        qsort(filtered.items, filtered.count, sizeof(*filtered.items), claw_memory_sort_by_priority_desc);
    }

    err = claw_memory_load_index(&index_root);
    if (err == ESP_OK) {
        err = claw_memory_render_item_list_json(&filtered, index_root, out_json);
    }

    cJSON_Delete(index_root);
    claw_memory_item_list_free(&items);
    claw_memory_item_list_free(&filtered);
    return err;
}

void claw_memory_lower_utf8(const char *src, char *dst, size_t dst_size)
{
    size_t out = 0;
    if (!dst || dst_size == 0) return;
    dst[0] = '\0';
    if (!src) return;
    while (*src && out + 4 < dst_size) {
        const unsigned char *p = (const unsigned char *)src;
        uint32_t cp = 0;
        size_t n = 1;
        if (*p < 0x80) {
            cp = *p;
        } else if ((*p & 0xe0) == 0xc0 && (p[1] & 0xc0) == 0x80) {
            cp = ((uint32_t)(p[0] & 0x1f) << 6) | (p[1] & 0x3f);
            n = 2;
        } else if ((*p & 0xf0) == 0xe0 && (p[1] & 0xc0) == 0x80 &&
                   (p[2] & 0xc0) == 0x80) {
            cp = ((uint32_t)(p[0] & 0x0f) << 12) | ((uint32_t)(p[1] & 0x3f) << 6) |
                 (p[2] & 0x3f);
            n = 3;
        } else {
            src++;
            continue;
        }
        if (cp >= 'A' && cp <= 'Z') cp += 0x20;
        else if (cp >= 0x0410 && cp <= 0x042f) cp += 0x20;
        else if (cp == 0x0401) cp = 0x0451;
        else if (cp == 0x0100 || cp == 0x010c || cp == 0x0112 || cp == 0x0122 ||
                 cp == 0x012a || cp == 0x0136 || cp == 0x013b || cp == 0x0145 ||
                 cp == 0x0160 || cp == 0x016a || cp == 0x017d) {
            cp += 1;
        }
        if (cp < 0x80) dst[out++] = (char)cp;
        else if (cp < 0x800) {
            dst[out++] = (char)(0xc0 | (cp >> 6));
            dst[out++] = (char)(0x80 | (cp & 0x3f));
        } else {
            dst[out++] = (char)(0xe0 | (cp >> 12));
            dst[out++] = (char)(0x80 | ((cp >> 6) & 0x3f));
            dst[out++] = (char)(0x80 | (cp & 0x3f));
        }
        src += n;
    }
    dst[out] = '\0';
}

static int claw_memory_relevance_score(const claw_memory_item_t *item,
                                       const char *normalized_query,
                                       bool *out_matched)
{
    int score = 0;
    bool matched = false;
    char content[512];
    char keywords[sizeof(item->keywords)];
    char tags[sizeof(item->tags)];
    char normalized[512];

    if (out_matched) *out_matched = false;
    if (!item || !normalized_query || !normalized_query[0] || item->deleted) return 0;
    if (strstr(item->tags, "pinned")) return 0; /* pinned provider owns these */
    claw_memory_lower_utf8(item->content, content, sizeof(content));
    normalize_text_for_key(content, normalized, sizeof(normalized));
    if (normalized[0] && strstr(normalized, normalized_query)) {
        score += 8;
        matched = true;
    }
    claw_memory_lower_utf8(item->keywords, keywords, sizeof(keywords));
    for (char *save = NULL, *tok = strtok_r(keywords, ",", &save); tok;
         tok = strtok_r(NULL, ",", &save)) {
        normalize_text_for_key(tok, normalized, sizeof(normalized));
        if (strlen(normalized) >= 3 && strstr(normalized_query, normalized)) {
            score += 6;
            matched = true;
        }
    }
    claw_memory_lower_utf8(item->tags, tags, sizeof(tags));
    for (char *save = NULL, *tok = strtok_r(tags, ",", &save); tok;
         tok = strtok_r(NULL, ",", &save)) {
        normalize_text_for_key(tok, normalized, sizeof(normalized));
        if (strlen(normalized) >= 3 && strstr(normalized_query, normalized)) {
            score += 4;
            matched = true;
        }
    }
    if (!matched) return 0;
    if (strcmp(item->source, "manual") == 0) score += 2;
    uint32_t now = (uint32_t)time(NULL);
    if (item->updated_at && now > item->updated_at && now - item->updated_at < 30U * 86400U) {
        score += 2;
    }
    if (out_matched) *out_matched = true;
    return score;
}

typedef struct {
    const claw_memory_item_t *item;
    int score;
} claw_memory_ranked_t;

static void claw_memory_topk_insert(claw_memory_ranked_t *top, size_t *count,
                                    const claw_memory_item_t *item, int score)
{
    size_t pos = 0;
    while (pos < *count && top[pos].score >= score) pos++;
    if (pos >= CLAW_MEMORY_RELEVANT_MAX_ITEMS) return;
    size_t move = *count < CLAW_MEMORY_RELEVANT_MAX_ITEMS ?
                  *count : CLAW_MEMORY_RELEVANT_MAX_ITEMS - 1;
    while (move > pos) { top[move] = top[move - 1]; move--; }
    top[pos] = (claw_memory_ranked_t){ item, score };
    if (*count < CLAW_MEMORY_RELEVANT_MAX_ITEMS) (*count)++;
}

static char *claw_memory_relevant_context(const char *query)
{
    claw_memory_item_list_t items = {0};
    claw_memory_ranked_t top[CLAW_MEMORY_RELEVANT_MAX_ITEMS];
    size_t count = 0, used = 0, selected = 0;
    char lowered_query[512];
    char normalized_query[512];
    char *out = calloc(1, CLAW_MEMORY_RELEVANT_OUTPUT_SIZE);

    if (!out) return NULL;
    claw_memory_lower_utf8(query, lowered_query, sizeof(lowered_query));
    normalize_text_for_key(lowered_query, normalized_query, sizeof(normalized_query));
    if (!normalized_query[0]) return out;
    if (claw_memory_load_current_items(&items) != ESP_OK) {
        claw_memory_item_list_free(&items);
        return out;
    }
    /* Scan every active record; only the bounded Top-K is retained. */
    for (size_t i = 0; i < items.count; i++) {
        bool matched = false;
        if (items.items[i].deleted) continue;
        int score = claw_memory_relevance_score(&items.items[i], normalized_query, &matched);
        if (matched && score > 0) {
            claw_memory_topk_insert(top, &count, &items.items[i], score);
        }
    }
    for (size_t i = 0; i < count && selected < CLAW_MEMORY_RELEVANT_MAX_ITEMS; i++) {
        size_t len = strlen(top[i].item->content);
        if (used + len + CLAW_MEMORY_RELEVANT_LINE_OVERHEAD > 6144) break;
        if ((used + len + CLAW_MEMORY_RELEVANT_LINE_OVERHEAD) / 4 > 1536) break;
        int n = snprintf(out + used, CLAW_MEMORY_RELEVANT_OUTPUT_SIZE - used,
                         "- %s\n", top[i].item->content);
        if (n < 0 || (size_t)n >= CLAW_MEMORY_RELEVANT_OUTPUT_SIZE - used) break;
        used += (size_t)n;
        selected++;
    }
    claw_memory_item_list_free(&items);
    return out;
}

static esp_err_t claw_memory_long_term_collect(const claw_core_request_t *request,
                                               claw_core_context_t *out_context,
                                               void *user_ctx)
{
    static const char k_long_term_preamble[] =
        "The auto-injected long-term memory context contains summary labels and, when relevant, a bounded set of matched memory facts.\n"
        "Use exact summary labels with memory_recall when you need detailed long-term memory.\n"
        "Summary labels must be copied verbatim from the catalog below. Do not invent new labels.\n"
        "If the user asks what you remember about them, what they like or prefer, or asks you to verify a remembered fact, call memory_recall before answering when any relevant summary label is present.\n"
        "If the user asks you to forget a remembered item, first inspect memory_id with memory_recall or memory_list, then call memory_forget with that exact memory_id.\n"
        "If the user asks you to update a remembered item and any relevant summary label exists, first choose the most relevant summary labels from this catalog, call memory_recall to inspect the original memory bodies and memory_id values, then call memory_update with the selected memory_id.\n"
        "Do not rely on session history alone for those recall questions, because long-term memory may contain additional facts not visible in the recent chat.\n"
        "Do not treat /memory/MEMORY.md or raw memory files as the retrieval source of truth.\n"
        "Do not mention internal memory policy, storage behavior, auto-extraction, or whether you will or will not remember something unless the user explicitly asks about memory behavior.\n"
        "Summary label catalog:\n";

    cJSON *index_root = NULL;
    cJSON *summaries;
    cJSON *item;
    size_t count = 0;
    size_t buf_size;
    size_t off = 0;
    char *content;
    esp_err_t err;

    (void)user_ctx;

    if (!out_context || !request) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_context, 0, sizeof(*out_context));
    if (s_memory.records_degraded) {
        return ESP_ERR_INVALID_STATE;
    }

    err = claw_memory_load_index(&index_root);
    if (err != ESP_OK) {
        return err;
    }

    summaries = cJSON_GetObjectItem(index_root, "summaries");
    if (cJSON_IsArray(summaries)) {
        count = (size_t)cJSON_GetArraySize(summaries);
    }

    /* Size for the full preamble plus one line per label (labels are bounded,
     * long ones are truncated by the per-line snprintf below). */
    buf_size = sizeof(k_long_term_preamble) + 64 + (count * 128) + 7168;
    content = calloc(1, buf_size);
    if (!content) {
        cJSON_Delete(index_root);
        return ESP_ERR_NO_MEM;
    }

    off += claw_memory_append(content, buf_size, off, "%s", k_long_term_preamble);
    size_t labels_added = 0;
    cJSON_ArrayForEach(item, summaries) {
        const char *label = cJSON_GetStringValue(cJSON_GetObjectItem(item, "label"));

        if (labels_added >= 32 || off + 160 >= 4096 || off + 32 >= buf_size) {
            break;
        }
        if (!label) {
            continue;
        }
        off += claw_memory_append(content, buf_size, off, "- %s\n", label);
        labels_added++;
    }
    if (count == 0) {
        off += claw_memory_append(content, buf_size, off, "- (empty)\n");
    }
    char *relevant = claw_memory_relevant_context(request->user_text);
    if (relevant && relevant[0]) {
        off += claw_memory_append(content, buf_size, off,
                                  "\nRelevant long-term memories:\n%s", relevant);
    }
    free(relevant);

    out_context->kind = CLAW_CORE_CONTEXT_KIND_SYSTEM_PROMPT;
    out_context->content = content;

    cJSON_Delete(index_root);
    return ESP_OK;
}

const claw_core_context_provider_t claw_memory_long_term_provider = {
    .name = "Long-term Memory",
    .collect = claw_memory_long_term_collect,
    .user_ctx = NULL,
};

/* Serialize the entire records/index/markdown transaction, including partial
 * failures. The lock is recursive for update -> forget and extraction apply. */
esp_err_t claw_memory_store(const claw_memory_item_t *item)
{
    esp_err_t err;

    if (!s_memory.initialized || !s_memory.write_lock) return ESP_ERR_INVALID_STATE;
    (void)claw_memory_write_guard_begin();
    err = claw_memory_prepare_write_locked();
    if (err == ESP_OK) {
        err = claw_memory_store_unlocked(item);
    }
    claw_memory_write_revision_bump();
    claw_memory_write_guard_end();
    return err;
}

/* Serialize the entire records/index/markdown transaction, including partial
 * failures. The lock is recursive for update -> forget and extraction apply. */
esp_err_t claw_memory_store_with_result(claw_memory_item_t *item, bool *out_changed)
{
    esp_err_t err;

    if (!s_memory.initialized || !s_memory.write_lock) return ESP_ERR_INVALID_STATE;
    if (out_changed) {
        *out_changed = false;
    }
    (void)claw_memory_write_guard_begin();
    err = claw_memory_prepare_write_locked();
    if (err == ESP_OK) {
        err = claw_memory_store_with_result_unlocked(item, out_changed);
    }
    claw_memory_write_revision_bump();
    claw_memory_write_guard_end();
    return err;
}

/* Serialize the entire records/index/markdown transaction, including partial
 * failures. The lock is recursive for update -> forget and extraction apply. */
esp_err_t claw_memory_update_with_result(claw_memory_item_t *item, bool *out_changed)
{
    esp_err_t err;

    if (!s_memory.initialized || !s_memory.write_lock) return ESP_ERR_INVALID_STATE;
    if (out_changed) {
        *out_changed = false;
    }
    (void)claw_memory_write_guard_begin();
    err = claw_memory_prepare_write_locked();
    if (err == ESP_OK) {
        err = claw_memory_update_with_result_unlocked(item, out_changed);
    }
    claw_memory_write_revision_bump();
    claw_memory_write_guard_end();
    return err;
}

/* Serialize the entire records/index/markdown transaction, including partial
 * failures. The lock is recursive for update -> forget and extraction apply. */
esp_err_t claw_memory_forget_with_result(const char *memory_id,
                                         claw_memory_item_t *out_item,
                                         bool *out_changed)
{
    esp_err_t err;

    if (!s_memory.initialized || !s_memory.write_lock) return ESP_ERR_INVALID_STATE;
    if (out_changed) {
        *out_changed = false;
    }
    (void)claw_memory_write_guard_begin();
    err = claw_memory_prepare_write_locked();
    if (err == ESP_OK) {
        err = claw_memory_forget_with_result_unlocked(memory_id, out_item, out_changed);
    }
    claw_memory_write_revision_bump();
    claw_memory_write_guard_end();
    return err;
}

esp_err_t claw_memory_recall(const claw_memory_query_t *query, char **out_json)
{
    esp_err_t err;

    if (!s_memory.initialized || !s_memory.write_lock) return ESP_ERR_INVALID_STATE;
    (void)claw_memory_write_guard_begin();
    err = s_memory.records_degraded
        ? ESP_ERR_INVALID_STATE
        : claw_memory_recall_unlocked(query, out_json);
    claw_memory_write_guard_end();
    return err;
}

esp_err_t claw_memory_list(char **out_json)
{
    esp_err_t err;

    if (!s_memory.initialized || !s_memory.write_lock) return ESP_ERR_INVALID_STATE;
    (void)claw_memory_write_guard_begin();
    err = s_memory.records_degraded
        ? ESP_ERR_INVALID_STATE
        : claw_memory_list_unlocked(out_json);
    claw_memory_write_guard_end();
    return err;
}
