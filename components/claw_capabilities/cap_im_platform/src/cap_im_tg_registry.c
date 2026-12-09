/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Declarative Telegram command registry.
 *
 * The same table drives dispatch, /help, and the native Bot API menu, so a
 * command can never appear in one place and be missing in another. Entries
 * declare what they need at runtime; availability is probed instead of being
 * hard-coded per build so disabled subsystems disappear from the menu.
 */
#include "cap_im_tg_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_agent_mgr.h"
#include "claw_cap.h"
#include "claw_memory.h"
#include "claw_paths.h"
#include "claw_session_mgr.h"
#include "claw_skill.h"
#include "esp_log.h"

static const char *TAG = "cap_im_tg_cmd";

/* Parameter names must not collide with designators: `.desc_en` is the token
 * `.` plus `desc_en`, so a parameter of that name would be expanded. */
#define CMD(cmd_id, hint_en, hint_ru, text_en, text_ru, cat, fn, req, flags) \
    { .id = (cmd_id), .args_hint_en = (hint_en), .args_hint_ru = (hint_ru), \
      .desc_en = (text_en), .desc_ru = (text_ru), .category = (cat), \
      .handler = (fn), .requirements = (req), .arg_flags = (flags), \
      .in_menu = true, .needs_confirm = false }

static const cap_im_tg_command_t s_commands[] = {
    CMD("start", "", "", "Start the bot and show the device state", "Запуск бота и состояние устройства",
        CAP_IM_TG_CMD_CAT_CORE, cap_im_tg_cmd_start, 0, CAP_IM_TG_ARG_OPTIONAL),
    CMD("help", "[category]", "[категория]", "All commands and examples", "Все команды и примеры",
        CAP_IM_TG_CMD_CAT_CORE, cap_im_tg_cmd_help, 0, CAP_IM_TG_ARG_OPTIONAL),
    CMD("status", "", "", "Device, session and agent status", "Состояние устройства, сессии и агента",
        CAP_IM_TG_CMD_CAT_CORE, cap_im_tg_cmd_status, 0, CAP_IM_TG_ARG_OPTIONAL),
    CMD("language", "[auto|ru|en]", "[auto|ru|en]", "Interface language", "Язык интерфейса",
        CAP_IM_TG_CMD_CAT_CORE, cap_im_tg_cmd_language, 0, CAP_IM_TG_ARG_OPTIONAL),
    CMD("settings", "", "", "Interactive settings menu", "Интерактивное меню настроек",
        CAP_IM_TG_CMD_CAT_CORE, cap_im_tg_cmd_settings, 0, CAP_IM_TG_ARG_OPTIONAL),

    CMD("new", "[name]", "[имя]", "Start a new session", "Начать новую сессию",
        CAP_IM_TG_CMD_CAT_DIALOG, cap_im_tg_cmd_new, CAP_IM_TG_REQ_SESSION, CAP_IM_TG_ARG_OPTIONAL),
    CMD("stop", "", "", "Cancel the current run", "Остановить текущий запрос",
        CAP_IM_TG_CMD_CAT_DIALOG, cap_im_tg_cmd_stop, CAP_IM_TG_REQ_SESSION, CAP_IM_TG_ARG_OPTIONAL),
    CMD("retry", "", "", "Confirm and repeat the last saved request", "Повторить сохранённый запрос с подтверждением",
        CAP_IM_TG_CMD_CAT_DIALOG, cap_im_tg_cmd_retry, CAP_IM_TG_REQ_SESSION | CAP_IM_TG_REQ_MEMORY, CAP_IM_TG_ARG_OPTIONAL),
    CMD("resend", "", "", "Send the last saved answer again", "Повторно доставить сохранённый ответ",
        CAP_IM_TG_CMD_CAT_DIALOG, cap_im_tg_cmd_resend, CAP_IM_TG_REQ_SESSION | CAP_IM_TG_REQ_MEMORY, CAP_IM_TG_ARG_OPTIONAL),
    CMD("sessions", "", "", "List sessions", "Список сессий",
        CAP_IM_TG_CMD_CAT_DIALOG, cap_im_tg_cmd_sessions, CAP_IM_TG_REQ_SESSION, CAP_IM_TG_ARG_OPTIONAL),
    CMD("switch", "ID", "ID", "Switch the active session", "Переключить активную сессию",
        CAP_IM_TG_CMD_CAT_DIALOG, cap_im_tg_cmd_switch, CAP_IM_TG_REQ_SESSION, CAP_IM_TG_ARG_OPTIONAL),
    CMD("rename", "[name]", "[имя]", "Rename the current session", "Переименовать текущую сессию",
        CAP_IM_TG_CMD_CAT_DIALOG, cap_im_tg_cmd_rename, CAP_IM_TG_REQ_SESSION, CAP_IM_TG_ARG_OPTIONAL),
    CMD("history", "[count]", "[число]", "Recent session messages", "Последние сообщения сессии",
        CAP_IM_TG_CMD_CAT_DIALOG, cap_im_tg_cmd_history, CAP_IM_TG_REQ_SESSION | CAP_IM_TG_REQ_MEMORY,
        CAP_IM_TG_ARG_OPTIONAL),

    CMD("model", "[id]", "[id]", "Show or change the model", "Показать или сменить модель",
        CAP_IM_TG_CMD_CAT_LLM, cap_im_tg_cmd_model, CAP_IM_TG_REQ_LLM, CAP_IM_TG_ARG_OPTIONAL),
    CMD("reasoning", "[level]", "[уровень]", "Reasoning effort", "Уровень рассуждений",
        CAP_IM_TG_CMD_CAT_LLM, cap_im_tg_cmd_reasoning, CAP_IM_TG_REQ_LLM, CAP_IM_TG_ARG_OPTIONAL),
    CMD("tokens", "[n]", "[n]", "Max output tokens", "Максимум токенов ответа",
        CAP_IM_TG_CMD_CAT_LLM, cap_im_tg_cmd_tokens, CAP_IM_TG_REQ_LLM, CAP_IM_TG_ARG_OPTIONAL),
    CMD("usage", "", "", "LLM usage statistics", "Статистика LLM",
        CAP_IM_TG_CMD_CAT_LLM, cap_im_tg_cmd_usage, 0, CAP_IM_TG_ARG_OPTIONAL),

    CMD("memory", "", "", "Long-term memory", "Долговременная память",
        CAP_IM_TG_CMD_CAT_MEMORY, cap_im_tg_cmd_memory, CAP_IM_TG_REQ_MEMORY, CAP_IM_TG_ARG_OPTIONAL),
    CMD("remember", "text", "текст", "Remember a fact", "Запомнить факт",
        CAP_IM_TG_CMD_CAT_MEMORY, cap_im_tg_cmd_remember, CAP_IM_TG_REQ_MEMORY, CAP_IM_TG_ARG_OPTIONAL),
    CMD("forget", "text", "текст", "Forget a fact", "Забыть факт",
        CAP_IM_TG_CMD_CAT_MEMORY, cap_im_tg_cmd_forget, CAP_IM_TG_REQ_MEMORY, CAP_IM_TG_ARG_OPTIONAL),

    CMD("skills", "", "", "Installed skills", "Установленные навыки",
        CAP_IM_TG_CMD_CAT_SKILLS, cap_im_tg_cmd_skills, CAP_IM_TG_REQ_SKILLS, CAP_IM_TG_ARG_OPTIONAL),
    CMD("skill", "<save|list|show|approve|discard> [ID]", "<save|list|show|approve|discard> [ID]",
        "Skill management", "Управление навыками",
        CAP_IM_TG_CMD_CAT_SKILLS, cap_im_tg_cmd_skill, CAP_IM_TG_REQ_SKILLS, CAP_IM_TG_ARG_OPTIONAL),
    CMD("skill_save", "ID", "ID", "Create a skill draft", "Создать черновик навыка",
        CAP_IM_TG_CMD_CAT_SKILLS, cap_im_tg_cmd_skill_save, CAP_IM_TG_REQ_SKILLS, CAP_IM_TG_ARG_OPTIONAL),
    CMD("skill_list", "", "", "List skill drafts", "Список черновиков",
        CAP_IM_TG_CMD_CAT_SKILLS, cap_im_tg_cmd_skill_list, CAP_IM_TG_REQ_SKILLS, CAP_IM_TG_ARG_OPTIONAL),
    CMD("skill_show", "ID", "ID", "Show a skill draft", "Показать черновик",
        CAP_IM_TG_CMD_CAT_SKILLS, cap_im_tg_cmd_skill_show, CAP_IM_TG_REQ_SKILLS, CAP_IM_TG_ARG_OPTIONAL),
    CMD("skill_approve", "ID", "ID", "Publish a skill draft", "Опубликовать черновик",
        CAP_IM_TG_CMD_CAT_SKILLS, cap_im_tg_cmd_skill_approve, CAP_IM_TG_REQ_SKILLS, CAP_IM_TG_ARG_OPTIONAL),
    CMD("skill_discard", "ID", "ID", "Delete a skill draft", "Удалить черновик",
        CAP_IM_TG_CMD_CAT_SKILLS, cap_im_tg_cmd_skill_discard, CAP_IM_TG_REQ_SKILLS, CAP_IM_TG_ARG_OPTIONAL),

    CMD("tasks", "", "", "Scheduled tasks", "Запланированные задачи",
        CAP_IM_TG_CMD_CAT_SCHEDULER, cap_im_tg_cmd_tasks, CAP_IM_TG_REQ_SCHEDULER, CAP_IM_TG_ARG_OPTIONAL),
    CMD("remind", "[delay] text", "[задержка] текст", "Create a reminder", "Создать напоминание",
        CAP_IM_TG_CMD_CAT_SCHEDULER, cap_im_tg_cmd_remind, CAP_IM_TG_REQ_SCHEDULER, CAP_IM_TG_ARG_OPTIONAL),

    CMD("files", "[path]", "[путь]", "Browse allowed directories", "Просмотр разрешённых каталогов",
        CAP_IM_TG_CMD_CAT_FILES, cap_im_tg_cmd_files, CAP_IM_TG_REQ_FILES, CAP_IM_TG_ARG_OPTIONAL),
    CMD("download", "path", "путь", "Send a file to Telegram", "Отправить файл в Telegram",
        CAP_IM_TG_CMD_CAT_FILES, cap_im_tg_cmd_download, CAP_IM_TG_REQ_FILES, CAP_IM_TG_ARG_OPTIONAL),

    CMD("schedule", "[once|daily|weekly|every] details", "[once|daily|weekly|every] детали",
        "Create a one-time or recurring task", "Создать разовую или повторяющуюся задачу",
        CAP_IM_TG_CMD_CAT_SCHEDULER, cap_im_tg_cmd_schedule,
        CAP_IM_TG_REQ_SCHEDULER, CAP_IM_TG_ARG_OPTIONAL),
    CMD("task_run", "[id]", "[id]", "Run a scheduled task now", "Выполнить задачу сейчас",
        CAP_IM_TG_CMD_CAT_SCHEDULER, cap_im_tg_cmd_task_run,
        CAP_IM_TG_REQ_SCHEDULER, CAP_IM_TG_ARG_OPTIONAL),
    CMD("task_edit", "ID [text|schedule ...]", "ID [текст|schedule ...]",
        "Edit a task instruction or schedule", "Изменить инструкцию или расписание задачи",
        CAP_IM_TG_CMD_CAT_SCHEDULER, cap_im_tg_cmd_task_edit,
        CAP_IM_TG_REQ_SCHEDULER, CAP_IM_TG_ARG_OPTIONAL),
    CMD("notifications", "", "", "Notification settings and reminders", "Уведомления и напоминания",
        CAP_IM_TG_CMD_CAT_SCHEDULER, cap_im_tg_cmd_notifications,
        CAP_IM_TG_REQ_SCHEDULER, CAP_IM_TG_ARG_OPTIONAL),

    CMD("search", "query", "запрос", "Search the internet", "Поиск в интернете",
        CAP_IM_TG_CMD_CAT_SYSTEM, cap_im_tg_cmd_search, CAP_IM_TG_REQ_SEARCH,
        CAP_IM_TG_ARG_OPTIONAL),
    CMD("recall", "text", "текст", "Search long-term memory", "Поиск в долговременной памяти",
        CAP_IM_TG_CMD_CAT_MEMORY, cap_im_tg_cmd_recall, CAP_IM_TG_REQ_MEMORY,
        CAP_IM_TG_ARG_OPTIONAL),
    CMD("summarize", "", "", "Summarize this dialog", "Суммировать диалог",
        CAP_IM_TG_CMD_CAT_DIALOG, cap_im_tg_cmd_summarize, CAP_IM_TG_REQ_SESSION,
        CAP_IM_TG_ARG_OPTIONAL),
    CMD("export", "[md|json]", "[md|json]", "Export the dialog history", "Экспорт истории диалога",
        CAP_IM_TG_CMD_CAT_DIALOG, cap_im_tg_cmd_export,
        CAP_IM_TG_REQ_SESSION | CAP_IM_TG_REQ_MEMORY, CAP_IM_TG_ARG_OPTIONAL),
    CMD("pin", "[text|last]", "[текст|last]", "Pin important context", "Закрепить важный контекст",
        CAP_IM_TG_CMD_CAT_MEMORY, cap_im_tg_cmd_pin, CAP_IM_TG_REQ_MEMORY,
        CAP_IM_TG_ARG_OPTIONAL),
    CMD("compact", "[count|clear]", "[число|clear]", "Compact the dialog context",
        "Сжать контекст диалога", CAP_IM_TG_CMD_CAT_DIALOG, cap_im_tg_cmd_compact,
        CAP_IM_TG_REQ_MEMORY, CAP_IM_TG_ARG_OPTIONAL),
    CMD("health", "", "", "Compact health report", "Краткий отчёт о состоянии",
        CAP_IM_TG_CMD_CAT_SYSTEM, cap_im_tg_cmd_health, 0, CAP_IM_TG_ARG_OPTIONAL),

    CMD("tools", "", "", "Available agent tools", "Доступные инструменты агента",
        CAP_IM_TG_CMD_CAT_SYSTEM, cap_im_tg_cmd_tools, CAP_IM_TG_REQ_TOOLS, CAP_IM_TG_ARG_OPTIONAL),
    CMD("system", "", "", "CPU, RAM, flash and network", "CPU, RAM, Flash и сеть",
        CAP_IM_TG_CMD_CAT_SYSTEM, cap_im_tg_cmd_system, CAP_IM_TG_REQ_SYSTEM, CAP_IM_TG_ARG_OPTIONAL),
    CMD("diagnostics", "[json|full]", "[json|full]", "Compact diagnostics report; json/full modes", "Компактный отчёт диагностики; режимы json/full",
        CAP_IM_TG_CMD_CAT_SYSTEM, cap_im_tg_cmd_diagnostics, CAP_IM_TG_REQ_SYSTEM, CAP_IM_TG_ARG_OPTIONAL),
    CMD("version", "", "", "Firmware, commit and ESP-IDF", "Прошивка, commit и ESP-IDF",
        CAP_IM_TG_CMD_CAT_SYSTEM, cap_im_tg_cmd_version, CAP_IM_TG_REQ_SYSTEM, CAP_IM_TG_ARG_OPTIONAL),
    CMD("reboot", "", "", "Reboot the device", "Перезагрузить устройство",
        CAP_IM_TG_CMD_CAT_SYSTEM, cap_im_tg_cmd_reboot, CAP_IM_TG_REQ_SYSTEM, CAP_IM_TG_ARG_OPTIONAL),
};

