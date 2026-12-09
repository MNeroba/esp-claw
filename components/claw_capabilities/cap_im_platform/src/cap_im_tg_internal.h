/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Internal contract shared by the Telegram capability modules. Nothing here
 * is part of the public component API: command handlers, the HTTP transport,
 * localization, keyboards and the live progress renderer are separate
 * translation units that agree on this header only.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "cap_im_tg.h"
#include "cap_im_tg_i18n_ids.h"
#include "claw_core.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CAP_IM_TG_TEXT_CHUNK       4096
#define CAP_IM_TG_CALLBACK_DATA_MAX 64
#define CAP_IM_TG_ARGS_MAX          512
#define CAP_IM_TG_SESSION_PAGE_SIZE  5
#define CAP_IM_TG_HISTORY_LIMIT_MAX  30
#define CAP_IM_TG_HISTORY_LIMIT_DEF  10
#define CAP_IM_TG_MAX_TOKENS_MIN     256
#define CAP_IM_TG_MAX_TOKENS_MAX     32768
#define CAP_IM_TG_REMIND_MAX_MS      (30LL * 24 * 60 * 60 * 1000)
#define CAP_IM_TG_PENDING_TTL_MS     (5 * 60 * 1000)
#define CAP_IM_TG_CONFIRM_TTL_MS     (5 * 60 * 1000)
#define CAP_IM_TG_MENU_TTL_MS        (10 * 60 * 1000)
#define CAP_IM_TG_MENU_MIN_INTERVAL_MS 60000
#define CAP_IM_TG_MENU_MAX_ATTEMPTS  3

/** Pending dialog that expects the next free-text message. */
typedef enum {
    CAP_IM_TG_PENDING_NONE = 0,
    CAP_IM_TG_PENDING_RENAME,
    CAP_IM_TG_PENDING_REMIND,
    CAP_IM_TG_PENDING_TOKENS,
    CAP_IM_TG_PENDING_MODEL,
    CAP_IM_TG_PENDING_REMEMBER,
    CAP_IM_TG_PENDING_FORGET,
    CAP_IM_TG_PENDING_SCHEDULE,
    CAP_IM_TG_PENDING_TASK_EDIT,
} cap_im_tg_pending_t;

/** Context handed to every command handler. */
typedef struct {
    const char *chat_id;
    const char *user_id;
    const char *message_id;      /* empty for callback-driven replies */
    const char *command;         /* canonical id without slash, e.g. "new" */
    const char *args;            /* trimmed argument string, never NULL */
    cap_im_tg_lang_t lang;
    bool from_callback;
    /** The value came from a pending dialog answer instead of an argument. */
    bool from_pending;
    /** The administrator explicitly confirmed a destructive action. */
    bool confirmed;
} cap_im_tg_cmd_ctx_t;

typedef esp_err_t (*cap_im_tg_cmd_handler_fn)(const cap_im_tg_cmd_ctx_t *ctx);

typedef enum {
    CAP_IM_TG_CMD_CAT_CORE = 0,
    CAP_IM_TG_CMD_CAT_DIALOG,
    CAP_IM_TG_CMD_CAT_LLM,
    CAP_IM_TG_CMD_CAT_MEMORY,
    CAP_IM_TG_CMD_CAT_SKILLS,
    CAP_IM_TG_CMD_CAT_SCHEDULER,
    CAP_IM_TG_CMD_CAT_FILES,
    CAP_IM_TG_CMD_CAT_SYSTEM,
    CAP_IM_TG_CMD_CAT_COUNT,
} cap_im_tg_cmd_category_t;

