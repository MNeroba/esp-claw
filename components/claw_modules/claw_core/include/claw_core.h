/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include "claw_llm_registry.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CLAW_CORE_RESPONSE_STATUS_OK = 0,
    CLAW_CORE_RESPONSE_STATUS_ERROR = 1,
} claw_core_response_status_t;

typedef enum {
    CLAW_CORE_COMPLETION_DONE = 0,
} claw_core_completion_type_t;

#define CLAW_CORE_ACTIVE_SESSION_ID_SIZE 128
#define CLAW_CORE_CURRENT_TOOL_NAME_SIZE  48
#define CLAW_CORE_MODEL_NAME_SIZE         64

typedef enum {
    CLAW_CORE_AGENT_LOOP_PHASE_IDLE = 0,
    CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_BUILD_ITERATION_CONTEXT,
    CLAW_CORE_AGENT_LOOP_PHASE_BUILDING_ITERATION_CONTEXT,
    CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_LLM_HTTP,
    CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP,
    CLAW_CORE_AGENT_LOOP_PHASE_AFTER_LLM_BEFORE_TOOL,
    CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL,
    CLAW_CORE_AGENT_LOOP_PHASE_FINALIZING,
} claw_core_agent_loop_phase_t;

typedef struct {
    claw_core_agent_loop_phase_t phase;
    uint32_t active_sessions;
    uint32_t queue_depth;
    uint64_t messages_received;
    uint64_t tool_calls;
    uint64_t successful_runs;
    uint64_t failed_runs;
    bool last_run_failed;
    /** Run currently owned by the loop; 0 when idle. Safe for exact cancellation. */
    uint32_t active_request_id;
    /** Session of the request currently owned by the agent loop. */
    char active_session_id[CLAW_CORE_ACTIVE_SESSION_ID_SIZE];
    /** Capability name being executed while phase is RUNNING_TOOL. */
    char current_tool[CLAW_CORE_CURRENT_TOOL_NAME_SIZE];
    /** Model id of the active LLM configuration (never a secret). */
    char model[CLAW_CORE_MODEL_NAME_SIZE];
    /** True when the active endpoint/model accepts image input. */
    bool supports_vision;
    /** Completed tool rounds in the in-flight request. */
    uint32_t active_iterations;
    /** Tool calls issued by the in-flight request. */
    uint32_t active_tool_calls;
} claw_core_diagnostics_t;

#define CLAW_CORE_REQUEST_FLAG_PUBLISH_OUT_MESSAGE (1U << 0)
#define CLAW_CORE_REQUEST_FLAG_SKIP_RESPONSE_QUEUE (1U << 1)
#define CLAW_CORE_REQUEST_FLAG_PUBLISH_STAGE_MESSAGE  (1U << 3)

#define CLAW_CORE_CONTEXT_PROVIDER_FLAG_REQUEST_START_ONLY (1U << 0)

typedef struct claw_core_state *claw_core_handle_t;

typedef struct {
    uint32_t request_id;
    uint32_t flags;
    const char *session_id;
    const char *user_text;
    const char *source_channel;
    const char *source_chat_id;
    const char *source_sender_id;
    const char *source_message_id;
    const char *source_cap;
    const char *target_channel;
    const char *target_chat_id;
    /* 0 disables the corresponding limit. Enforced between LLM rounds. */
    uint32_t token_budget;
    uint32_t max_output_tokens;
    uint32_t max_iterations;
    uint32_t max_tool_calls;
    /* Trusted Web Chat ingress only: {"prompt": "...", "paths": [absolute paths]}.
     * Cloned by the request queue. Never persisted as a Base64/user message. */
    const char *image_input_json;
} claw_core_request_t;

typedef enum {
    /** The message starts a new run, immediately or after an older run. */
    CLAW_CORE_MESSAGE_QUEUED_NEW_RUN = 0,
    /** The message was appended to the inbox of the active run. */
    CLAW_CORE_MESSAGE_APPENDED_TO_RUN,
} claw_core_message_disposition_t;

typedef struct {
    claw_core_message_disposition_t disposition;
    /** Run that owns the message. This can differ from request.request_id. */
    uint32_t run_id;
} claw_core_message_receipt_t;

typedef enum {
    CLAW_CORE_CONTEXT_RECORD_USER = 1,
    CLAW_CORE_CONTEXT_RECORD_ASSISTANT_FINAL = 2,
    CLAW_CORE_CONTEXT_RECORD_ASSISTANT_TOOL = 3,
    CLAW_CORE_CONTEXT_RECORD_TOOL_RESULT = 4,
} claw_core_context_record_type_t;

typedef struct {
    claw_core_context_record_type_t type;
    const char *message_json;
    const char *text;
} claw_core_context_record_t;