#undef CMD

/* ------------------------------------------------------------------------ */
/* Pending free-text dialogs                                                */
/* ------------------------------------------------------------------------ */

static struct {
    cap_im_tg_pending_t kind;
    int64_t expires_ms;
} s_pending;

void cap_im_tg_pending_set(cap_im_tg_pending_t kind)
{
    s_pending.kind = kind;
    s_pending.expires_ms = cap_im_tg_now_ms() + CAP_IM_TG_PENDING_TTL_MS;
}

cap_im_tg_pending_t cap_im_tg_pending_get(void)
{
    if (s_pending.kind != CAP_IM_TG_PENDING_NONE &&
            cap_im_tg_now_ms() > s_pending.expires_ms) {
        s_pending.kind = CAP_IM_TG_PENDING_NONE;
    }
    return s_pending.kind;
}

void cap_im_tg_pending_clear(void)
{
    s_pending.kind = CAP_IM_TG_PENDING_NONE;
    s_pending.expires_ms = 0;
}

static const char *cap_im_tg_pending_command(cap_im_tg_pending_t kind)
{
    switch (kind) {
    case CAP_IM_TG_PENDING_RENAME:
        return "rename";
    case CAP_IM_TG_PENDING_REMIND:
        return "remind";
    case CAP_IM_TG_PENDING_TOKENS:
        return "tokens";
    case CAP_IM_TG_PENDING_MODEL:
        return "model";
    case CAP_IM_TG_PENDING_REMEMBER:
        return "remember";
    case CAP_IM_TG_PENDING_FORGET:
        return "forget";
    case CAP_IM_TG_PENDING_SCHEDULE:
        return "schedule";
    case CAP_IM_TG_PENDING_TASK_EDIT:
        return "task_edit";
    default:
        return NULL;
    }
}

