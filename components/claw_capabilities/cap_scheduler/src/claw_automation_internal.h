/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "cap_scheduler.h"
#include "claw_automation.h"
#include "claw_automation_link.h"
#include "esp_err.h"

#define CLAW_AUTOMATION_ROOT_MAX   160
#define CLAW_AUTOMATION_PATH_MAX   256
#define CLAW_AUTOMATION_DRAFT_LEN  32
#define CLAW_AUTOMATION_DRAFT_FILE_MAX (2 * CLAW_AUTOMATION_INSTRUCTION_MAX + 4096)
#define CLAW_AUTOMATION_RESULT_MAX 2048

typedef struct {
    bool initialized;
    bool started;
    char root_dir[CLAW_AUTOMATION_ROOT_MAX];
    claw_automation_delivery_fn delivery_fn;
    claw_automation_delivery_ex_fn delivery_ex_fn;
    void *delivery_user_ctx;
    claw_automation_draft_ui_fn draft_ui_fn;
    void *draft_ui_user_ctx;
} claw_automation_runtime_t;

extern claw_automation_runtime_t s_automation;

const char *claw_automation_root(void);

/* Manager mutex accessors for the explicit delivery-retry adapter. */
void claw_automation_manager_lock(void);
void claw_automation_manager_unlock(void);

/* ---- storage ---------------------------------------------------------- */
esp_err_t claw_automation_store_init(const char *root_dir);
esp_err_t claw_automation_store_load_def(const char *id,
                                         claw_automation_def_t *out_def,
                                         char **out_instruction);
/**
 * Strict variant used by the autonomous execution authorizer. Unlike the
 * tolerant load above it also rejects a definition whose file name/id disagree
 * and whose `tools` field is not an array of non-empty strings that fit in
 * `tools_csv`. Missing/unreadable files and malformed JSON stay error
 * conditions; the authorizer turns them into a denial.
 */
esp_err_t claw_automation_store_load_def_checked(const char *id,
                                                 claw_automation_def_t *out_def,
                                                 char **out_instruction);
esp_err_t claw_automation_store_save_def(const claw_automation_def_t *def,
                                         const char *instruction);
esp_err_t claw_automation_store_delete_def(const char *id);
esp_err_t claw_automation_store_write_execution(const claw_automation_execution_t *exec,
                                                const char *result_text);
esp_err_t claw_automation_store_write_running(const claw_automation_execution_t *exec);
esp_err_t claw_automation_store_list_json(size_t offset,
                                          size_t limit,
                                          const char *query,
                                          char **out_json);
esp_err_t claw_automation_store_get_json(const char *id,
                                         bool with_instruction,
                                         char **out_json);
esp_err_t claw_automation_store_history_json(const char *automation_id,
                                             size_t offset,
                                             size_t limit,
                                             char **out_json);
esp_err_t claw_automation_store_execution_json(const char *exec_id, char **out_json);
/**
 * Raw JSON of the latest *terminal* execution for one automation, newest
 * first. Queued/running records are skipped. Used by the explicit delivery
 * retry adapter; no state is modified.
 */
esp_err_t claw_automation_store_latest_terminal_execution_json(
    const char *automation_id,
    char **out_json);
/** Replace one execution journal file with @p root (atomic journaled write). */
esp_err_t claw_automation_store_update_execution_json(const char *automation_id,
                                                      const char *exec_id,
                                                      cJSON *root);
/**
 * Persist the terminal outcome of one user delivery retry and refresh the
 * compact `last_execution` snapshot when it still points at this execution.
 * Only delivery fields are changed; execution state/result are preserved.
 */
esp_err_t claw_automation_store_settle_delivery_retry(
    const char *automation_id,
    const char *exec_id,
    claw_automation_delivery_state_t state,
    bool attempted,
    uint32_t retries);
