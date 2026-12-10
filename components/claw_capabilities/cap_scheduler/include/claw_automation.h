/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Automation Manager: autonomous task definitions, execution lifecycle and
 * delivery on top of the existing scheduler and event router.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "claw_automation_delivery.h"
#include "claw_automation_delivery_retry.h"
#include "claw_automation_retry.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CLAW_AUTOMATION_ID_LEN              40
#define CLAW_AUTOMATION_NAME_LEN            96
#define CLAW_AUTOMATION_DESC_LEN            192
#define CLAW_AUTOMATION_TIME_LEN            6
#define CLAW_AUTOMATION_CRON_LEN            64
#define CLAW_AUTOMATION_CAP_LEN             64
#define CLAW_AUTOMATION_INPUT_LEN           512
#define CLAW_AUTOMATION_CHAT_LEN            96
#define CLAW_AUTOMATION_TOOLS_LEN           256
#define CLAW_AUTOMATION_EXEC_ID_LEN         40
#define CLAW_AUTOMATION_INSTRUCTION_MAX     (16 * 1024)
/* Bounded, structured draft preview. The instruction is excerpted, never
 * allowed to push destination/schedule/limits/tools out of the confirmation. */
#define CLAW_AUTOMATION_DRAFT_PREVIEW_MAX   1280
/* One full-instruction review page. Still bounded well below the Telegram
 * message limit; continuation pages are requested by callback. */
#define CLAW_AUTOMATION_DRAFT_PAGE_MAX      3584
#define CLAW_AUTOMATION_DRAFT_APPROVAL_LEN  17  /* 16 hex digits + NUL */
#define CLAW_AUTOMATION_QUEUE_LEN           8
#define CLAW_AUTOMATION_HISTORY_PER_TASK    20
#define CLAW_AUTOMATION_HISTORY_TOTAL_BYTES (512 * 1024)
#define CLAW_AUTOMATION_DEFAULT_TIMEOUT_MS  300000U
#define CLAW_AUTOMATION_DEFAULT_TOKEN_BUDGET 16384U

typedef enum {
    CLAW_AUTOMATION_TYPE_REMINDER = 0,
    CLAW_AUTOMATION_TYPE_AGENT_TASK,
    CLAW_AUTOMATION_TYPE_MONITORING,
    CLAW_AUTOMATION_TYPE_CAPABILITY_TASK,
} claw_automation_type_t;

typedef enum {
    CLAW_AUTOMATION_SCHEDULE_ONCE = 0,
    CLAW_AUTOMATION_SCHEDULE_DAILY,
    CLAW_AUTOMATION_SCHEDULE_WEEKLY,
    CLAW_AUTOMATION_SCHEDULE_INTERVAL,
    CLAW_AUTOMATION_SCHEDULE_CRON,
} claw_automation_schedule_kind_t;

typedef enum {
    CLAW_AUTOMATION_POLICY_ALWAYS = 0,
    CLAW_AUTOMATION_POLICY_ON_CHANGE,
    CLAW_AUTOMATION_POLICY_ON_ERROR,
    CLAW_AUTOMATION_POLICY_NEVER,
} claw_automation_notify_policy_t;

typedef enum {
    CLAW_AUTOMATION_DELIVERY_TELEGRAM = 0,
    CLAW_AUTOMATION_DELIVERY_WEB,
    CLAW_AUTOMATION_DELIVERY_NONE,
} claw_automation_delivery_channel_t;

typedef enum {
    CLAW_AUTOMATION_MISFIRE_SKIP = 0,
    CLAW_AUTOMATION_MISFIRE_RUN_ONCE,
} claw_automation_misfire_t;

typedef enum {
    CLAW_AUTOMATION_STATE_QUEUED = 0,
    CLAW_AUTOMATION_STATE_RUNNING,
    CLAW_AUTOMATION_STATE_SUCCESS,
    CLAW_AUTOMATION_STATE_NO_CHANGES,
    CLAW_AUTOMATION_STATE_FAILED,
    CLAW_AUTOMATION_STATE_TIMEOUT,
    CLAW_AUTOMATION_STATE_CANCELLED,
    CLAW_AUTOMATION_STATE_SKIPPED,
    CLAW_AUTOMATION_STATE_INTERRUPTED,
    CLAW_AUTOMATION_STATE_DELIVERY_FAILED,
} claw_automation_exec_state_t;