/* ------------------------------------------------------------------------ */
/* Registry access                                                          */
/* ------------------------------------------------------------------------ */

size_t cap_im_tg_command_count(void)
{
    return sizeof(s_commands) / sizeof(s_commands[0]);
}

const cap_im_tg_command_t *cap_im_tg_command_at(size_t index)
{
    return index < cap_im_tg_command_count() ? &s_commands[index] : NULL;
}

const cap_im_tg_command_t *cap_im_tg_command_find(const char *id)
{
    if (!id) {
        return NULL;
    }
    for (size_t i = 0; i < cap_im_tg_command_count(); i++) {
        if (strcmp(s_commands[i].id, id) == 0) {
            return &s_commands[i];
        }
    }
    return NULL;
}

bool cap_im_tg_command_has_capability(const char *cap_id)
{
    if (!cap_id) {
        return false;
    }
    return claw_cap_group_exists(cap_id) || claw_cap_find(cap_id) != NULL;
}

static esp_err_t cap_im_tg_skills_probe_cb(const claw_skill_catalog_entry_t *entry,
                                           void *user_ctx)
{
    bool *found = user_ctx;

    (void)entry;
    if (found) {
        *found = true;
    }
    return ESP_OK;
}

static bool cap_im_tg_skills_ready(void)
{
    /* Returns ESP_ERR_INVALID_STATE until claw_skill_init() has run. An empty
     * but initialized catalog still answers ESP_OK, which is what we need. */
    bool found = false;

    return claw_skill_foreach_catalog_entry(cap_im_tg_skills_probe_cb, &found) == ESP_OK;
}

