/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_core_internal.h"
#include "claw_task.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "llm/claw_llm_http_transport.h"
#include "llm/claw_llm_profile.h"

static const char *TAG = "claw_core";

/** A tool call is executable only when it names a capability, carries a
 *  non-empty call id and syntactically valid JSON arguments. Parsing here
 *  (once) also protects the executor from truncated tool calls and prevents
 *  dispatching a capability whose result message could not reference its id. */
static bool tool_call_is_valid(const claw_llm_tool_call_t *tool_call)
{
    cJSON *arguments;

    if (!tool_call || !tool_call->id || !tool_call->id[0] ||
            !tool_call->name || !tool_call->name[0] ||
            !tool_call->arguments_json || !tool_call->arguments_json[0]) {
        return false;
    }
    arguments = cJSON_Parse(tool_call->arguments_json);
    if (!arguments) {
        return false;
    }
    cJSON_Delete(arguments);
    return true;
}

/* Bounded, allocation-free estimate of the next request's textual context.
 * Counts actual strings (including tool arguments/results) rather than a fixed
 * per-message amount. The cap prevents pathological inputs from dominating. */
static uint32_t estimate_json_chars(const cJSON *node, uint32_t cap)
{
    uint32_t chars = 8;

    if (!node || cap <= chars) {
        return 0;
    }
    if (cJSON_IsString(node) && node->valuestring) {
        size_t len = strlen(node->valuestring);

        if (len > cap - chars) {
            len = cap - chars;
        }
        chars += (uint32_t)len;
    } else if (cJSON_IsObject(node) || cJSON_IsArray(node)) {
        const cJSON *child = NULL;

        cJSON_ArrayForEach(child, node) {
            if (chars >= cap) {
                break;
            }
            uint32_t part = estimate_json_chars(child, cap - chars);

            chars += part;
        }
    }
    return chars > cap ? cap : chars;
}

static bool tool_calls_are_valid(const claw_llm_response_t *response)
{
    size_t i;

    for (i = 0; i < response->tool_call_count; i++) {
        if (!tool_call_is_valid(&response->tool_calls[i])) {
            return false;
        }
    }
    return true;
}

/** Remove messages appended by a failed tool round. The assistant tool-call
 *  message is rolled back together with its partial results so no malformed
 *  tool sequence can reach another LLM request. */
static void rollback_runtime_messages(cJSON *runtime_messages, size_t keep)
{
    int count;

    if (!runtime_messages || !cJSON_IsArray(runtime_messages)) {
        return;
    }
    while ((count = cJSON_GetArraySize(runtime_messages)) > (int)keep) {
        cJSON *item = cJSON_DetachItemFromArray(runtime_messages, count - 1);

        if (!item) {
            break;
        }
        cJSON_Delete(item);
    }
}

/** Build the owned error text for a failed tool round. A round that already
 *  entered a capability keeps that fact visible: losing it would let a caller
 *  or a retry treat a possible side effect as "nothing ran". */
static char *build_tool_round_failure_message(esp_err_t err, uint32_t dispatched)
{
    char *message = NULL;

    if (dispatched > 0) {
        message = claw_utils_string_dup_printf(
                      "%s (%" PRIu32
                      " capability call(s) were dispatched; their results were not recorded)",
                      esp_err_to_name(err), dispatched);
    }
    if (!message) {
        message = claw_utils_string_dup(esp_err_to_name(err));
    }
    return message;
}

/** Execute one tool round and update the per-request evidence tally.
 *  `out_error_message` always receives an owned description on failure; it
 *  never reports a dispatched capability as if nothing ran. */