/** What the command needs from the running firmware. */
typedef enum {
    CAP_IM_TG_REQ_SESSION = 1U << 0,
    CAP_IM_TG_REQ_LLM = 1U << 1,
    CAP_IM_TG_REQ_MEMORY = 1U << 2,
    CAP_IM_TG_REQ_SKILLS = 1U << 3,
    CAP_IM_TG_REQ_SCHEDULER = 1U << 4,
    CAP_IM_TG_REQ_FILES = 1U << 5,
    CAP_IM_TG_REQ_SYSTEM = 1U << 6,
    CAP_IM_TG_REQ_TOOLS = 1U << 7,
    CAP_IM_TG_REQ_SEARCH = 1U << 8,
} cap_im_tg_requirement_t;

#define CAP_IM_TG_ARG_OPTIONAL 0U
#define CAP_IM_TG_ARG_REQUIRED (1U << 0)

typedef struct {
    const char *id;               /* "new" */
    const char *args_hint_en;     /* "[name]" or "" */
    const char *args_hint_ru;
    const char *desc_en;
    const char *desc_ru;
    cap_im_tg_cmd_category_t category;
    cap_im_tg_cmd_handler_fn handler;
    uint32_t requirements;        /* cap_im_tg_requirement_t mask */
    uint8_t arg_flags;            /* CAP_IM_TG_ARG_* */
    bool in_menu;                 /* published through setMyCommands */
    bool needs_confirm;
} cap_im_tg_command_t;

/* ------------------------------------------------------------------------ */
/* State accessors (cap_im_tg.c)                                            */
/* ------------------------------------------------------------------------ */

const char *cap_im_tg_bot_token(void);
const char *cap_im_tg_admin_id(void);
const char *cap_im_tg_bot_username(void);
bool cap_im_tg_chat_is_admin(const char *chat_id);
bool cap_im_tg_is_started(void);
int64_t cap_im_tg_now_ms(void);
void cap_im_tg_stop_typing(void);

/* ------------------------------------------------------------------------ */
/* Runtime settings (cap_im_tg_settings.c)                                  */
/* ------------------------------------------------------------------------ */

cap_im_tg_ui_config_t cap_im_tg_ui_config(void);
/** Persist through the application hook; updates the runtime copy. */
esp_err_t cap_im_tg_ui_config_save(const cap_im_tg_ui_config_t *config);
/** Resolve the reply language from the Telegram client locale and preference. */
cap_im_tg_lang_t cap_im_tg_lang_resolve(const char *telegram_language_code);
cap_im_tg_lang_t cap_im_tg_lang_current(void);
void cap_im_tg_lang_note_client(const char *telegram_language_code);

/* ------------------------------------------------------------------------ */
/* Localization (cap_im_tg_i18n.c)                                          */
/* ------------------------------------------------------------------------ */

/* Invalid IDs resolve to an empty string. Languages other than RU use EN. */
const char *cap_im_tg_tr(cap_im_tg_lang_t lang, cap_im_tg_i18n_id_t id);
/* The format string is looked up by ID, so the ID must carry exactly the
 * placeholders the caller passes. There is deliberately no printf attribute:
 * the compiler cannot see through the lookup. An invalid ID returns
 * ESP_ERR_INVALID_ARG and clears a valid, nonempty output buffer. */
esp_err_t cap_im_tg_fmt(char *buf,
                        size_t size,
                        cap_im_tg_lang_t lang,
                        cap_im_tg_i18n_id_t id,
                        ...);
const char *cap_im_tg_command_description(const cap_im_tg_command_t *cmd,
                                          cap_im_tg_lang_t lang);
const char *cap_im_tg_command_args_hint(const cap_im_tg_command_t *cmd,
                                        cap_im_tg_lang_t lang);
const char *cap_im_tg_category_name(cap_im_tg_cmd_category_t category,
                                    cap_im_tg_lang_t lang);

/* ------------------------------------------------------------------------ */
/* Transport (cap_im_tg_http.c)                                             */
/* ------------------------------------------------------------------------ */

