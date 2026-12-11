/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "claw_memory.h"
#include "llm/claw_llm_runtime.h"

#define CLAW_MEMORY_DEFAULT_MAX_MESSAGE_CHARS    4096
#define CLAW_MEMORY_DEFAULT_MAX_TOOL_ITERATIONS  10
#define CLAW_MEMORY_COMPACT_SUMMARY_MAX 2049
#define CLAW_MEMORY_MAX_PATH                     192
#define CLAW_MEMORY_MAX_SUMMARIES                3
#define CLAW_MEMORY_MAX_LABEL_CHARS              8
#define CLAW_MEMORY_MAX_LABEL_TEXT               40
#define CLAW_MEMORY_MAX_ACTIVE_ITEMS             128
#define CLAW_MEMORY_COMPACT_CHANGE_THRESHOLD     5
#define CLAW_MEMORY_COMPACT_SIZE_THRESHOLD       (32 * 1024)
/* One JSONL record can contain five bounded item fields, a timestamp and up to
 * three summary ids. Worst-case JSON escaping of the bounded fields stays
 * below 4 KiB; the reader accepts a full line with headroom but rejects a
 * longer line instead of truncating it. */
#define CLAW_MEMORY_RECORD_LINE_MAX              8192
/* Derived documents are built before publication. Their caps are explicit
 * upper bounds for every record the writer can emit (128 items with 6x JSON
 * escaping and fixed keys), not sizing heuristics. */
#define CLAW_MEMORY_RECORDS_TEXT_MAX             ((CLAW_MEMORY_MAX_ACTIVE_ITEMS * 4096) + 4096)
#define CLAW_MEMORY_MARKDOWN_TEXT_MAX            ((CLAW_MEMORY_MAX_ACTIVE_ITEMS * 2048) + 16384)
#define CLAW_MEMORY_SESSION_SIZE_LIMIT           (150 * 1024)
#define CLAW_MEMORY_RECALL_DEFAULT_LIMIT         8
#define CLAW_MEMORY_RECORDS_FILE                 "memory_records.jsonl"
#define CLAW_MEMORY_INDEX_FILE                   "memory_index.json"
#define CLAW_MEMORY_DIGEST_FILE                  "memory_digest.log"
#define CLAW_MEMORY_MARKDOWN_FILE                "MEMORY.md"
/* records_revision is a bounded printable value: "fnv1a64:" + 16 hex digits
 * + ':' + the decimal byte size. It identifies the exact append-log bytes the
 * derived index was built from. */
#define CLAW_MEMORY_RECORDS_REVISION_TEXT_MAX    48
#define CLAW_MEMORY_SOUL_FILE                    "soul.md"
#define CLAW_MEMORY_IDENTITY_FILE                "identity.md"
#define CLAW_MEMORY_USER_FILE                    "user.md"
#define CLAW_MEMORY_AUTO_EXTRACT_MAX_ITEMS       3
typedef enum {
    CLAW_MEMORY_BACKEND_FORMAT_UNKNOWN = 0,
    CLAW_MEMORY_BACKEND_FORMAT_OPENAI = 1,
    CLAW_MEMORY_BACKEND_FORMAT_ANTHROPIC = 2,
    CLAW_MEMORY_BACKEND_FORMAT_OPENAI_RESPONSES = 3,
} claw_memory_backend_format_t;