static bool cap_im_tg_tools_ready(void)
{
    claw_cap_list_t list = claw_cap_list();

    return list.count > 0;
}

bool cap_im_tg_command_available(const cap_im_tg_command_t *cmd)
{
    if (!cmd) {
        return false;
    }
    if (cmd->requirements & CAP_IM_TG_REQ_SESSION) {
        if (!claw_session_mgr_is_configured()) {
            return false;
        }
    }
    if (cmd->requirements & CAP_IM_TG_REQ_LLM) {
        if (!cap_im_tg_command_has_capability("cap_llm_config")) {
            return false;
        }
    }
    if (cmd->requirements & CAP_IM_TG_REQ_MEMORY) {
        if (!claw_memory_is_ready()) {
            return false;
        }
    }
    if (cmd->requirements & CAP_IM_TG_REQ_SKILLS) {
        if (!cap_im_tg_skills_ready()) {
            return false;
        }
    }
    if (cmd->requirements & CAP_IM_TG_REQ_SCHEDULER) {
        if (!cap_im_tg_command_has_capability("scheduler_list")) {
            return false;
        }
    }
    if (cmd->requirements & CAP_IM_TG_REQ_FILES) {
        const char *root = claw_paths_get(CLAW_PATH_DATA);

        if (!root || !root[0]) {
            return false;
        }
    }
    if (cmd->requirements & CAP_IM_TG_REQ_SYSTEM) {
        if (!cap_im_tg_command_has_capability("cap_system")) {
            return false;
        }
    }
    if (cmd->requirements & CAP_IM_TG_REQ_SEARCH) {
        if (!cap_im_tg_command_has_capability("web_search")) {
            return false;
        }
    }
    if (cmd->requirements & CAP_IM_TG_REQ_TOOLS) {
        if (!cap_im_tg_tools_ready()) {
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------------ */
/* Reply / capability helpers                                               */
/* ------------------------------------------------------------------------ */

esp_err_t cap_im_tg_reply(const cap_im_tg_cmd_ctx_t *ctx, const char *text)
{
    if (!ctx || !text) {
        return ESP_ERR_INVALID_ARG;
    }
    return cap_im_tg_api_send_text(ctx->chat_id, text);
}

esp_err_t cap_im_tg_reply_kb(const cap_im_tg_cmd_ctx_t *ctx,
                             const char *text,
                             const char *reply_markup_json)
{
    if (!ctx || !text) {
        return ESP_ERR_INVALID_ARG;
    }
    return cap_im_tg_api_send_markup(ctx->chat_id, text, reply_markup_json);
}

esp_err_t cap_im_tg_call_cap(const char *cap_id,
                             const char *input_json,
                             char *output,
                             size_t output_size)
{
    claw_cap_call_context_t call = {0};
    char session_id[CLAW_SESSION_MGR_ID_SIZE];

    if (!cap_id || !output || output_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    call.caller = CLAW_CAP_CALLER_SYSTEM;
    call.channel = "telegram";
    call.chat_id = cap_im_tg_admin_id();
    call.core = claw_agent_mgr_get_root_core();
    if (cap_im_tg_current_session(session_id, sizeof(session_id)) == ESP_OK) {
        call.session_id = session_id;
    }
    output[0] = '\0';
    return claw_cap_call(cap_id, input_json ? input_json : "{}", &call, output, output_size);
}

esp_err_t cap_im_tg_current_session(char *buf, size_t size)
{
    claw_session_mgr_alias_map_t map = {0};
    size_t len = 0;
    esp_err_t err;

    if (!buf || size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    buf[0] = '\0';
    if (!claw_session_mgr_is_configured()) {
        return ESP_ERR_INVALID_STATE;
    }
    err = claw_session_mgr_list_chat_sessions(0, "telegram", cap_im_tg_admin_id(), &map);
    if (err != ESP_OK) {
        return err;
    }
    return claw_session_mgr_resolve_chat_session_id(0,
                                                    "telegram",
                                                    cap_im_tg_admin_id(),
                                                    map.current_alias,
                                                    buf,
                                                    size,
                                                    &len);
}

/* ------------------------------------------------------------------------ */
/* Dispatch                                                                 */
/* ------------------------------------------------------------------------ */

static esp_err_t cap_im_tg_run_command(const char *chat_id,
                                       const char *user_id,
                                       const char *message_id,
                                       const cap_im_tg_command_t *cmd,
                                       const char *args,
                                       cap_im_tg_lang_t lang,
                                       bool from_callback,
                                       bool from_pending,
                                       bool confirmed)
{
    cap_im_tg_cmd_ctx_t ctx = {
        .chat_id = chat_id,
        .user_id = user_id,
        .message_id = message_id ? message_id : "",
        .command = cmd->id,
        .args = args ? args : "",
        .lang = lang,
        .from_callback = from_callback,
        .from_pending = from_pending,
        .confirmed = confirmed,
    };
    char usage[192];
    const char *hint;
    esp_err_t err;

    if (!cap_im_tg_command_available(cmd)) {
        return cap_im_tg_api_send_text(chat_id, cap_im_tg_tr(lang, CAP_IM_TG_STR_ERR_NOT_AVAILABLE));
    }
    /* Telegram caps the command name, so an argument is required when the
     * registry says the command cannot work without one. Handlers still get
     * the chance to open a dialog: they decide what a missing value means. */
    err = cmd->handler(&ctx);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "command /%s failed: %s", cmd->id, esp_err_to_name(err));
        hint = cap_im_tg_command_args_hint(cmd, lang);
        if (hint && hint[0]) {
            cap_im_tg_fmt(usage, sizeof(usage), lang, CAP_IM_TG_STR_ERR_ARGS, hint);
        } else {
            cap_im_tg_fmt(usage, sizeof(usage), lang, CAP_IM_TG_STR_ERR_GENERIC);
        }
        (void)cap_im_tg_api_send_text(chat_id, usage);
    }
    return err;
}

bool cap_im_tg_registry_dispatch(const char *chat_id,
                                 const char *user_id,
                                 const char *message_id,
                                 const char *command,
                                 const char *args,
                                 cap_im_tg_lang_t lang,
                                 bool from_callback)
{
    const cap_im_tg_command_t *cmd;

    if (!chat_id || !command) {
        return false;
    }
    cmd = cap_im_tg_command_find(command);
    if (!cmd) {
        return false;
    }
    (void)cap_im_tg_run_command(chat_id,
                                user_id,
                                message_id,
                                cmd,
                                args,
                                lang,
                                from_callback,
                                false,
                                false);
    return true;
}

/* ------------------------------------------------------------------------ */
/* Callback routing                                                         */
/* ------------------------------------------------------------------------ */

typedef void (*cap_im_tg_cb_handler_fn)(const cap_im_tg_cmd_ctx_t *ctx,
                                        const char *verb,
                                        const char *arg);

/* Handlers that own a callback namespace. */
void cap_im_tg_cmd_dialog_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                   const char *verb,
                                   const char *arg);
void cap_im_tg_cmd_llm_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                const char *verb,
                                const char *arg);
void cap_im_tg_cmd_skill_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                  const char *verb,
                                  const char *arg);