typedef struct {
    const char *session_id;
    const claw_core_request_t *request;
    const claw_core_context_record_t *records;
    size_t record_count;
    bool turn_completed;
    /* False for failure traces, cancellation and incomplete final answers. */
    bool turn_successful;
} claw_core_context_persist_batch_t;

typedef esp_err_t (*claw_core_persist_context_fn)(
    const claw_core_context_persist_batch_t *batch,
    void *user_ctx);

typedef esp_err_t (*claw_core_request_start_fn)(const claw_core_request_t *request,
                                                void *user_ctx);

typedef esp_err_t (*claw_core_request_gate_fn)(const claw_core_request_t *request,
                                               char *reject_message,
                                               size_t reject_message_size,
                                               void *user_ctx);

typedef esp_err_t (*claw_core_stage_note_fn)(const claw_core_request_t *request,
                                             char **out_note,
                                             void *user_ctx);

typedef struct claw_core_response claw_core_response_t;

typedef enum {
    CLAW_CORE_CONTEXT_KIND_SYSTEM_PROMPT = 0,
    CLAW_CORE_CONTEXT_KIND_MESSAGES = 1,
    CLAW_CORE_CONTEXT_KIND_TOOLS = 2,
} claw_core_context_kind_t;

typedef struct {
    claw_core_context_kind_t kind;
    char *content;
} claw_core_context_t;

typedef esp_err_t (*claw_core_context_provider_collect_fn)(
    const claw_core_request_t *request,
    claw_core_context_t *out_context,
    void *user_ctx);

typedef struct {
    const char *name;
    claw_core_context_provider_collect_fn collect;
    void *user_ctx;
    uint32_t flags;
} claw_core_context_provider_t;

typedef esp_err_t (*claw_core_call_cap_fn)(const char *cap_name,
                                           const char *input_json,
                                           const claw_core_request_t *request,
                                           char **out_output,
                                           void *user_ctx);

typedef struct {
    uint32_t instance_id;
    const char *api_key;
    const char *backend_type;
    /** NULL or empty selects the built-in static endpoint provider. */
    const char *endpoint_provider;
    const char *model;
    const char *base_url;
    const char *auth_type;
    const char *max_tokens_field;
    const char *reasoning_effort;
    uint32_t timeout_ms;
    uint32_t max_tokens;
    uint32_t context_target_tokens; /* Estimated input + output; 0 disables the optional guard. */
    size_t image_max_bytes;
    bool supports_tools;
    bool supports_vision;
    bool image_remote_url_only;
    const char *system_prompt;
    claw_core_persist_context_fn persist_context;
    void *persist_context_user_ctx;
    claw_core_request_gate_fn request_gate;
    void *request_gate_user_ctx;
    claw_core_request_start_fn on_request_start;
    void *on_request_start_user_ctx;
    claw_core_stage_note_fn collect_stage_note;
    void *collect_stage_note_user_ctx;
    claw_core_call_cap_fn call_cap;
    void *cap_user_ctx;
    uint32_t task_stack_size;
    UBaseType_t task_priority;
    BaseType_t task_core;
    uint32_t max_tool_iterations;
    uint32_t request_queue_len;
    /** Maximum completed responses retained for retrieval; 0 uses the default.
     *  Responses beyond this bound make response push fail explicitly rather
     *  than growing memory without limit. */
    uint32_t response_queue_len;
    size_t max_context_providers;
} claw_core_config_t;

struct claw_core_response {
    uint32_t request_id;
    claw_core_response_status_t status;
    claw_core_completion_type_t completion_type;
    /** Final text is useful but the model output was truncated/cancelled.
     *  Interactive clients may show it; automation must not count it as a
     *  completed task. */
    bool incomplete;
    char *target_channel;
    char *target_chat_id;
    char *text;
    char *error_message;
    /* Run accounting for background/automation clients. */
    uint32_t iterations;
    uint32_t tool_calls;
    uint32_t prompt_tokens;
    uint32_t completion_tokens;
    bool usage_estimated;
    /* Truthful side-effect accounting for retry/automation clients. A
     * capability can complete an external action even when its result cannot
     * be attached, serialized or persisted afterwards. */
    /** Capability dispatch attempts, not merely tool calls requested by the
     *  model. Non-zero means retrying the whole run could repeat an effect;
     *  non-idempotent capabilities must not be replayed automatically. */
    uint32_t tool_calls_dispatched;
    /** At least one dispatched capability has no fully built and persisted
     *  tool result. The effect happened or may have happened: never report it
     *  as "not executed" and do not retry it automatically. */
    bool tool_effects_uncertain;
    /** All user messages, completed tool rounds and the final answer were
     *  saved by the configured context persistence callback. */
    bool context_persisted;
};