/** Raw Bot API call; the caller owns *out_response. */
esp_err_t cap_im_tg_api_call(const char *method, const char *body_json, char **out_response);
/** Plain text, chunked on UTF-8 boundaries, no parse_mode. */
esp_err_t cap_im_tg_api_send_text(const char *chat_id, const char *text);
/** Plain text with an inline keyboard (may be NULL). */
esp_err_t cap_im_tg_api_send_markup(const char *chat_id,
                                    const char *text,
                                    const char *reply_markup_json);
/** Edit a message; out_unchanged reports Telegram's "message is not modified". */
esp_err_t cap_im_tg_api_edit_markup(const char *chat_id,
                                    const char *message_id,
                                    const char *text,
                                    const char *reply_markup_json,
                                    bool *out_unchanged);
esp_err_t cap_im_tg_api_edit_text(const char *chat_id,
                                  const char *message_id,
                                  const char *text,
                                  bool *out_unchanged);
/** Upload generated text as a .txt/.md/.json document. */
esp_err_t cap_im_tg_api_send_text_document(const char *chat_id,
                                           const char *filename,
                                           const char *text,
                                           const char *caption);
/** Send one message with an inline keyboard and report its id. */
esp_err_t cap_im_tg_api_send_menu(const char *chat_id,
                                  const char *text,
                                  const char *reply_markup_json,
                                  char *out_message_id,
                                  size_t out_size);
/** Remove the inline keyboard from a message without changing its text. */
esp_err_t cap_im_tg_api_clear_markup(const char *chat_id, const char *message_id);
esp_err_t cap_im_tg_api_answer_callback(const char *callback_id,
                                        const char *text,
                                        bool show_alert);
esp_err_t cap_im_tg_api_delete_message(const char *chat_id, const char *message_id);
esp_err_t cap_im_tg_api_set_my_commands(const char *commands_json,
                                        const char *language_code,
                                        const char *scope_json);
esp_err_t cap_im_tg_api_get_me(char *out_username, size_t out_size);
esp_err_t cap_im_tg_api_send_chat_action(const char *chat_id, const char *action);
/** Send a local image/document through the existing multipart uploader. */
esp_err_t cap_im_tg_http_send_document(const char *chat_id,
                                       const char *path,
                                       const char *caption);
esp_err_t cap_im_tg_http_send_photo(const char *chat_id,
                                    const char *path,
                                    const char *caption);

/** Render one bot answer with Telegram HTML, falling back to plain text. */
esp_err_t cap_im_tg_send_formatted(const char *chat_id, const char *markdown);
/** Send pre-rendered Telegram HTML, falling back per part to plain text. */
esp_err_t cap_im_tg_send_html(const char *chat_id, const char *html);
/** Remove quick-action markup from the last interactive message, if known. */
void cap_im_tg_clear_quick_actions(void);
/** Agent answer; optionally appends the quick-action keyboard. */
esp_err_t cap_im_tg_send_answer(const char *chat_id,
                                const char *markdown,
                                bool with_actions);
/** Interactive answer whose actions refer to a verified completion receipt. */
esp_err_t cap_im_tg_send_answer_bound(const char *chat_id,
                                      const char *markdown,
                                      const char *action_token);

/* ------------------------------------------------------------------------ */
/* Keyboards, callback data and confirmations (cap_im_tg_kb.c)              */
/* ------------------------------------------------------------------------ */

#define CAP_IM_TG_CB_OK       0
#define CAP_IM_TG_CB_UNKNOWN  1
#define CAP_IM_TG_CB_EXPIRED  2

cJSON *cap_im_tg_kb_new(void);
esp_err_t cap_im_tg_kb_add(cJSON *keyboard, const char *text, const char *data);
esp_err_t cap_im_tg_kb_add_url(cJSON *keyboard, const char *text, const char *url);
/** Serialise and free the keyboard object; returns a heap string. */
char *cap_im_tg_kb_finish(cJSON *keyboard);
/** Encode a callback payload that does not fit into 64 bytes. */
esp_err_t cap_im_tg_cb_store(const char *kind,
                             const char *value,
                             uint32_t ttl_ms,
                             bool single_use,
                             char *out_token,
                             size_t token_size);