typedef struct {
    int initialized;
    SemaphoreHandle_t history_lock;
    SemaphoreHandle_t write_lock;
    char session_root_dir[CLAW_MEMORY_MAX_PATH];
    char memory_root_dir[CLAW_MEMORY_MAX_PATH];
    char markdown_path[CLAW_MEMORY_MAX_PATH];
    char records_path[CLAW_MEMORY_MAX_PATH];
    char index_path[CLAW_MEMORY_MAX_PATH];
    char digest_path[CLAW_MEMORY_MAX_PATH];
    char soul_path[CLAW_MEMORY_MAX_PATH];
    char identity_path[CLAW_MEMORY_MAX_PATH];
    char user_path[CLAW_MEMORY_MAX_PATH];
    size_t max_message_chars;
    uint32_t max_tool_iterations;
    claw_memory_backend_format_t backend_format;
    uint32_t write_changes_since_compact;
    uint32_t next_memory_seq;
    uint32_t recent_messages;
    uint32_t context_target_tokens;
    uint32_t summary_budget;
    bool auto_compaction;
    /* Bumped whenever stored items change, so context providers can cache. */
    uint32_t items_generation;
    uint32_t write_revision;
    /* True while at least one stored item may carry the "pinned" tag. */
    bool pinned_hint;
    /* Explicit records/derived divergence state. records_degraded is set when
     * a write appends a record but cannot publish the derived pair, when
     * compaction publishes the pair but cannot rewrite the records, or when
     * boot reconciliation cannot rebuild a valid derived pair. While set,
     * writes fail with ESP_ERR_INVALID_STATE and the health API reports the
     * retained error/detail instead of exposing a mixed view. */
    bool records_degraded;
    esp_err_t records_last_error;
    uint32_t records_failure_count;
    char records_health_detail[CLAW_MEMORY_HEALTH_DETAIL_MAX];
} claw_memory_state_t;

typedef struct {
    claw_memory_item_t *items;
    size_t count;
    size_t capacity;
} claw_memory_item_list_t;

/* Bounded append-only builder for derived memory text. The first allocation or
 * append failure is sticky: later operations return the same error and no
 * partially built buffer can be taken. `limit` counts content bytes, excluding
 * the trailing NUL. */
typedef struct {
    char *data;
    size_t length;
    size_t capacity;
    size_t limit;
    esp_err_t error;
} claw_memory_text_buffer_t;

typedef enum {
    CLAW_MEMORY_MESSAGE_INTENT_NONE = 0,
    CLAW_MEMORY_MESSAGE_INTENT_FORGET,
    CLAW_MEMORY_MESSAGE_INTENT_REPLACE,
} claw_memory_message_intent_t;

extern claw_memory_state_t s_memory;

void safe_copy(char *dst, size_t dst_size, const char *src);
char *dup_printf(const char *fmt, ...);
size_t claw_memory_text_buffer_size(size_t max_chars);
char *claw_memory_session_path_dup(const char *session_id);
void claw_memory_normalize_session_text(const char *src,
                                        char *dst,
                                        size_t dst_size,
                                        size_t max_chars);
claw_memory_backend_format_t claw_memory_backend_format_from_type(const char *backend_type);
esp_err_t claw_memory_write_session_raw_record(FILE *file,
                                               const char *json_text,
                                               uint32_t *out_offset,
                                               uint32_t *out_length);
bool line_list_contains_item(const char *list, const char *item);
esp_err_t line_list_append_unique(char **list, const char *item);
esp_err_t line_list_merge_unique(char **dst, const char *src);
char *claw_memory_format_update_stage_note(const char *summary_list);
uint32_t claw_memory_now_sec(void);
size_t utf8_sequence_len(unsigned char ch);
bool utf8_sequence_valid(const unsigned char *src, size_t len);
void utf8_copy_chars(char *dst, size_t dst_size, const char *src, size_t max_chars);
bool utf8_string_is_valid(const char *src);
void trim_whitespace(char *text);
bool text_contains_ascii_ci(const char *haystack, const char *needle);
bool utf8_matches_literal(const unsigned char *src, size_t seq_len, const char *literal);
bool utf8_is_common_punctuation(const unsigned char *src, size_t seq_len);
void normalize_text_for_key(const char *src, char *dst, size_t dst_size);
void claw_memory_lower_utf8(const char *src, char *dst, size_t dst_size);
uint32_t claw_memory_write_revision(void);
void claw_memory_write_revision_bump(void);
uint32_t claw_memory_write_guard_begin(void);
void claw_memory_write_guard_end(void);
esp_err_t ensure_dir_recursive(const char *path);
esp_err_t ensure_parent_dir(const char *path);
esp_err_t read_file_dup(const char *path, char **out_buf);
esp_err_t write_file_text(const char *path, const char *text);
esp_err_t append_file_text(const char *path, const char *text);
size_t file_size_bytes(const char *path);
esp_err_t ensure_file_with_default(const char *path, const char *default_text);
esp_err_t claw_memory_join_path(char *dst, size_t dst_size, const char *dir, const char *name);

