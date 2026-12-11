/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include "claw_core.h"
#include "cJSON.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *api_key;
    const char *backend_type;
    const char *endpoint_provider;
    const char *model;
    const char *base_url;
    const char *auth_type;
    const char *max_tokens_field;
    const char *reasoning_effort;
    uint32_t timeout_ms;
    uint32_t max_tokens;
    size_t image_max_bytes;
    bool supports_tools;
    bool supports_vision;
    bool image_remote_url_only;
} claw_memory_llm_config_t;

typedef struct {
    const char *session_root_dir;
    const char *memory_root_dir;
    size_t max_message_chars;
    uint32_t max_tool_iterations;
    claw_memory_llm_config_t llm;
    bool enable_async_extract_stage_note;
    uint32_t recent_messages;
    uint32_t context_target_tokens;
    uint32_t summary_budget;
    bool auto_compaction;
} claw_memory_config_t;

typedef struct {
    char id[40];
    char source[16];
    char content[256];
    uint16_t summary_ids[3];
    uint8_t summary_id_count;
    char tags[96];
    char keywords[128];
    uint32_t created_at;
    uint32_t updated_at;
    uint16_t access_count;
    uint8_t deleted;
} claw_memory_item_t;

typedef struct {
    const char *const *summary_labels;
    size_t summary_label_count;
    size_t limit;
} claw_memory_query_t;

#define CLAW_MEMORY_HEALTH_DETAIL_MAX 96

typedef enum {
    CLAW_MEMORY_HEALTH_OK = 0,
    /* Long-term memory is initialized but the derived index/MEMORY.md pair is
     * not proven current with the append log. Writes fail explicitly. */
    CLAW_MEMORY_HEALTH_DEGRADED,
} claw_memory_health_state_t;

typedef struct {
    claw_memory_health_state_t state;
    esp_err_t last_error;
    uint32_t failure_count;
    char detail[CLAW_MEMORY_HEALTH_DETAIL_MAX];
} claw_memory_health_t;

esp_err_t claw_memory_init(const claw_memory_config_t *config);
esp_err_t claw_memory_register_group(void);
esp_err_t claw_memory_store(const claw_memory_item_t *item);
esp_err_t claw_memory_store_with_result(claw_memory_item_t *item, bool *out_changed);
esp_err_t claw_memory_recall(const claw_memory_query_t *query, char **out_json);
esp_err_t claw_memory_update(const claw_memory_item_t *item);
esp_err_t claw_memory_update_with_result(claw_memory_item_t *item, bool *out_changed);
esp_err_t claw_memory_forget(const char *memory_id);
esp_err_t claw_memory_forget_with_result(const char *memory_id,
                                         claw_memory_item_t *out_item,
                                         bool *out_changed);
esp_err_t claw_memory_list(char **out_json);
esp_err_t claw_memory_note_session_summary(const char *session_id,
                                           const char *summary_list);
esp_err_t claw_memory_item_primary_summary_label(const claw_memory_item_t *item,
                                                 char *buf,
                                                 size_t size);
esp_err_t claw_memory_persist_context_callback(const claw_core_context_persist_batch_t *batch,
                                               void *user_ctx);
esp_err_t claw_memory_delete_session_history(const char *session_id,
                                             bool *out_deleted_any);
/**
 * @brief Load the persisted records for a session as an allocated JSON array.
 *
 * The caller owns @p out_json and must release it with free(). This read-only
 * API lets product UIs render history without depending on the memory
 * component's storage layout.
 */
/* Read visible messages by stable visible ordinal; before=0 selects the tail. */
esp_err_t claw_memory_read_session_messages(const char *session_id, size_t before, size_t limit, cJSON **out);
esp_err_t claw_memory_load_session_history_json(const char *session_id,
                                                char **out_json);
esp_err_t claw_memory_request_gate_callback(const claw_core_request_t *request,
                                            char *reject_message,
                                            size_t reject_message_size,
                                            void *user_ctx);
esp_err_t claw_memory_request_start_callback(const claw_core_request_t *request,
                                             void *user_ctx);
esp_err_t claw_memory_request_mark_manual_write(uint32_t request_id);
esp_err_t claw_memory_stage_note_callback(const claw_core_request_t *request,
                                          char **out_note,
                                          void *user_ctx);

/** Cheap readiness probe for product UIs; no allocation, no I/O. */
bool claw_memory_is_ready(void);

/**
 * @brief Report whether the long-term records and derived files agree.
 *
 * Long-term memory source of truth is memory_records.jsonl. The derived
 * memory_index.json + MEMORY.md pair is current only when the index's
 * `records_revision` matches the append log. The health state is DEGRADED when
 * a write could not publish the derived pair, compaction could not rewrite the
 * append log, or boot reconciliation could not rebuild the pair (for example
 * a corrupt append log). While DEGRADED, memory writes fail explicitly and
 * callers should surface the retained error instead of assuming success.
 *
 * This is an in-memory snapshot; no allocation and no I/O.
 */
esp_err_t claw_memory_get_health(claw_memory_health_t *out);

/**
 * @brief Fold the oldest messages of a session into a stored summary.
 *
 * The history file is never modified: the marker only tells the context
 * provider how many leading raw records to replace with @p out_summary.
 */
esp_err_t claw_memory_compact_session(const char *session_id,
                                      size_t keep_recent,
                                      size_t *out_skipped,
                                      char *out_summary,
                                      size_t summary_size);
esp_err_t claw_memory_clear_compaction(const char *session_id);
esp_err_t claw_memory_get_compaction(const char *session_id,
                                     size_t *out_skipped,
                                     char *out_summary,
                                     size_t summary_size);
/** Monotonic counter of stored-item changes, used by context providers. */
uint32_t claw_memory_items_generation(void);
bool claw_memory_has_pinned_hint(void);
void claw_memory_set_pinned_hint(bool present);

/** Always injects administrator-pinned memory items into the system context. */
extern const claw_core_context_provider_t claw_memory_pinned_provider;

extern const claw_core_context_provider_t claw_memory_profile_provider;
extern const claw_core_context_provider_t claw_memory_long_term_provider;
extern const claw_core_context_provider_t claw_memory_long_term_lightweight_provider;
extern const claw_core_context_provider_t claw_memory_session_history_provider;

#ifdef __cplusplus
}
#endif