esp_err_t claw_core_tool_round_run(claw_core_state_t *core,
                                   const claw_core_request_t *request,
                                   const claw_core_llm_response_t *llm_response,
                                   cJSON *runtime_messages,
                                   char *tool_summary,
                                   size_t tool_summary_size,
                                   claw_core_tool_round_tally_t *tally,
                                   char **out_error_message)
{
    claw_core_tool_round_outcome_t outcome = {0};
    const char *assistant_tool_message_json;
    size_t runtime_messages_before_round;
    char *tool_results_json = NULL;
    esp_err_t err;

    if (out_error_message) {
        *out_error_message = NULL;
    }
    if (!core || !request || !llm_response || !runtime_messages || !tally ||
            !cJSON_IsArray(runtime_messages)) {
        return ESP_ERR_INVALID_ARG;
    }

    runtime_messages_before_round = (size_t)cJSON_GetArraySize(runtime_messages);
    assistant_tool_message_json = llm_response->raw_message_json;
    err = claw_core_append_assistant_tool_calls(runtime_messages, llm_response);
    if (err != ESP_OK) {
        /* Nothing was dispatched, so the plain error name is truthful. */
        if (out_error_message) {
            *out_error_message = claw_utils_string_dup(esp_err_to_name(err));
        }
        return err;
    }

    err = claw_core_append_tool_results_messages(core,
                                                 runtime_messages,
                                                 llm_response,
                                                 request,
                                                 tool_summary,
                                                 tool_summary_size,
                                                 &tool_results_json,
                                                 &outcome);
    if (UINT32_MAX - tally->dispatched < outcome.dispatched) {
        tally->dispatched = UINT32_MAX;
    } else {
        tally->dispatched += outcome.dispatched;
    }
    if (outcome.incomplete) {
        tally->effects_uncertain = true;
    }

    if (err != ESP_OK) {
        /* Roll back the assistant call and any partial result messages, but
         * keep the dispatch evidence in the tally and the error text. */
        rollback_runtime_messages(runtime_messages, runtime_messages_before_round);
        if (out_error_message) {
            *out_error_message = build_tool_round_failure_message(err, outcome.dispatched);
        }
        return err;
    }

    if (tool_results_json && tool_results_json[0]) {
        esp_err_t persist_err = claw_core_persist_context_tool_round_if_configured(
                                    core,
                                    request,
                                    assistant_tool_message_json,
                                    tool_results_json);

        if (persist_err != ESP_OK) {
            /* The in-memory round can continue, but the stored history is now
             * incomplete: never publish a successful persistence flag and
             * never encourage a history-driven replay. */
            tally->rounds_persisted = false;
            tally->effects_uncertain = true;
            ESP_LOGW(TAG,
                     "persist_context_tool_round failed for request=%" PRIu32 ": %s",
                     request->request_id,
                     esp_err_to_name(persist_err));
        }
    } else if (outcome.dispatched > 0) {
        /* A dispatched round without serialized results cannot be persisted
         * or replayed safely. */
        tally->rounds_persisted = false;
        tally->effects_uncertain = true;
        ESP_LOGW(TAG,
                 "tool round for request=%" PRIu32
                 " produced no persistable result JSON",
                 request->request_id);
    }
    if (tool_results_json) {
        cJSON_free(tool_results_json);
    }
    return ESP_OK;
}

/** Replace a cancelled run's error text with truthful side-effect accounting.
 *  A generic transport/cancellation error must not hide capabilities that
 *  already ran; their effects are either recorded or explicitly uncertain. */
static void set_cancel_outcome_message(claw_core_response_t *response,
                                       const claw_core_tool_round_tally_t *tally)
{
    char *message = NULL;

    if (!response || !tally) {
        return;
    }
    if (tally->dispatched > 0) {
        message = claw_utils_string_dup_printf(
                      "request cancelled after %" PRIu32 " capability call(s) were dispatched; %s",
                      tally->dispatched,
                      tally->effects_uncertain
                      ? "their effects are uncertain and must not be replayed automatically"
                      : "their results were recorded");
    }
    if (!message) {
        message = claw_utils_string_dup("request cancelled");
    }
    free(response->error_message);
    response->error_message = message;
}

/** Publish the acquired per-request tool evidence on the response. This is the
 *  only place a caller learns whether a retry could replay an effect. */
static void apply_tool_round_outcome(claw_core_response_t *response,
                                     const claw_core_tool_round_tally_t *tally,
                                     bool context_persisted)
{
    if (!response || !tally) {
        return;
    }
    response->tool_calls_dispatched = tally->dispatched;
    response->tool_effects_uncertain = tally->effects_uncertain;
    response->context_persisted = context_persisted;
}