typedef struct {
    char id[CLAW_AUTOMATION_ID_LEN];
    char name[CLAW_AUTOMATION_NAME_LEN];
    char description[CLAW_AUTOMATION_DESC_LEN];
    claw_automation_type_t type;
    bool enabled;
    bool paused;

    claw_automation_schedule_kind_t schedule_kind;
    int64_t at_ms;
    char time[CLAW_AUTOMATION_TIME_LEN];
    uint8_t weekdays; /* bit 0 = Sunday ... bit 6 = Saturday */
    int64_t interval_ms;
    char cron[CLAW_AUTOMATION_CRON_LEN];
    int64_t start_at_ms;
    int64_t end_at_ms;
    int max_runs;

    char capability[CLAW_AUTOMATION_CAP_LEN];
    char cap_input[CLAW_AUTOMATION_INPUT_LEN];

    claw_automation_delivery_channel_t channel;
    char chat_id[CLAW_AUTOMATION_CHAT_LEN];
    claw_automation_notify_policy_t policy;

    uint32_t timeout_ms;
    uint32_t token_budget;
    uint32_t max_output_tokens;
    uint32_t max_tool_calls;
    uint32_t max_iterations;
    uint32_t retries;

    claw_automation_misfire_t misfire;
    char compare_op[8];
    double compare_threshold;
    char compare_path[64];
    char tools_csv[CLAW_AUTOMATION_TOOLS_LEN];

    uint32_t revision;
} claw_automation_def_t;

typedef struct {
    char id[CLAW_AUTOMATION_EXEC_ID_LEN];
    char automation_id[CLAW_AUTOMATION_ID_LEN];
    char automation_name[CLAW_AUTOMATION_NAME_LEN];
    char event_id[64];
    uint32_t request_id;
    claw_automation_exec_state_t state;
    int64_t scheduled_ms;
    int64_t started_ms;
    int64_t finished_ms;
    uint32_t duration_ms;
    uint32_t iterations;
    uint32_t tool_calls;
    uint32_t prompt_tokens;
    uint32_t completion_tokens;
    bool changed;
    bool notified;
    /* Provenance for AUTO-05 recovery: false means no send started, true
     * means the `sending` journal state was durable before the transport
     * call. Legacy records have no value and fail closed on boot. */
    bool delivery_attempted;
    bool usage_estimated;
    /* Explicit Agent Core outcome accounting. For non-Agent paths (reminder,
     * direct capability) `outcome` stays UNKNOWN and `core_outcome` stays
     * zeroed; their legacy behavior is unchanged. */
    claw_automation_core_outcome_t core_outcome;
    claw_automation_attempt_outcome_t outcome;
    /* AUTO-05 journal state: pending/sending/delivered/not_sent/failed/
     * unknown/skipped/stored. See claw_automation_delivery.h. */
    char delivery[16];
    /* Stored notification metadata for the explicit bounded user retry. The
     * text is the exact prepared message, never regenerated from a newer
     * definition; the channel/chat identify the original destination. */
    char delivery_text[CLAW_AUTOMATION_DELIVERY_RETRY_TEXT_MAX];
    char delivery_channel[CLAW_AUTOMATION_DELIVERY_RETRY_CHANNEL_MAX];
    char delivery_chat_id[CLAW_AUTOMATION_CHAT_LEN];
    /** Confirmed user retries already spent on this execution (0 or 1). */
    uint8_t delivery_retries;
    char summary[512];
    char error[192];
    char hash[17];
} claw_automation_execution_t;

typedef esp_err_t (*claw_automation_delivery_fn)(const char *channel,
                                                 const char *chat_id,
                                                 const char *text,
                                                 void *user_ctx);

/**
 * Preferred delivery callback. Unlike the legacy esp_err_t callback it states
 * whether the transport proved acceptance, rejection or an ambiguous outcome.
 * Ambiguous results are persisted as `unknown` and are never retried.
 */
typedef claw_automation_delivery_transport_t (*claw_automation_delivery_ex_fn)(
    const char *channel,
    const char *chat_id,
    const char *text,
    void *user_ctx);

/** Render a draft confirmation (Telegram keyboard); returns when sent. */
typedef esp_err_t (*claw_automation_draft_ui_fn)(const char *chat_id,
                                                 const char *draft_id,
                                                 const char *summary,
                                                 void *user_ctx);

typedef struct {
    const char *root_dir; /* DATA/automations */
    claw_automation_delivery_fn delivery_fn;
    claw_automation_delivery_ex_fn delivery_ex_fn;
    void *delivery_user_ctx;
    claw_automation_draft_ui_fn draft_ui_fn;
    void *draft_ui_user_ctx;
    uint32_t worker_stack_size;
    UBaseType_t worker_priority;
    BaseType_t worker_core;
} claw_automation_config_t;

esp_err_t claw_automation_init(const claw_automation_config_t *config);
esp_err_t claw_automation_start(void);
esp_err_t claw_automation_stop(void);
/** Register the `automation_*` capability group (safe before init). */
esp_err_t claw_automation_register_group(void);

void claw_automation_set_delivery_fn(claw_automation_delivery_fn fn, void *user_ctx);
void claw_automation_set_delivery_ex_fn(claw_automation_delivery_ex_fn fn,
                                        void *user_ctx);
void claw_automation_set_draft_ui_fn(claw_automation_draft_ui_fn fn, void *user_ctx);

/** Render definitions (without instructions) as a JSON array. */
esp_err_t claw_automation_list_json(size_t offset, size_t limit, const char *query,
                                    char **out_json);
/** Render one definition; includes the instruction when requested. */
esp_err_t claw_automation_get_json(const char *id, bool with_instruction, char **out_json);
esp_err_t claw_automation_create(const claw_automation_def_t *def,
                                 const char *instruction,
                                 char *out_id,
                                 size_t out_id_size);