/** Read a stored payload without consuming it. */
int cap_im_tg_cb_lookup(const char *kind,
                        const char *token,
                        char *out_value,
                        size_t out_value_size);
/** Consume a single-use payload. */
int cap_im_tg_cb_take(const char *kind,
                      const char *token,
                      char *out_value,
                      size_t out_value_size);
/** Create a confirmation token for a destructive action. */
esp_err_t cap_im_tg_confirm_create(const char *action,
                                   const char *arg,
                                   char *out_token,
                                   size_t token_size);
int cap_im_tg_confirm_take(const char *token, char *out_action, size_t action_size,
                           char *out_arg, size_t arg_size);

/* ------------------------------------------------------------------------ */
/* Interactive Message Manager (cap_im_tg_ui.c)                             */
/* ------------------------------------------------------------------------ */

typedef enum {
    CAP_IM_TG_UI_MENU = 0,
    CAP_IM_TG_UI_CONFIRM,
} cap_im_tg_ui_kind_t;

/** Open or replace the single interactive message of this chat. */
esp_err_t cap_im_tg_ui_open(const cap_im_tg_cmd_ctx_t *ctx,
                            cap_im_tg_ui_kind_t kind,
                            const char *text,
                            const char *reply_markup_json);
/** Edit the current interactive message, creating one if needed. */
esp_err_t cap_im_tg_ui_update(const cap_im_tg_cmd_ctx_t *ctx,
                              const char *text,
                              const char *reply_markup_json);
/** Finish the interaction: keep @p final_text as status, or delete when NULL. */
esp_err_t cap_im_tg_ui_close(const cap_im_tg_cmd_ctx_t *ctx, const char *final_text);
/** Remove the keyboard from a content message (quick actions). */
esp_err_t cap_im_tg_ui_strip(const cap_im_tg_cmd_ctx_t *ctx);
bool cap_im_tg_ui_callback_expired(const cap_im_tg_cmd_ctx_t *ctx);
void cap_im_tg_ui_reset(void);
void cap_im_tg_ui_init(void);
/** Deactivate an expired menu; called from the existing menu worker. */
void cap_im_tg_ui_expire(void);

/* ------------------------------------------------------------------------ */
/* Command registry (cap_im_tg_registry.c)                                  */
/* ------------------------------------------------------------------------ */

const cap_im_tg_command_t *cap_im_tg_command_find(const char *id);
size_t cap_im_tg_command_count(void);
const cap_im_tg_command_t *cap_im_tg_command_at(size_t index);
/** Runtime capability probe used for dispatch and menu filtering. */
bool cap_im_tg_command_available(const cap_im_tg_command_t *cmd);
bool cap_im_tg_command_has_capability(const char *cap_id);
/** Pending free-text dialog state. */
void cap_im_tg_pending_set(cap_im_tg_pending_t kind);
cap_im_tg_pending_t cap_im_tg_pending_get(void);
void cap_im_tg_pending_clear(void);
/** Dispatch a parsed command (no leading slash). Returns false if unknown. */
bool cap_im_tg_registry_dispatch(const char *chat_id,
                                 const char *user_id,
                                 const char *message_id,
                                 const char *command,
                                 const char *args,
                                 cap_im_tg_lang_t lang,
                                 bool from_callback);
/** Continue a pending dialog with the next free-text message. */
bool cap_im_tg_registry_continue_pending(const char *chat_id,
                                         const char *user_id,
                                         const char *message_id,
                                         const char *text,
                                         cap_im_tg_lang_t lang);
/** Dispatch an inline keyboard callback. */
void cap_im_tg_registry_handle_callback(const char *chat_id,
                                        const char *user_id,
                                        const char *message_id,
                                        const char *callback_id,
                                        const char *data,
                                        cap_im_tg_lang_t lang);