/** True when a persisted execution JSON is eligible for one user retry. */
bool claw_automation_execution_json_retryable(cJSON *root);
esp_err_t claw_automation_store_summary_json(char **out_json);
esp_err_t claw_automation_store_prune(void);
esp_err_t claw_automation_store_prune_limit(size_t total_limit);
/** Recover running/queued executions and reconcile terminal pending delivery. */
esp_err_t claw_automation_store_mark_interrupted(void);

esp_err_t claw_automation_store_load_state(const char *id, cJSON **out_state);
esp_err_t claw_automation_store_save_state(const char *id, cJSON *state);
/** Merge a compact `last_execution` object into the persisted state. */
esp_err_t claw_automation_store_record_last_execution(const claw_automation_execution_t *exec);
esp_err_t claw_automation_store_last_execution_json(const char *id, char **out_json);

esp_err_t claw_automation_store_save_draft(const char *draft_id,
                                           const char *draft_json,
                                           const char *instruction,
                                           const char *owner);
esp_err_t claw_automation_store_load_draft(const char *draft_id, char **out_json);
esp_err_t claw_automation_store_list_drafts_json(const char *owner, char **out_json);
esp_err_t claw_automation_store_begin_txn(const char *id, cJSON *def, const char *instruction);
esp_err_t claw_automation_store_commit_txn(const char *id);
esp_err_t claw_automation_store_add_execution_metrics(const char *exec_id, uint32_t iterations, uint32_t tool_calls, uint32_t prompt_tokens, uint32_t completion_tokens, bool usage_estimated);
esp_err_t claw_automation_store_txn_list_json(char **out_json);
esp_err_t claw_automation_store_delete_draft(const char *draft_id);
esp_err_t claw_automation_store_claim_draft(const char *draft_id);
esp_err_t claw_automation_store_release_draft(const char *draft_id);
esp_err_t claw_automation_store_prune_drafts(size_t max_drafts, int64_t now_ms);

/* ---- schedule --------------------------------------------------------- */
esp_err_t claw_automation_build_scheduler_item(const claw_automation_def_t *def,
                                               cap_scheduler_item_t *out_item);
esp_err_t claw_automation_validate_def(const claw_automation_def_t *def,
                                       const char *instruction,
                                       char *err,
                                       size_t err_size);
esp_err_t claw_automation_preview_ms(const claw_automation_def_t *def,
                                     size_t count,
                                     int64_t *out_ms,
                                     size_t *out_count);

/* ---- draft preview ---------------------------------------------------- */
/* FNV-1a approval over the exact normalized definition JSON, instruction and
 * owner. The same bytes are recomputed when the draft is displayed/confirmed. */
void claw_automation_draft_approval(const char *def_json,
                                    const char *instruction,
                                    const char *owner,
                                    char *out,
                                    size_t out_size);
/** UTF-8-safe prefix starting at @p offset; reports the aligned start. */
size_t claw_automation_text_prefix(const char *text,
                                   size_t offset,
                                   size_t max_bytes,
                                   size_t *out_start);
/** Pure structured renderer shared by the summary and review pages. */
esp_err_t claw_automation_render_draft(const claw_automation_def_t *def,
                                       const char *instruction,
                                       size_t instruction_offset,
                                       char *out,
                                       size_t out_size,
                                       claw_automation_draft_preview_t *out_preview);

/* ---- core ------------------------------------------------------------- */
esp_err_t claw_automation_sync_scheduler(const claw_automation_def_t *def);
esp_err_t claw_automation_remove_scheduler(const char *id);
/**
 * Read the scheduler side of the definition link without mutating it.
 * Returns ESP_ERR_NOT_FOUND only when the snapshot itself could not be read.
 */
esp_err_t claw_automation_link_probe(const claw_automation_def_t *def,
                                     claw_automation_link_sched_view_t *out_view);
/** Classify one present definition against its managed scheduler entry. */
claw_automation_link_state_t claw_automation_link_state_for(
    const claw_automation_def_t *def);
const char *claw_automation_state_name(claw_automation_exec_state_t state);
const char *claw_automation_type_name(claw_automation_type_t type);