esp_err_t claw_memory_auto_extract_prepare_with_runtime(claw_llm_runtime_t *runtime,
                                                        const char *session_id,
                                                        const char *user_text,
                                                        volatile bool *abort_flag,
                                                        claw_memory_message_intent_t *out_message_intent,
                                                        char **out_llm_text);
esp_err_t claw_memory_auto_extract_apply_result(const char *llm_text,
                                                claw_memory_message_intent_t message_intent,
                                                char **out_memory_summary);
esp_err_t claw_memory_async_extract_init(const claw_memory_config_t *config);
esp_err_t claw_memory_async_extract_ensure_started(const claw_core_request_t *request);

void claw_memory_make_id(char *dst, size_t dst_size);
void claw_memory_build_item_key(const claw_memory_item_t *item,
                                char *key,
                                size_t key_size);
void claw_memory_normalize_item_metadata(claw_memory_item_t *item);
void claw_memory_collect_summary_labels(const claw_memory_item_t *item,
                                        char labels[][CLAW_MEMORY_MAX_LABEL_TEXT],
                                        size_t *label_count);
esp_err_t claw_memory_append_item_summary_labels(const claw_memory_item_t *item,
                                                 char **out_summary_list);
bool claw_memory_items_semantically_match(const claw_memory_item_t *existing,
                                          const claw_memory_item_t *incoming);
bool claw_memory_items_equivalent_for_update(const claw_memory_item_t *existing,
                                             const claw_memory_item_t *replacement);
esp_err_t claw_memory_replace_conflicting_items(const claw_memory_item_t *incoming,
                                                claw_memory_message_intent_t message_intent);
cJSON *claw_memory_parse_llm_json_document(const char *text);
char *claw_memory_summary_catalog_dup(void);

esp_err_t claw_memory_load_index(cJSON **out_root);
/* Source-of-truth revision helpers.
 *
 * The revision is FNV-1a 64 over the exact append-log bytes plus the byte size
 * (encoded in the printable value). It is stored in the index root as
 * `records_revision`. Callers must compute it from the bytes that will be
 * retained: the newly appended file after a checked append, the built
 * records_text after compaction, or the file read back during reconciliation.
 */
void claw_memory_records_revision(const void *data, size_t size,
                                  char *out, size_t out_size);
esp_err_t claw_memory_read_records_snapshot(char **out_bytes, size_t *out_size);
esp_err_t claw_memory_parse_items_buffer(const char *bytes, size_t size,
                                         claw_memory_item_list_t *out_list);
esp_err_t claw_memory_read_records_revision(char *out, size_t out_size);
esp_err_t claw_memory_index_set_records_revision(cJSON *index_root,
                                                 const char *revision);
/* Compare the index revision with the append log and rebuild the derived
 * index/MEMORY.md pair from the append log when they differ (or when
 * force_rebuild is true). Never rewrites or deletes raw records. The caller
 * must hold the write lock (or be in single-threaded boot). Returns the
 * rebuild/publication error and leaves the degraded health state set on
 * failure; out_reconciled reports whether a rebuild was published. */
esp_err_t claw_memory_ensure_records_consistent(const char *reason,
                                                bool force_rebuild,
                                                bool *out_reconciled);
void claw_memory_mark_records_healthy(void);
void claw_memory_mark_records_degraded(esp_err_t err, const char *detail);
/* Publish the derived index and its rendered MEMORY.md as one recoverable
 * pair. Both buffers are fully built before either live file is replaced. */