/** Reset pending dialog and interactive state after a restart. */
void cap_im_tg_registry_reset(void);

/* ------------------------------------------------------------------------ */
/* Live progress (cap_im_tg_progress.c)                                     */
/* ------------------------------------------------------------------------ */

esp_err_t cap_im_tg_menu_start(void);
esp_err_t cap_im_tg_menu_stop(void);
const cap_im_tg_stt_provider_t *cap_im_tg_stt_provider(void);

esp_err_t cap_im_tg_progress_start(void);
esp_err_t cap_im_tg_progress_stop(void);
/** Called when an inbound user message is about to be handled by the agent. */
void cap_im_tg_progress_begin(const char *chat_id);
uint32_t cap_im_tg_progress_begin_session(const char *chat_id, const char *session_id);
/** Begin progress with a real operation label (e.g. image analysis). */
void cap_im_tg_progress_begin_label(const char *chat_id, const char *stage_label);
void cap_im_tg_progress_set_label(const char *stage_label);
void cap_im_tg_progress_set_label_session(const char *session_id, const char *stage_label);
/** Async attachment work may update only the progress instance it started. */
void cap_im_tg_progress_set_label_generation(uint32_t generation, const char *stage_label);
void cap_im_tg_progress_finish_generation(uint32_t generation);
/** Called when the agent reply for the admin chat has been delivered. */
void cap_im_tg_progress_finish(const char *chat_id, bool cancelled, bool failed);
void cap_im_tg_progress_finish_session(const char *chat_id, const char *session_id,
                                        bool cancelled, bool failed);
/** Dismiss only the progress message whose Stop button was clicked. */
void cap_im_tg_progress_dismiss(const char *chat_id, const char *message_id);
bool cap_im_tg_progress_stop_matches(const char *chat_id, const char *message_id, uint32_t request_id);
/** Send the final answer and drop the progress message. */
bool cap_im_tg_progress_active(void);

/* ------------------------------------------------------------------------ */
/* Command handlers                                                         */
/* ------------------------------------------------------------------------ */