void cap_im_tg_cmd_sched_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                  const char *verb,
                                  const char *arg);
void cap_im_tg_cmd_files_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                  const char *verb,
                                  const char *arg);
void cap_im_tg_cmd_system_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                   const char *verb,
                                   const char *arg);
void cap_im_tg_cmd_memory_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                   const char *verb,
                                   const char *arg);

static void cap_im_tg_cb_settings(const cap_im_tg_cmd_ctx_t *ctx,
                                  const char *verb,
                                  const char *arg)
{
    cap_im_tg_ui_config_t config = cap_im_tg_ui_config();

    if (strcmp(verb, "lang") == 0) {
        if (strcmp(arg, "auto") == 0) {
            config.language = CAP_IM_TG_LANGUAGE_AUTO;
        } else if (strcmp(arg, "ru") == 0) {
            config.language = CAP_IM_TG_LANGUAGE_RU;
        } else if (strcmp(arg, "en") == 0) {
            config.language = CAP_IM_TG_LANGUAGE_EN;
        } else {
            return;
        }
        (void)cap_im_tg_ui_config_save(&config);
        cap_im_tg_cmd_language(ctx);
        return;
    }
    if (strcmp(verb, "lp") == 0) {
        config.live_progress = strcmp(arg, "1") == 0;
        (void)cap_im_tg_ui_config_save(&config);
        cap_im_tg_cmd_settings(ctx);
        return;
    }
    if (strcmp(verb, "nt") == 0) {
        config.notifications = strcmp(arg, "1") == 0;
        (void)cap_im_tg_ui_config_save(&config);
        cap_im_tg_cmd_settings(ctx);
        return;
    }
    if (strcmp(verb, "qa") == 0) {
        config.quick_actions = strcmp(arg, "1") == 0;
        (void)cap_im_tg_ui_config_save(&config);
        if (!config.quick_actions) cap_im_tg_clear_quick_actions();
        cap_im_tg_cmd_settings(ctx);
        return;
    }
    if (strcmp(verb, "menu") == 0) {
        if (strcmp(arg, "refresh") == 0) {
            esp_err_t err = cap_im_tg_request_command_sync(true);

            if (err != ESP_OK) {
                ESP_LOGW(TAG, "command sync request failed: %s", esp_err_to_name(err));
            }
            /* Re-render the same menu; registration status appears in it. */
            cap_im_tg_cmd_settings(ctx);
            return;
        }
        cap_im_tg_cmd_settings(ctx);
        return;
    }
}