static esp_err_t drain_run_inbox(claw_core_state_t *core,
                                 const claw_core_request_item_t *request,
                                 const char *timing_point,
                                 cJSON **runtime_messages,
                                 bool *out_drained,
                                 bool *context_persisted)
{
    char *texts[CLAW_CORE_RUN_INBOX_CAPACITY] = {0};
    const char *persist_texts[CLAW_CORE_RUN_INBOX_CAPACITY] = {0};
    size_t text_count = 0;
    size_t i;
    bool persisted = false;
    esp_err_t err;

    if (out_drained) {
        *out_drained = false;
    }
    if (!core || !request || !runtime_messages || !out_drained || !context_persisted) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!claw_core_ingress_drain_run_inbox(core,
                                           request->view.session_id,
                                           texts,
                                           CLAW_CORE_RUN_INBOX_CAPACITY,
                                           &text_count)) {
        return ESP_OK;
    }
    claw_core_control_clear_run_inbox_abort(core, request->view.request_id);

    for (i = 0; i < text_count; i++) {
        persist_texts[i] = texts[i];
    }

    err = claw_core_persist_context_user_messages_if_configured(core,
                                                                &request->view,
                                                                persist_texts,
                                                                text_count,
                                                                &persisted);
    if (err != ESP_OK) {
        claw_core_log_context_persist_failure(&request->view,
                                              "persist_context_run_inbox",
                                              err);
        persisted = false;
    }
    if (!persisted) *context_persisted = false;
    ESP_LOGI(TAG,
             "run_inbox_drained request=%" PRIu32 " timing=%s count=%u persisted=%s",
             request->view.request_id,
             timing_point ? timing_point : "unknown",
             (unsigned)text_count,
             persisted ? "true" : "false");

    if (!*runtime_messages) {
        *runtime_messages = cJSON_CreateArray();
        if (!*runtime_messages) {
            err = ESP_ERR_NO_MEM;
            goto cleanup;
        }
    }

    for (i = 0; i < text_count; i++) {
        err = claw_core_append_user_message(*runtime_messages, texts[i]);
        if (err != ESP_OK) {
            goto cleanup;
        }
    }
    *out_drained = true;
    err = ESP_OK;

cleanup:
    for (i = 0; i < text_count; i++) {
        free(texts[i]);
    }
    return err;
}