/* core + dialog (cap_im_tg_cmd_core.c) */
esp_err_t cap_im_tg_cmd_start(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_help(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_status(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_language(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_settings(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_new(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_stop(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_retry(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_resend(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_sessions(const cap_im_tg_cmd_ctx_t *ctx);
void cap_im_tg_retention_tick(void);
esp_err_t cap_im_tg_cmd_switch(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_rename(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_history(const cap_im_tg_cmd_ctx_t *ctx);

/* LLM (cap_im_tg_cmd_llm.c) */
esp_err_t cap_im_tg_cmd_model(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_reasoning(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_tokens(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_usage(const cap_im_tg_cmd_ctx_t *ctx);

/* memory (cap_im_tg_cmd_memory.c) */
esp_err_t cap_im_tg_cmd_memory(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_remember(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_forget(const cap_im_tg_cmd_ctx_t *ctx);

/* skills (cap_im_tg_cmd_skill.c) */
esp_err_t cap_im_tg_cmd_skills(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_skill(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_skill_save(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_skill_list(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_skill_show(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_skill_approve(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_skill_discard(const cap_im_tg_cmd_ctx_t *ctx);

/* scheduler (cap_im_tg_cmd_scheduler.c) */
esp_err_t cap_im_tg_cmd_tasks(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_remind(const cap_im_tg_cmd_ctx_t *ctx);

/* files (cap_im_tg_cmd_files.c) */
esp_err_t cap_im_tg_cmd_files(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_download(const cap_im_tg_cmd_ctx_t *ctx);

/* scheduling (cap_im_tg_cmd_schedule.c) */
esp_err_t cap_im_tg_cmd_schedule(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_task_run(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_task_edit(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_notifications(const cap_im_tg_cmd_ctx_t *ctx);
void cap_im_tg_cmd_notifications_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                          const char *verb,
                                          const char *arg);
void cap_im_tg_schedule_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                 const char *verb,
                                 const char *arg);

/* knowledge (cap_im_tg_cmd_knowledge.c) */
esp_err_t cap_im_tg_cmd_search(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_recall(const cap_im_tg_cmd_ctx_t *ctx);

/* context tools (cap_im_tg_cmd_context.c) */
esp_err_t cap_im_tg_cmd_summarize(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_export(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_pin(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_compact(const cap_im_tg_cmd_ctx_t *ctx);
void cap_im_tg_cmd_context_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                    const char *verb,
                                    const char *arg);
void cap_im_tg_cmd_pin_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                const char *verb,
                                const char *arg);

/* automations (cap_im_tg_cmd_automation.c) */
esp_err_t cap_im_tg_send_automation_draft(const char *chat_id,
                                          const char *draft_id,
                                          const char *summary);
void cap_im_tg_cmd_automation_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                       const char *verb,
                                       const char *arg);
esp_err_t cap_im_tg_cmd_automations(const cap_im_tg_cmd_ctx_t *ctx);

/* health (cap_im_tg_cmd_health.c) */
esp_err_t cap_im_tg_cmd_health(const cap_im_tg_cmd_ctx_t *ctx);

/* system (cap_im_tg_cmd_system.c) */
esp_err_t cap_im_tg_cmd_tools(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_system(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_diagnostics(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_version(const cap_im_tg_cmd_ctx_t *ctx);
esp_err_t cap_im_tg_cmd_reboot(const cap_im_tg_cmd_ctx_t *ctx);

/* small formatting helpers (cap_im_tg_util.c) */
const char *cap_im_tg_trim(const char *text);
void cap_im_tg_format_bytes(uint64_t bytes, char *buf, size_t size);
void cap_im_tg_format_duration(int64_t total_seconds, char *buf, size_t size);
void cap_im_tg_format_clock(int64_t unix_seconds, char *buf, size_t size);
bool cap_im_tg_parse_u32(const char *text, uint32_t min, uint32_t max, uint32_t *out);
bool cap_im_tg_parse_delay(const char **cursor, int64_t *out_ms);
esp_err_t cap_im_tg_scheduler_setup(void);

/* Bounded receipts refer to persisted history, never retained prompt copies. */
void cap_im_tg_history_completed(const claw_core_completion_summary_t *summary);
esp_err_t cap_im_tg_history_action_token(uint32_t request_id, const char *session_id,
                                         char *token, size_t token_size);
esp_err_t cap_im_tg_history_retry(const cap_im_tg_cmd_ctx_t *ctx, const char *token);
esp_err_t cap_im_tg_history_continue(const cap_im_tg_cmd_ctx_t *ctx, const char *token);

/* shared helpers used by handlers */
/** Send a localized, formatted reply to the invoking chat. */
esp_err_t cap_im_tg_reply(const cap_im_tg_cmd_ctx_t *ctx, const char *text);
esp_err_t cap_im_tg_reply_kb(const cap_im_tg_cmd_ctx_t *ctx,
                             const char *text,
                             const char *reply_markup_json);
/** Call an existing capability on behalf of the administrator. */
esp_err_t cap_im_tg_call_cap(const char *cap_id,
                             const char *input_json,
                             char *output,
                             size_t output_size);
/** Current Telegram session id for the admin chat. */
esp_err_t cap_im_tg_current_session(char *buf, size_t size);
/** Publish text to the agent through the existing inbound pipeline. */
esp_err_t cap_im_tg_publish_text(const char *chat_id,
                                 const char *sender_id,
                                 const char *message_id,
                                 const char *text);
/** Publish using the session captured before asynchronous work started. */
esp_err_t cap_im_tg_publish_text_session(const char *chat_id,
                                         const char *sender_id,
                                         const char *message_id,
                                         const char *text,
                                         const char *session_id,
                                         const char *public_session_id);

#ifdef __cplusplus
}
#endif