esp_err_t claw_memory_publish_index_markdown(cJSON *index_root, const char *markdown);
/* Resolve an interrupted pair publication before the files are read.  A
 * retained transaction is an error: memory must not expose a possibly mixed
 * pair. */
esp_err_t claw_memory_recover_pair_publication(void);
cJSON *claw_memory_find_summary_by_label(cJSON *index_root, const char *label);
cJSON *claw_memory_find_summary_by_id(cJSON *index_root, int summary_id);
esp_err_t claw_memory_ensure_summary_label(cJSON *index_root,
                                           const char *label,
                                           int preferred_id,
                                           int *out_summary_id);
esp_err_t claw_memory_adjust_summary_stats(cJSON *index_root,
                                           const claw_memory_item_t *item,
                                           int ref_delta);
void claw_memory_remove_unused_summaries(cJSON *index_root);
void claw_memory_item_list_free(claw_memory_item_list_t *list);
esp_err_t claw_memory_item_list_push(claw_memory_item_list_t *list,
                                     const claw_memory_item_t *item);
int claw_memory_find_item_index(const claw_memory_item_list_t *list, const char *memory_id);
cJSON *claw_memory_item_to_json(const claw_memory_item_t *item, cJSON *index_root);
/* Append one record and verify the file grew by exactly the serialized line. */
esp_err_t claw_memory_append_record(const claw_memory_item_t *item);
/* Read the append log with a bounded dynamic line reader.
 *
 * Returns ESP_OK at a clean EOF (including a missing file), ESP_ERR_NOT_FOUND
 * only through other APIs, ESP_ERR_NO_MEM on allocation failure,
 * ESP_ERR_INVALID_SIZE for a line above CLAW_MEMORY_RECORD_LINE_MAX,
 * ESP_ERR_INVALID_STATE for a malformed JSON record, an empty id or a final
 * partial line without '\n', and ESP_FAIL for open/read/close I/O errors.
 * On any error *out_list is left empty; records are never partially exposed. */
esp_err_t claw_memory_load_current_items(claw_memory_item_list_t *out_list);
int claw_memory_sort_by_priority_desc(const void *a, const void *b);
void claw_memory_append_digest_line(const char *action,
                                    const claw_memory_item_t *item,
                                    const char *extra);
esp_err_t claw_memory_rebuild_keyword_index(cJSON *index_root,
                                            const claw_memory_item_list_t *items);
esp_err_t claw_memory_export_markdown_internal(char **out_markdown,
                                               const claw_memory_item_list_t *items,
                                               cJSON *index_root);
/* Build every derived document first, then publish the index/MEMORY.md pair
 * (carrying records_revision of the built records bytes) and finally the
 * append log. Errors before the first publication leave all three live files
 * untouched; a failure of the final log rewrite keeps the prior (superset)
 * log while the published index becomes newer, which the next boot/operation
 * detects and reconciles from those retained records. write_changes_since_compact
 * and the digest marker advance only after the complete publication succeeds. */
esp_err_t claw_memory_compact_internal(bool append_digest);
esp_err_t claw_memory_maybe_compact(void);

void claw_memory_text_buffer_init(claw_memory_text_buffer_t *buffer, size_t limit);
void claw_memory_text_buffer_reset(claw_memory_text_buffer_t *buffer);
void claw_memory_text_buffer_free(claw_memory_text_buffer_t *buffer);
esp_err_t claw_memory_text_buffer_append(claw_memory_text_buffer_t *buffer,
                                         const char *text,
                                         size_t length);
esp_err_t claw_memory_text_buffer_append_cstr(claw_memory_text_buffer_t *buffer,
                                              const char *text);
esp_err_t claw_memory_text_buffer_appendf(claw_memory_text_buffer_t *buffer,
                                          const char *format,
                                          ...);
/* Transfer ownership of the NUL-terminated contents. Returns NULL (and leaves
 * the sticky error set) when the builder previously failed. */
char *claw_memory_text_buffer_take(claw_memory_text_buffer_t *buffer);

esp_err_t claw_memory_profile_init_defaults(void);