void claw_core_agent_loop_task(void *arg)
{
    claw_core_state_t *core = (claw_core_state_t *)arg;

    if (!core) {
        ESP_LOGE(TAG, "agent_loop_task started without core state");
        vTaskDelete(NULL);
        return;
    }

    while (!core->stop_requested) {
        claw_core_request_item_t request = {0};
        claw_core_response_item_t response = {0};
        claw_core_cached_context_t *request_start_contexts = NULL;
        size_t request_start_context_count = 0;
        cJSON *runtime_messages = NULL;
        cJSON *image_input = NULL;
        cJSON *messages = NULL;
        char *system_prompt = NULL;
        char *tools_json = NULL;
        char tool_summary[CLAW_CORE_TOOL_SUMMARY_MAX_LEN] = {0};
        claw_core_llm_response_t llm_response = {0};
        uint32_t iteration = 0;
        esp_err_t err = ESP_OK;
        char obs_providers_csv[CLAW_CORE_OBS_CSV_MAX] = {0};
        char obs_tool_calls_csv[CLAW_CORE_OBS_CSV_MAX] = {0};
        bool original_user_persisted = false;
        bool context_persisted = false;
        bool run_context_persisted = false;
        bool inject_active_user = true;
        bool llm_incomplete = false;
        /* Accumulated side-effect evidence for this request. Starts as a
         * successful empty history; every completed round may only lower it. */
        claw_core_tool_round_tally_t tool_round_tally = {
            .dispatched = 0,
            .effects_uncertain = false,
            .rounds_persisted = true,
        };

        if (xQueueReceive(core->request_queue, &request, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (core->stop_requested) {
            claw_core_release_image_pins(request.owned_image_input_json);
            claw_core_free_request_item(&request);
            break;
        }

        if (xSemaphoreTake(core->inflight_lock, portMAX_DELAY) == pdTRUE) {
            core->inflight_request_id = request.view.request_id;
            if (request.view.session_id && request.view.session_id[0]) {
                strlcpy(core->inflight_session_id,
                        request.view.session_id,
                        sizeof(core->inflight_session_id));
            } else {
                core->inflight_session_id[0] = '\0';
            }
            core->agent_loop_phase = CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_BUILD_ITERATION_CONTEXT;
            core->inflight_abort = false;
            core->inflight_abort_reason = CLAW_CORE_CONTROL_ABORT_REASON_NONE;
            core->diagnostics_active_iterations = 0;
            core->diagnostics_active_tool_calls = 0;
            claw_core_ingress_clear_run_inbox_locked(core);
            xSemaphoreGive(core->inflight_lock);
        }
        response.view.request_id = request.view.request_id;
        response.view.status = CLAW_CORE_RESPONSE_STATUS_ERROR;
        response.view.completion_type = CLAW_CORE_COMPLETION_DONE;
        response.view.target_channel = claw_utils_string_dup(request.view.target_channel);
        response.view.target_chat_id = claw_utils_string_dup(request.view.target_chat_id);
        if ((request.view.target_channel && request.view.target_channel[0] &&
                !response.view.target_channel) ||
                (request.view.target_chat_id && request.view.target_chat_id[0] &&
                 !response.view.target_chat_id)) {
            response.view.error_message = claw_utils_string_dup("Failed to allocate response target");
            goto finish_request;
        }
        {
            char llm_unavailable_message[192] = {0};

            if (!claw_core_llm_config_ready(core,
                                           llm_unavailable_message,
                                           sizeof(llm_unavailable_message))) {
                response.view.status = CLAW_CORE_RESPONSE_STATUS_OK;
                response.view.text = claw_utils_string_dup(llm_unavailable_message);
                if (!response.view.text) {
                    response.view.status = CLAW_CORE_RESPONSE_STATUS_ERROR;
                    response.view.error_message = claw_utils_string_dup("Failed to allocate LLM config message");
                    err = ESP_ERR_NO_MEM;
                } else {
                    err = ESP_OK;
                }
                goto finish_request;
            }
        }
        if (core->request_gate) {
            char reject_message[192] = {0};
            esp_err_t gate_err = core->request_gate(&request.view,
                                                    reject_message,
                                                    sizeof(reject_message),
                                                    core->request_gate_user_ctx);
            if (gate_err != ESP_OK) {
                if (reject_message[0]) {
                    response.view.status = CLAW_CORE_RESPONSE_STATUS_OK;
                    response.view.text = claw_utils_string_dup(reject_message);
                    if (!response.view.text) {
                        response.view.status = CLAW_CORE_RESPONSE_STATUS_ERROR;
                        response.view.error_message = claw_utils_string_dup("Failed to allocate reject message");
                        err = ESP_ERR_NO_MEM;
                    } else {
                        err = ESP_OK;
                    }
                } else {
                    response.view.error_message = claw_utils_string_dup(esp_err_to_name(gate_err));
                    err = gate_err;
                }
                goto finish_request;
            }
        }
        if (core->on_request_start) {
            err = core->on_request_start(&request.view, core->on_request_start_user_ctx);
            if (err != ESP_OK) {
                ESP_LOGW(TAG,
                         "request_start request=%" PRIu32 " failed: %s",
                         request.view.request_id,
                         esp_err_to_name(err));
            }
        }

        {
            const char *user_texts[1] = {request.view.user_text};
            esp_err_t persist_err = claw_core_persist_context_user_messages_if_configured(
                                        core,
                                        &request.view,
                                        user_texts,
                                        1,
                                        &original_user_persisted);

            claw_core_log_context_persist_failure(&request.view,
                                                  "persist_context_user",
                                                  persist_err);
            context_persisted = original_user_persisted;
        }

        runtime_messages = cJSON_CreateArray();
        if (!runtime_messages) {
            response.view.error_message = claw_utils_string_dup("Failed to allocate runtime messages");
            goto finish_request;
        }

        if (request.view.image_input_json) {
            image_input = cJSON_Parse(request.view.image_input_json);
            if (!cJSON_IsObject(image_input)) {
                response.view.error_message = claw_utils_string_dup("Invalid image attachment metadata");
                err = ESP_ERR_INVALID_ARG;
                goto finish_request;
            }
        }

        err = claw_core_collect_request_start_only_contexts(core,
                                                            &request,
                                                            &request_start_contexts,
                                                            &request_start_context_count);
        if (err != ESP_OK) {
            response.view.error_message = claw_utils_string_dup(esp_err_to_name(err));
            goto finish_request;
        }
        if (original_user_persisted &&
                claw_core_cached_contexts_have_messages(request_start_contexts, request_start_context_count)) {
            inject_active_user = false;
        }

        while (true) {
            claw_core_llm_response_free(&llm_response);
            llm_incomplete = false;
            free(system_prompt);
            free(tools_json);
            cJSON_Delete(messages);
            system_prompt = NULL;
            tools_json = NULL;
            messages = NULL;

            claw_core_control_set_phase(core, CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_BUILD_ITERATION_CONTEXT);
            if (xSemaphoreTake(core->inflight_lock, portMAX_DELAY) == pdTRUE) {
                core->diagnostics_active_iterations = iteration + 1;
                xSemaphoreGive(core->inflight_lock);
            }
            {
                bool drained = false;

                err = drain_run_inbox(core,
                                                     &request,
                                                     "before_build_iteration_context",
                                                     &runtime_messages,
                                                     &drained,
                                                     &context_persisted);
                if (err != ESP_OK) {
                    response.view.error_message = claw_utils_string_dup(esp_err_to_name(err));
                    goto finish_request;
                }
                if (drained) {
                    continue;
                }
            }

            claw_core_control_set_phase(core, CLAW_CORE_AGENT_LOOP_PHASE_BUILDING_ITERATION_CONTEXT);
            err = claw_core_build_iteration_context(core,
                                                    &request,
                                                    runtime_messages,
                                                    request_start_contexts,
                                                    request_start_context_count,
                                                    inject_active_user,
                                                    &system_prompt,
                                                    &messages,
                                                    &tools_json,
                                                    obs_providers_csv,
                                                    sizeof(obs_providers_csv));
            if (err != ESP_OK) {
                response.view.error_message = claw_utils_string_dup(esp_err_to_name(err));
                goto finish_request;
            }

            claw_core_control_set_phase(core, CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_LLM_HTTP);
            {
                bool drained = false;

                err = drain_run_inbox(core,
                                                     &request,
                                                     "before_llm_http",
                                                     &runtime_messages,
                                                     &drained,
                                                     &context_persisted);
                if (err != ESP_OK) {
                    response.view.error_message = claw_utils_string_dup(esp_err_to_name(err));
                    goto finish_request;
                }
                if (drained) {
                    continue;
                }
            }

            if (request.view.max_iterations > 0 && iteration >= request.view.max_iterations) {
                response.view.error_message = claw_utils_string_dup(
                    "automation iteration limit reached");
                err = ESP_ERR_INVALID_STATE;
                goto finish_request;
            }
            uint32_t effective_max_output = request.view.max_output_tokens;

            if (request.view.token_budget > 0) {
                uint64_t used = (uint64_t)response.view.prompt_tokens +
                                response.view.completion_tokens;
                uint64_t remaining = used < request.view.token_budget ?
                                     request.view.token_budget - used : 0;

                if (remaining == 0) {
                    response.view.error_message = claw_utils_string_dup(
                        "automation token budget exhausted");
                    err = ESP_ERR_INVALID_STATE;
                    goto finish_request;
                }
                /* Estimate the actual next request context (system prompt,
                 * messages, tool schemas, tool arguments and tool results)
                 * without serializing a second copy of the JSON tree. */
                uint64_t context_chars = strlen(system_prompt ? system_prompt : "") +
                                         strlen(tools_json ? tools_json : "") +
                                         estimate_json_chars(messages, 262144);
                uint64_t context_tokens = context_chars / 4 + 32;
                uint64_t remaining_after_context = remaining > context_tokens ?
                                                  remaining - context_tokens : 0;

                if (remaining_after_context == 0) {
                    response.view.error_message = claw_utils_string_dup(
                        "automation context exceeds remaining token budget");
                    err = ESP_ERR_INVALID_STATE;
                    goto finish_request;
                }
                if (effective_max_output == 0 || effective_max_output > remaining_after_context) {
                    effective_max_output = remaining_after_context > UINT32_MAX ?
                                           UINT32_MAX : (uint32_t)remaining_after_context;
                }
            }
            claw_core_control_set_phase(core, CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP);
            if (claw_llm_profile_is_enabled()) {
                /* The request opens its sample only after context preflight. */
                claw_llm_profile_note_iterations(iteration + 1);
            }
            int image_message_index = image_input
                ? cJSON_GetArraySize(messages) - cJSON_GetArraySize(runtime_messages) - 1 : -1;
            err = claw_core_llm_chat_messages_with_images(core,
                                              system_prompt,
                                              request.view.session_id,
                                              messages,
                                              tools_json,
                                              effective_max_output,
                                              image_input, image_message_index,
                                              &llm_response,
                                              &response.view.error_message);
            if (err != ESP_OK) {
                bool drained = false;

                if (claw_core_control_take_run_inbox_http_abort(
                        core, request.view.request_id)) {
                    free(response.view.error_message);
                    response.view.error_message = NULL;
                    err = drain_run_inbox(core,
                                                         &request,
                                                         "in_llm_http_abort",
                                                         &runtime_messages,
                                                         &drained,
                                                         &context_persisted);
                    if (err != ESP_OK) {
                        response.view.error_message = claw_utils_string_dup(esp_err_to_name(err));
                        goto finish_request;
                    }
                    if (drained) {
                        continue;
                    }
                }
                goto finish_request;
            }

            response.view.iterations = iteration + 1;
            response.view.tool_calls += (uint32_t)llm_response.tool_call_count;
            if (llm_response.has_usage) {
                response.view.prompt_tokens += llm_response.prompt_tokens;
                response.view.completion_tokens += llm_response.completion_tokens;
            } else {
                /* Providers may omit usage. Estimate conservatively instead of
                 * treating the run as free, so a token budget still limits it. */
                response.view.usage_estimated = true;
                uint32_t calls = (uint32_t)cJSON_GetArraySize(messages);

                response.view.prompt_tokens += 256U + calls * 64U;
                response.view.completion_tokens +=
                    (uint32_t)((strlen(llm_response.text ? llm_response.text : "") +
                                strlen(llm_response.reasoning_content ?
                                       llm_response.reasoning_content : "") + 3) / 4);
            }
            /* The completed request context is no longer needed after usage
             * accounting. Release it before tools and persistence allocate
             * their results; cached and runtime context own the next round. */
            free(system_prompt);
            free(tools_json);
            cJSON_Delete(messages);
            system_prompt = NULL;
            tools_json = NULL;
            messages = NULL;

            if (request.view.token_budget > 0) {
                uint64_t used = (uint64_t)response.view.prompt_tokens +
                                response.view.completion_tokens;

                if (used > request.view.token_budget) {
                    response.view.error_message = claw_utils_string_dup(
                        "automation token budget exceeded");
                    err = ESP_ERR_INVALID_STATE;
                    goto finish_request;
                }
            }

            if (llm_response.incomplete || llm_response.cancelled) {
                /* Truncated (or cancelled) responses may still carry partial
                 * tool calls. Never execute them, and never persist their raw
                 * assistant message: it can reference tool calls that have no
                 * result and would poison the next request. */
                ESP_LOGW(TAG,
                         "request=%" PRIu32 " llm response %s finish_reason=%s; skipping tool execution",
                         request.view.request_id,
                         llm_response.cancelled ? "cancelled" : "incomplete",
                         (llm_response.finish_reason && llm_response.finish_reason[0])
                         ? llm_response.finish_reason : "unknown");
                llm_incomplete = true;
                if (llm_response.cancelled) {
                    bool drained = false;

                    /* A message appended to the run inbox forces the in-flight
                     * HTTP call to abort; resume the loop with that message
                     * instead of failing the whole request. */
                    if (claw_core_control_take_run_inbox_http_abort(core,
                                                                    request.view.request_id)) {
                        err = drain_run_inbox(core,
                                              &request,
                                              "in_llm_http_abort",
                                              &runtime_messages,
                                              &drained,
                                              &context_persisted);
                        if (err != ESP_OK) {
                            response.view.error_message = claw_utils_string_dup(esp_err_to_name(err));
                            goto finish_request;
                        }
                        if (drained) {
                            continue;
                        }
                    }
                }
                if (!llm_response.cancelled && llm_response.text && llm_response.text[0]) {
                    /* Deliver the partial text; the runtime diagnostics report
                     * the INCOMPLETE request status. */
                    claw_core_control_set_phase(core, CLAW_CORE_AGENT_LOOP_PHASE_FINALIZING);
                    claw_core_publish_stage_note_for_round(core, &request.view, iteration);
                    err = claw_core_finish_from_plain_text(request.view.request_id,
                                                           &llm_response,
                                                           &response.view);
                    if (err != ESP_OK) {
                        response.view.error_message = claw_utils_string_dup(
                                                          "Failed to allocate final answer");
                        goto finish_request;
                    }
                    break;
                }
                response.view.error_message = claw_utils_string_dup(
                    llm_response.cancelled
                    ? "LLM request was cancelled before it produced a final answer"
                    : "LLM response was incomplete and produced no final text");
                err = llm_response.cancelled ? CLAW_ENDPOINT_ERR_CANCELLED
                                             : ESP_ERR_INVALID_RESPONSE;
                goto finish_request;
            }

            if (llm_response.tool_call_count == 0) {
                claw_core_control_set_phase(core, CLAW_CORE_AGENT_LOOP_PHASE_FINALIZING);
                claw_core_publish_stage_note_for_round(core, &request.view, iteration);
                err = claw_core_finish_from_plain_text(request.view.request_id,
                                                       &llm_response,
                                                       &response.view);
                if (err != ESP_OK) {
                    response.view.error_message = claw_utils_string_dup(
                                                      "Failed to allocate final answer");
                    goto finish_request;
                }
                break;
            }

            if (request.view.max_tool_calls > 0 &&
                    response.view.tool_calls > request.view.max_tool_calls) {
                response.view.error_message = claw_utils_string_dup(
                    "automation tool call limit reached");
                err = ESP_ERR_INVALID_STATE;
                goto finish_request;
            }

            if (!tool_calls_are_valid(&llm_response)) {
                /* The tool executor has no per-call filter, so one malformed
                 * call aborts the whole round: no capability must run on
                 * invalid JSON and no orphan tool result may be persisted. */
                ESP_LOGW(TAG,
                         "request=%" PRIu32 " refusing to execute malformed tool call(s)",
                         request.view.request_id);
                response.view.error_message = claw_utils_string_dup(
                    "LLM returned a malformed tool call; execution was skipped");
                err = ESP_ERR_INVALID_RESPONSE;
                goto finish_request;
            }

            claw_core_control_set_phase(core, CLAW_CORE_AGENT_LOOP_PHASE_AFTER_LLM_BEFORE_TOOL);
            {
                bool drained = false;

                err = drain_run_inbox(core,
                                                     &request,
                                                     "after_llm_before_tool",
                                                     &runtime_messages,
                                                     &drained,
                                                     &context_persisted);
                if (err != ESP_OK) {
                    response.view.error_message = claw_utils_string_dup(esp_err_to_name(err));
                    goto finish_request;
                }
                if (drained) {
                    continue;
                }
            }

            claw_core_control_set_phase(core, CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL);
            if (llm_response.tool_call_count > 0) {
                claw_core_control_set_current_tool(core,
                                                   llm_response.tool_calls[0].name);
            }
            claw_core_log_tool_call_names(request.view.request_id, &llm_response);
            claw_core_publish_stage_tool_calls(&request.view, &llm_response, iteration);
            if (xSemaphoreTake(core->inflight_lock, portMAX_DELAY) == pdTRUE) {
                if (UINT64_MAX - core->diagnostics_tool_calls < llm_response.tool_call_count) {
                    core->diagnostics_tool_calls = UINT64_MAX;
                } else {
                    core->diagnostics_tool_calls += llm_response.tool_call_count;
                }
                if (UINT32_MAX - core->diagnostics_active_tool_calls <
                        llm_response.tool_call_count) {
                    core->diagnostics_active_tool_calls = UINT32_MAX;
                } else {
                    core->diagnostics_active_tool_calls += llm_response.tool_call_count;
                }
                xSemaphoreGive(core->inflight_lock);
            }
            for (size_t tc = 0; tc < llm_response.tool_call_count; tc++) {
                claw_core_obs_csv_append(obs_tool_calls_csv,
                                         sizeof(obs_tool_calls_csv),
                                         llm_response.tool_calls[tc].name,
                                         false);
            }

            char *tool_round_error = NULL;
            int64_t tool_started_us = 0;

            if (claw_llm_profile_is_enabled()) {
                tool_started_us = esp_timer_get_time();
            }
            err = claw_core_tool_round_run(core,
                                           &request.view,
                                           &llm_response,
                                           runtime_messages,
                                           tool_summary,
                                           sizeof(tool_summary),
                                           &tool_round_tally,
                                           &tool_round_error);
            if (tool_started_us != 0) {
                /* Capability execution, result assembly and round persistence.
                 * The value is attributed to the next request sample: the
                 * sample of the round that asked for the tools was committed
                 * already. */
                int64_t tool_elapsed_us = esp_timer_get_time() - tool_started_us;

                if (tool_elapsed_us > 0) {
                    claw_llm_profile_note_tool((uint32_t)(tool_elapsed_us / 1000));
                }
            }
            if (err != ESP_OK) {
                /* The helper already rolled back the partial messages. Keep
                 * the dispatch count and uncertainty in the response instead
                 * of letting the caller infer that nothing ran. */
                response.view.error_message = tool_round_error
                                              ? tool_round_error
                                              : claw_utils_string_dup(esp_err_to_name(err));
                goto finish_request;
            }

            iteration++;
            if (iteration >= core->max_tool_iterations) {
                response.view.error_message = claw_utils_string_dup("cap tool iteration limit reached");
                err = ESP_ERR_INVALID_STATE;
                goto finish_request;
            }
        }

        if (err == ESP_OK && response.view.text) {
            esp_err_t persist_err;

            response.view.status = CLAW_CORE_RESPONSE_STATUS_OK;
            response.view.incomplete = llm_incomplete;
            /* An incomplete response's raw message may contain tool calls that
             * were never executed; persist only its text to keep the stored
             * history valid for the next request. */
            persist_err = claw_core_persist_context_final_if_configured(core,
                                                                        &request.view,
                                                                        llm_incomplete
                                                                        ? NULL
                                                                        : llm_response.raw_message_json,
                                                                        response.view.text,
                                                                        !llm_incomplete && !core->inflight_abort);
            claw_core_log_context_persist_failure(&request.view,
                                                  "persist_context_final",
                                                  persist_err);
            run_context_persisted = claw_core_context_persistence_complete(
                                        context_persisted,
                                        tool_round_tally.rounds_persisted,
                                        persist_err == ESP_OK);
            if (core->completion_observer_count > 0) {
                claw_core_completion_summary_t summary = {
                    .request_id = request.view.request_id,
                    .session_id = request.view.session_id,
                    .final_text = response.view.text,
                    .context_providers_csv = obs_providers_csv,
                    .tool_calls_csv = obs_tool_calls_csv,
                    .context_persisted = run_context_persisted,
                };
                for (size_t i = 0; i < core->completion_observer_count; i++) {
                    core->completion_observers[i].fn(&summary,
                                                     core->completion_observers[i].user_ctx);
                }
            }
        } else if (!response.view.error_message) {
            response.view.error_message = claw_utils_string_dup(esp_err_to_name(err));
        }

finish_request:
        /* Publish truthful outcome metadata on every exit path, including
         * errors after a capability was already dispatched. */
        apply_tool_round_outcome(&response.view, &tool_round_tally,
                                 run_context_persisted);
        claw_core_control_set_phase(core, CLAW_CORE_AGENT_LOOP_PHASE_FINALIZING);
        if (xSemaphoreTake(core->inflight_lock, portMAX_DELAY) == pdTRUE) {
            bool was_cancelled = core->inflight_abort &&
                                 core->inflight_abort_reason == CLAW_CORE_CONTROL_ABORT_REASON_CANCEL;
            core->inflight_request_id = 0;
            core->inflight_session_id[0] = '\0';
            core->agent_loop_phase = CLAW_CORE_AGENT_LOOP_PHASE_IDLE;
            core->diagnostics_active_iterations = 0;
            core->diagnostics_active_tool_calls = 0;
            core->inflight_abort = false;
            core->inflight_abort_reason = CLAW_CORE_CONTROL_ABORT_REASON_NONE;
            claw_core_ingress_clear_run_inbox_locked(core);
            if (response.view.status == CLAW_CORE_RESPONSE_STATUS_OK) {
                if (core->diagnostics_successful_runs < UINT64_MAX) core->diagnostics_successful_runs++;
                core->diagnostics_last_run_failed = false;
            } else if (core->diagnostics_failed_runs < UINT64_MAX) {
                core->diagnostics_failed_runs++;
                core->diagnostics_last_run_failed = true;
            }
            xSemaphoreGive(core->inflight_lock);
            if (was_cancelled && err != ESP_OK) {
                /* Never let a generic cancellation error hide a capability
                 * that already ran: report its count and whether the effect is
                 * uncertain instead of "nothing happened". */
                set_cancel_outcome_message(&response.view, &tool_round_tally);
            }
        }

        if (err != ESP_OK) {
            ESP_LOGE(TAG, "request=%" PRIu32 " failed: %s",
                     request.view.request_id,
                     response.view.error_message ? response.view.error_message : esp_err_to_name(err));
            if (core->persist_context &&
                    request.view.session_id && request.view.session_id[0] &&
                    request.view.user_text && request.view.user_text[0]) {
                esp_err_t persist_err;
                char *failure_trace = claw_core_build_context_failure_trace(response.view.error_message,
                                                                            tool_summary);

                if (!failure_trace) {
                    ESP_LOGW(TAG, "persist_context_failure skipped for failed request=%" PRIu32 ": no memory",
                             request.view.request_id);
                } else {
                    persist_err = claw_core_persist_context_final_if_configured(core,
                                                                                &request.view,
                                                                                NULL,
                                                                                failure_trace, false);
                    claw_core_log_context_persist_failure(&request.view,
                                                          "persist_context_failure_note",
                                                          persist_err);
                    free(failure_trace);
                }
            }
        }
        claw_core_publish_out_message_if_requested(&request, &response);
        if (request.view.flags & CLAW_CORE_REQUEST_FLAG_SKIP_RESPONSE_QUEUE) {
            claw_core_free_response_item(&response);
        } else if (claw_core_response_push(core, &response) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to enqueue response for request_id=%" PRIu32, request.view.request_id);
            claw_core_free_response_item(&response);
        }

        claw_core_llm_response_free(&llm_response);
        cJSON_Delete(runtime_messages);
        cJSON_Delete(image_input);
        cJSON_Delete(messages);
        free(system_prompt);
        free(tools_json);
        claw_core_free_cached_contexts(request_start_contexts, request_start_context_count);
        /* The request reached the worker queue, so it owns the attachment pins
         * acquired by ingress; release them at the terminal boundary. */
        claw_core_release_image_pins(request.owned_image_input_json);
        claw_core_free_request_item(&request);
    }

    ESP_LOGI(core->log_tag, "Stopped worker task");
    core->task_handle = NULL;
    core->started = false;
    claw_task_delete(NULL);
}
