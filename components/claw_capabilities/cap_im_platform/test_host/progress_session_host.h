/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include "http_transport_host.h"
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#define ESP_ERR_NOT_FOUND 0x120
#define ESP_LOGI(tag, ...) ((void)(tag))
#define CLAW_SESSION_MGR_ID_SIZE 256
#define CLAW_SESSION_MGR_ALIAS_MAX 32
#define CLAW_SESSION_PUBLIC_ID_SIZE 33
#define CLAW_CORE_ACTIVE_SESSION_ID_SIZE 128
#define MALLOC_CAP_SPIRAM 1U
#define MALLOC_CAP_8BIT 2U
void *heap_caps_calloc(size_t count, size_t size, uint32_t capabilities);
typedef int cap_im_tg_lang_t;
typedef void *TaskHandle_t;
typedef void *SemaphoreHandle_t;
typedef int BaseType_t;
typedef uint32_t TickType_t;
#define portMAX_DELAY UINT32_MAX
#define pdPASS 1
#define tskNO_AFFINITY (-1)
#define CLAW_TASK_STACK_PREFER_PSRAM 1
typedef struct { const char *name; size_t stack_size; int priority, core_id, stack_policy; } claw_task_config_t;
SemaphoreHandle_t xSemaphoreCreateMutex(void);
int xSemaphoreTake(SemaphoreHandle_t lock, uint32_t ticks);
int xSemaphoreGive(SemaphoreHandle_t lock);
void vSemaphoreDelete(SemaphoreHandle_t lock);
uint32_t xTaskGetTickCount(void);
BaseType_t claw_task_create(const claw_task_config_t *config, void (*fn)(void *), void *arg, TaskHandle_t *task);
void claw_task_delete(TaskHandle_t task);
int64_t esp_timer_get_time(void);

typedef enum {
    CLAW_CORE_AGENT_LOOP_PHASE_IDLE,
    CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_BUILD_ITERATION_CONTEXT,
    CLAW_CORE_AGENT_LOOP_PHASE_BUILDING_ITERATION_CONTEXT,
    CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_LLM_HTTP,
    CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP,
    CLAW_CORE_AGENT_LOOP_PHASE_AFTER_LLM_BEFORE_TOOL,
    CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL,
    CLAW_CORE_AGENT_LOOP_PHASE_FINALIZING,
} claw_core_agent_loop_phase_t;
typedef struct {
    uint32_t active_request_id, active_tool_calls;
    char active_session_id[256], current_tool[64], model[64];
    claw_core_agent_loop_phase_t phase;
} claw_core_diagnostics_t;
typedef void *claw_core_handle_t;
claw_core_handle_t claw_agent_mgr_get_root_core(void);
esp_err_t claw_core_get_diagnostics(claw_core_handle_t core, claw_core_diagnostics_t *diag);
esp_err_t claw_core_cancel_request(claw_core_handle_t core, uint32_t request_id);
esp_err_t claw_core_cancel_session(claw_core_handle_t core, const char *session_id);
const char *claw_agent_mgr_session_state(const char *session_id);
typedef struct { const char *chat_id, *session_id, *source_cap; } claw_cap_call_context_t;
esp_err_t cap_im_tg_history_action_token(uint32_t request, const char *session, char *out, size_t size);
esp_err_t cap_im_tg_fmt(char *buf, size_t size, cap_im_tg_lang_t lang, cap_im_tg_i18n_id_t id, ...);
void cap_im_tg_stop_typing(void);
esp_err_t cap_im_tg_current_session(char *buf, size_t size);
esp_err_t cap_im_tg_api_delete_message(const char *chat, const char *id);
esp_err_t cap_im_tg_api_edit_text(const char *chat, const char *id, const char *text, bool *unchanged);
esp_err_t cap_im_tg_api_edit_markup(const char *chat, const char *id, const char *text, const char *markup, bool *unchanged);
uint32_t cap_im_tg_progress_begin_session(const char *chat, const char *session);
void cap_im_tg_progress_finish_session(const char *chat, const char *session, bool cancelled, bool failed);
void cap_im_tg_progress_set_label_session(const char *session, const char *label);
bool cap_im_tg_progress_stop_matches(const char *chat, const char *message, uint32_t request);
typedef struct {
    const char *chat_id, *user_id, *message_id, *command, *args;
    cap_im_tg_lang_t lang;
    bool from_callback, from_pending, confirmed;
} cap_im_tg_cmd_ctx_t;
esp_err_t cap_im_tg_reply(const cap_im_tg_cmd_ctx_t *ctx, const char *text);

typedef enum { CLAW_SESSION_POLICY_CHAT, CLAW_SESSION_POLICY_TRIGGER, CLAW_SESSION_POLICY_GLOBAL,
    CLAW_SESSION_POLICY_EPHEMERAL, CLAW_SESSION_POLICY_NOSAVE } claw_session_policy_t;
typedef struct {
    char source_cap[32], event_type[32], source_channel[32], chat_id[32], message_id[32], event_id[32];
    char *payload_json;
    claw_session_policy_t session_policy;
} claw_event_t;
typedef struct {
    uint32_t agent_id;
    claw_session_policy_t session_policy;
    const char *source_cap, *event_type, *source_channel, *chat_id, *message_id, *event_id;
} claw_session_build_context_t;
typedef struct {
    char id[CLAW_SESSION_PUBLIC_ID_SIZE];
    char session_id[CLAW_SESSION_MGR_ID_SIZE];
    char channel[16];
    char chat_id[96];
    uint32_t agent_id;
} claw_session_info_t;
esp_err_t claw_session_mgr_catalog_get(const char *id, claw_session_info_t *out);
esp_err_t claw_session_mgr_resolve_chat_session_id(uint32_t agent, const char *channel, const char *chat,
    const char *alias, char *out, size_t size, size_t *length);
esp_err_t claw_session_mgr_build_session_id(const claw_session_build_context_t *ctx,
    char *out, size_t size, size_t *length);