esp_err_t claw_automation_update(const char *id,
                                 const claw_automation_def_t *def,
                                 const char *instruction,
                                 uint32_t expected_revision);
esp_err_t claw_automation_remove(const char *id);
esp_err_t claw_automation_set_enabled(const char *id, bool enabled);
esp_err_t claw_automation_pause(const char *id);
esp_err_t claw_automation_resume(const char *id);

/** Queue an immediate execution; returns its execution id without waiting. */
esp_err_t claw_automation_run_now(const char *id, char *out_exec_id, size_t out_size);
esp_err_t claw_automation_cancel(const char *exec_id);

/**
 * Explicit, confirmed retry of the latest terminal execution's notification.
 *
 * The stored result text, channel and destination are reused; the Agent is
 * never re-run and the execution record is never replayed or advanced. At most
 * one user retry is allowed per terminal execution. Only delivery states
 * `not_sent` (pre-send provenance) and `failed` (definitively rejected) are
 * eligible; `unknown`, `sending`, `delivered`, `stored`, `skipped` and
 * `pending` are refused. The new `sending` provenance is persisted before the
 * transport call, and a missing/ambiguous outcome is never retried again.
 * Only the authenticated Web administrator endpoint calls this function; it is
 * deliberately not registered as a capability, so no Agent/Lua path exists.
 *
 * @param expected_exec_id optional execution the user saw; a mismatch reports
 *        `expired/superseded` instead of retrying a newer record.
 */
esp_err_t claw_automation_retry_latest_delivery(
    const char *automation_id,
    const char *expected_exec_id,
    bool confirmed,
    claw_automation_delivery_retry_result_t *out_result);

esp_err_t claw_automation_history_json(const char *automation_id,
                                       size_t offset,
                                       size_t limit,
                                       char **out_json);
esp_err_t claw_automation_execution_json(const char *exec_id, char **out_json);

/** Preview the next @p count fire times for a definition (no storage change). */
esp_err_t claw_automation_preview_json(const claw_automation_def_t *def,
                                       size_t count,
                                       char **out_json);

/** Aggregated counters for the Automations page header and settings tab. */
esp_err_t claw_automation_summary_json(char **out_json);
/** Live worker state: the active execution and the queued automation ids. */
esp_err_t claw_automation_runtime_json(char **out_json);
/** Compact last-execution snapshot stored with the automation state. */
esp_err_t claw_automation_last_execution_json(const char *id, char **out_json);
size_t claw_automation_queue_depth(void);

/** Called by the `automation_dispatch` capability (event router action). */
esp_err_t claw_automation_dispatch(const char *automation_id, const char *event_id);

/* Natural-language draft flow (used by the `automation_draft` capability).
 * When out_summary is supplied its buffer must be at least
 * CLAW_AUTOMATION_DRAFT_PREVIEW_MAX bytes; the structured preview always starts
 * with destination, schedule, limits and tools. */
esp_err_t claw_automation_create_draft(const char *draft_json,
                                       const char *instruction,
                                       const char *owner,
                                       char *out_draft_id,
                                       size_t out_draft_id_size,
                                       char *out_summary,
                                       size_t out_summary_size);

/** Bounded preview/page metadata. `approval` binds the displayed content. */
typedef struct {
    char approval[CLAW_AUTOMATION_DRAFT_APPROVAL_LEN];
    size_t instruction_len;
    size_t instruction_offset; /* UTF-8 aligned start actually rendered */
    size_t instruction_bytes;  /* instruction bytes included in this page */
    size_t next_offset;        /* non-zero only when more remains */
    bool instruction_truncated;
} claw_automation_draft_preview_t;

/**
 * Render a draft preview/page after verifying its owner, expiry and the
 * stored approval digest for the exact normalized definition + instruction.
 * Material fields are always rendered before the instruction excerpt.
 * @param instruction_offset byte offset requested by a review callback.
 */
esp_err_t claw_automation_draft_page(const char *draft_id,
                                     const char *owner,
                                     size_t instruction_offset,
                                     char *out_text,
                                     size_t out_text_size,
                                     claw_automation_draft_preview_t *out_preview);

esp_err_t claw_automation_confirm_draft(const char *draft_id,
                                        const char *owner,
                                        char *out_id,
                                        size_t out_id_size);
/** Confirm only when the caller still holds the approval shown in the preview. */
esp_err_t claw_automation_confirm_draft_bound(const char *draft_id,
                                              const char *owner,
                                              const char *approval,
                                              char *out_id,
                                              size_t out_id_size);
esp_err_t claw_automation_discard_draft(const char *draft_id, const char *owner);
esp_err_t claw_automation_get_draft(const char *draft_id, char **out_json);
esp_err_t claw_automation_list_drafts_json(const char *owner, char **out_json);

/** Convert a definition to/from JSON (used by the HTTP API and drafts). */
esp_err_t claw_automation_def_from_json(cJSON *root, claw_automation_def_t *out);
cJSON *claw_automation_def_to_json(const claw_automation_def_t *def);

#ifdef __cplusplus
}
#endif