static void cap_im_tg_cb_confirm(const cap_im_tg_cmd_ctx_t *ctx,
                                 const char *verb,
                                 const char *arg)
{
    char action[24] = {0};
    char args[CAP_IM_TG_ARGS_MAX] = {0};
    /* Builders use cfm:<token>; retain support for cfm:<verb>:<token>. */
    const char *token = arg && arg[0] ? arg : verb;
    int result = cap_im_tg_confirm_take(token, action, sizeof(action), args, sizeof(args));

    if (result == CAP_IM_TG_CB_EXPIRED) {
        (void)cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_PENDING_EXPIRED));
        return;
    }
    if (result != CAP_IM_TG_CB_OK || !action[0]) {
        (void)cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_GENERIC));
        return;
    }
    const cap_im_tg_command_t *cmd = cap_im_tg_command_find(action);

    if (!cmd) {
        (void)cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_GENERIC));
        return;
    }
    (void)cap_im_tg_run_command(ctx->chat_id,
                                ctx->user_id,
                                ctx->message_id,
                                cmd,
                                args,
                                ctx->lang,
                                true,
                                false,
                                true);
}

void cap_im_tg_registry_handle_callback(const char *chat_id,
                                        const char *user_id,
                                        const char *message_id,
                                        const char *callback_id,
                                        const char *data,
                                        cap_im_tg_lang_t lang)
{
    cap_im_tg_cmd_ctx_t ctx = {
        .chat_id = chat_id,
        .user_id = user_id,
        .message_id = message_id ? message_id : "",
        .command = "",
        .args = "",
        .lang = lang,
        .from_callback = true,
        .from_pending = false,
        .confirmed = false,
    };
    char buffer[CAP_IM_TG_CALLBACK_DATA_MAX + 1];
    char *ns;
    char *verb;
    char *arg = "";
    char *separator;

    if (!chat_id || !data || !data[0]) {
        (void)cap_im_tg_api_answer_callback(callback_id, NULL, false);
        return;
    }
    strlcpy(buffer, data, sizeof(buffer));
    ns = buffer;
    separator = strchr(ns, ':');
    if (!separator) {
        (void)cap_im_tg_api_answer_callback(callback_id, NULL, false);
        return;
    }
    *separator = '\0';
    verb = separator + 1;
    separator = strchr(verb, ':');
    if (separator) {
        *separator = '\0';
        arg = separator + 1;
    }
    (void)cap_im_tg_api_answer_callback(callback_id, NULL, false);

    if (cap_im_tg_ui_callback_expired(&ctx)) {
        (void)cap_im_tg_ui_close(&ctx, cap_im_tg_tr(lang, CAP_IM_TG_STR_PENDING_EXPIRED));
        return;
    }
    if (strcmp(ns, "prg") == 0) {
        if (strcmp(verb, "stop") == 0) {
            ctx.args = arg;
            (void)cap_im_tg_cmd_stop(&ctx);
        }
        return;
    }
    if (strcmp(ns, "cfg") == 0) {
        cap_im_tg_cb_settings(&ctx, verb, arg);
        return;
    }
    if (strcmp(ns, "cfm") == 0) {
        cap_im_tg_cb_confirm(&ctx, verb, arg);
        return;
    }
    if (strcmp(ns, "dlg") == 0) {
        cap_im_tg_cmd_dialog_callback(&ctx, verb, arg);
        return;
    }
    if (strcmp(ns, "llm") == 0) {
        cap_im_tg_cmd_llm_callback(&ctx, verb, arg);
        return;
    }
    if (strcmp(ns, "skl") == 0) {
        cap_im_tg_cmd_skill_callback(&ctx, verb, arg);
        return;
    }
    if (strcmp(ns, "sch") == 0) {
        cap_im_tg_cmd_sched_callback(&ctx, verb, arg);
        return;
    }
    if (strcmp(ns, "fil") == 0) {
        cap_im_tg_cmd_files_callback(&ctx, verb, arg);
        return;
    }
    if (strcmp(ns, "sys") == 0) {
        cap_im_tg_cmd_system_callback(&ctx, verb, arg);
        return;
    }
    if (strcmp(ns, "mem") == 0) {
        cap_im_tg_cmd_memory_callback(&ctx, verb, arg);
        return;
    }
    if (strcmp(ns, "auto") == 0) {
        cap_im_tg_cmd_automation_callback(&ctx, verb, arg);
        return;
    }
    if (strcmp(ns, "ntf") == 0) {
        cap_im_tg_cmd_notifications_callback(&ctx, verb, arg);
        return;
    }
    if (strcmp(ns, "pin") == 0) {
        cap_im_tg_cmd_pin_callback(&ctx, verb, arg);
        return;
    }
    if (strcmp(ns, "exp") == 0) {
        cap_im_tg_cmd_context_callback(&ctx, verb, arg);
        return;
    }
    ESP_LOGW(TAG, "unknown callback namespace '%s'", ns);
}