typedef struct {
    uint32_t request_id;
    const char *session_id;            /* may be NULL */
    const char *final_text;            /* may be NULL or empty */
    const char *context_providers_csv; /* providers that injected non-empty content */
    const char *tool_calls_csv;        /* tool calls invoked across all rounds */
    /** All user messages consumed by this run, every completed tool round and
     *  the final answer were saved. False when any part of the history is
     *  known to be missing. */
    bool context_persisted;
} claw_core_completion_summary_t;

typedef void (*claw_core_completion_observer_fn)(const claw_core_completion_summary_t *summary,
                                                 void *user_ctx);

esp_err_t claw_core_create(const claw_core_config_t *config, claw_core_handle_t *out_core);
/**
 * Start the worker task.
 *
 * A handle is started at most once. Stop is terminal: once a stop has been
 * requested (including a stop that timed out) start returns
 * ESP_ERR_INVALID_STATE instead of creating a worker that would immediately
 * exit. Callers that need a new run create a new handle instead.
 */
esp_err_t claw_core_start(claw_core_handle_t core);
/**
 * Cooperatively stop the worker and wait for its termination acknowledgement.
 *
 * `timeout_ms` 0 uses the default bounded wait. On ESP_ERR_TIMEOUT the worker
 * has not confirmed termination: the handle, its task and every owned queue,
 * response and pending-run allocation are retained. The caller must not create
 * or start a replacement for this handle and must retry stop/destroy after the
 * worker becomes quiescent.
 */
esp_err_t claw_core_stop(claw_core_handle_t core, uint32_t timeout_ms);
/**
 * Stop (if started) and destroy a core handle.
 *
 * On ESP_OK the handle is consumed and every owned allocation - request items,
 * response mail-box entries, pending-run nodes, run-inbox text, attachment
 * pins of queued image requests, context providers, LLM runtime/config and all
 * queues/locks/event groups - is released exactly once.
 *
 * The call is all-or-nothing: if a stop times out, or an active response reader
 * has not left the receive path after the bounded wait, the handle is retained
 * with all owned state intact and the caller must retry after quiescence.
 * The owning caller must serialize lifecycle calls: destroy must not race with
 * new ingress, new response readers or another stop/destroy call.
 */
esp_err_t claw_core_destroy(claw_core_handle_t core);
esp_err_t claw_core_update_llm_config(claw_core_handle_t core,
                                      const claw_core_config_t *config);
esp_err_t claw_core_add_context_provider(claw_core_handle_t core,
                                         const claw_core_context_provider_t *provider);
esp_err_t claw_core_add_completion_observer(claw_core_handle_t core,
                                            claw_core_completion_observer_fn observer,
                                            void *user_ctx);
esp_err_t claw_core_publish_stage_text(const claw_core_request_t *request, const char *text);
/** Queue an explicitly independent Agent run. */
esp_err_t claw_core_start_run(claw_core_handle_t core,
                              const claw_core_request_t *request,
                              uint32_t timeout_ms);
/**
 * Deliver a conversation message.
 *
 * A message for the session currently owned by an inbox-accepting run is put in
 * that run's inbox. Otherwise it starts a new run. Callers therefore never
 * need a separate submit/append decision or a racy active-state query.
 */
esp_err_t claw_core_post_message(claw_core_handle_t core,
                                 const claw_core_request_t *request,
                                 uint32_t timeout_ms,
                                 claw_core_message_receipt_t *out_receipt);
/* Returns idle, queued or running; includes requests not yet picked by the worker. */
const char *claw_core_session_state(claw_core_handle_t core, const char *session_id);
esp_err_t claw_core_cancel_request(claw_core_handle_t core, uint32_t request_id);
/** Cancel the in-flight request only when it belongs to the given session. */
esp_err_t claw_core_cancel_session(claw_core_handle_t core, const char *session_id);
claw_core_agent_loop_phase_t claw_core_get_agent_loop_phase(claw_core_handle_t core);
/** Copy low-cost runtime counters; returns ESP_ERR_TIMEOUT if the state lock is busy. */
esp_err_t claw_core_get_diagnostics(claw_core_handle_t core, claw_core_diagnostics_t *out_snapshot);
/** Generate a short session title from the first user text. */
esp_err_t claw_core_generate_session_title(claw_core_handle_t core,
                                           const char *session_id,
                                           const char *user_text,
                                           char *out_title,
                                           size_t out_size);
esp_err_t claw_core_receive(claw_core_handle_t core,
                            claw_core_response_t *response,
                            uint32_t timeout_ms);
esp_err_t claw_core_receive_for(claw_core_handle_t core,
                                uint32_t request_id,
                                claw_core_response_t *response,
                                uint32_t timeout_ms);
void claw_core_response_free(claw_core_response_t *response);

#ifdef __cplusplus
}
#endif