void cap_im_tg_registry_reset(void)
{
    cap_im_tg_pending_clear();
}

/* ------------------------------------------------------------------------ */
/* Free-text continuation of a pending dialog                               */
/* ------------------------------------------------------------------------ */

bool cap_im_tg_registry_continue_pending(const char *chat_id,
                                         const char *user_id,
                                         const char *message_id,
                                         const char *text,
                                         cap_im_tg_lang_t lang)
{
    cap_im_tg_pending_t pending = cap_im_tg_pending_get();
    const char *command;
    const cap_im_tg_command_t *cmd;

    if (pending == CAP_IM_TG_PENDING_NONE) {
        return false;
    }
    command = cap_im_tg_pending_command(pending);
    if (!command) {
        cap_im_tg_pending_clear();
        return false;
    }
    cmd = cap_im_tg_command_find(command);
    if (!cmd) {
        cap_im_tg_pending_clear();
        return false;
    }
    if (!text || !text[0]) {
        cap_im_tg_reply(&(cap_im_tg_cmd_ctx_t){ .chat_id = chat_id, .lang = lang },
                        cap_im_tg_tr(lang, CAP_IM_TG_STR_PENDING_CANCELLED));
        cap_im_tg_pending_clear();
        return true;
    }
    cap_im_tg_pending_clear();
    (void)cap_im_tg_run_command(chat_id, user_id, message_id, cmd, text, lang, false, true, false);
    return true;
}
