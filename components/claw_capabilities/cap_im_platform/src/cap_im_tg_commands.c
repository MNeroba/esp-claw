/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "cap_im_tg_commands.h"
#include "cap_im_tg.h"

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "cap_skill_mgr.h"
#include "claw_agent_mgr.h"
#include "claw_core.h"
#include "claw_paths.h"
#include "claw_session_mgr.h"
#include "claw_skill.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"

static const char *TAG = "cap_im_tg_cmd";

#define CAP_IM_TG_SKILL_PATH_SIZE 512
#define CAP_IM_TG_SKILL_MAX_BYTES (32 * 1024)

static const char *cap_im_tg_skip_spaces(const char *text)
{
    while (text && (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n')) {
        text++;
    }
    return text ? text : "";
}

static bool cap_im_tg_read_token(const char **cursor, char *token, size_t token_size)
{
    const char *start;
    size_t len = 0;

    if (!cursor || !token || token_size == 0) {
        return false;
    }
    start = cap_im_tg_skip_spaces(*cursor);
    while (start[len] && start[len] != ' ' && start[len] != '\t' &&
            start[len] != '\r' && start[len] != '\n') {
        len++;
    }
    if (len == 0 || len >= token_size) {
        token[0] = '\0';
        return false;
    }
    memcpy(token, start, len);
    token[len] = '\0';
    *cursor = start + len;
    return true;
}

static esp_err_t cap_im_tg_get_current_session(const char *chat_id,
                                               claw_session_mgr_alias_map_t *out_map,
                                               char *session_id,
                                               size_t session_id_size)
{
    size_t session_id_len = 0;
    esp_err_t err;

    if (!chat_id || !out_map || !session_id || session_id_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    err = claw_session_mgr_list_chat_sessions(0, "telegram", chat_id, out_map);
    if (err != ESP_OK) {
        return err;
    }
    return claw_session_mgr_resolve_chat_session_id(0,
                                                    "telegram",
                                                    chat_id,
                                                    out_map->current_alias,
                                                    session_id,
                                                    session_id_size,
                                                    &session_id_len);
}

static esp_err_t cap_im_tg_ensure_directory(const char *path)
{
    struct stat st = {0};

    if (!path || !path[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    if (mkdir(path, 0775) == 0) {
        return ESP_OK;
    }
    if (errno != EEXIST || stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t cap_im_tg_skill_dir_path(const char *root_name,
                                          const char *skill_id,
                                          char *out_path,
                                          size_t out_path_size)
{
    char root_path[CAP_IM_TG_SKILL_PATH_SIZE];
    int written;
    esp_err_t err;

    if (!root_name || !skill_id || !claw_skill_id_is_valid(skill_id) ||
            !out_path || out_path_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    err = claw_paths_join(CLAW_PATH_DATA, root_name, root_path, sizeof(root_path));
    if (err != ESP_OK) {
        return err;
    }
    written = snprintf(out_path, out_path_size, "%s/%s", root_path, skill_id);
    return written >= 0 && (size_t)written < out_path_size ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

static esp_err_t cap_im_tg_validate_instruction_only_draft(const char *draft_dir)
{
    DIR *dir = opendir(draft_dir);
    struct dirent *entry;
    bool saw_skill_md = false;
    esp_err_t err = ESP_OK;

    if (!dir) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    while ((entry = readdir(dir)) != NULL) {
        char file_path[CAP_IM_TG_SKILL_PATH_SIZE];
        struct stat st = {0};
        int written;

        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        if (strcmp(entry->d_name, "SKILL.md") != 0 || saw_skill_md) {
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        written = snprintf(file_path, sizeof(file_path), "%s/SKILL.md", draft_dir);
        if (written < 0 || (size_t)written >= sizeof(file_path) ||
                stat(file_path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
                (size_t)st.st_size > CAP_IM_TG_SKILL_MAX_BYTES) {
            err = ESP_ERR_INVALID_SIZE;
            break;
        }
        saw_skill_md = true;
    }
    closedir(dir);
    return err != ESP_OK ? err : (saw_skill_md ? ESP_OK : ESP_ERR_NOT_FOUND);
}

typedef struct {
    const char *skill_id;
    bool found;
} cap_im_tg_skill_lookup_t;

static esp_err_t cap_im_tg_find_skill(const claw_skill_catalog_entry_t *entry, void *user_ctx)
{
    cap_im_tg_skill_lookup_t *lookup = user_ctx;

    if (entry && lookup && entry->id && strcmp(entry->id, lookup->skill_id) == 0) {
        lookup->found = true;
    }
    return ESP_OK;
}

static esp_err_t cap_im_tg_skill_id_exists(const char *skill_id, bool *out_exists)
{
    cap_im_tg_skill_lookup_t lookup = { .skill_id = skill_id, .found = false };
    esp_err_t err;

    if (!skill_id || !out_exists) {
        return ESP_ERR_INVALID_ARG;
    }
    err = claw_skill_foreach_catalog_entry(cap_im_tg_find_skill, &lookup);
    if (err == ESP_OK) {
        *out_exists = lookup.found;
    }
    return err;
}

static void cap_im_tg_handle_skill_command(const char *chat_id,
                                          const char *admin_user_id,
                                          const char *message_id,
                                          const char *subcommand,
                                          const char *argument,
                                          cap_im_tg_command_publish_fn publish)
{
    char draft_dir[CAP_IM_TG_SKILL_PATH_SIZE];
    char path[CAP_IM_TG_SKILL_PATH_SIZE];
    char reply[1024];
    struct stat st = {0};
    esp_err_t err;

    if (strcmp(subcommand, "list") == 0) {
        char draft_root[CAP_IM_TG_SKILL_PATH_SIZE];
        DIR *dir;
        struct dirent *entry;
        size_t used;
        size_t count = 0;

        if (argument[0]) {
            cap_im_tg_send_text(chat_id, "Использование: /skill list");
            return;
        }
        err = claw_paths_join(CLAW_PATH_DATA, "skill-drafts", draft_root, sizeof(draft_root));
        if (err != ESP_OK || !(dir = opendir(draft_root))) {
            cap_im_tg_send_text(chat_id, "Черновиков навыков пока нет.");
            return;
        }
        used = (size_t)snprintf(reply, sizeof(reply), "Черновики навыков:");
        while ((entry = readdir(dir)) != NULL && count < 24) {
            char child[CAP_IM_TG_SKILL_PATH_SIZE];
            int written;

            if (entry->d_name[0] == '.' || !claw_skill_id_is_valid(entry->d_name)) {
                continue;
            }
            written = snprintf(child, sizeof(child), "%s/%s", draft_root, entry->d_name);
            if (written < 0 || (size_t)written >= sizeof(child) ||
                    stat(child, &st) != 0 || !S_ISDIR(st.st_mode)) {
                continue;
            }
            if (used < sizeof(reply) - 1) {
                written = snprintf(reply + used, sizeof(reply) - used, "\n• %s", entry->d_name);
                if (written > 0) {
                    used += (size_t)written < sizeof(reply) - used ? (size_t)written : sizeof(reply) - used - 1;
                }
            }
            count++;
        }
        closedir(dir);
        if (count == 0) {
            cap_im_tg_send_text(chat_id, "Черновиков навыков пока нет.");
        } else {
            cap_im_tg_send_text(chat_id, reply);
        }
        return;
    }

    if (strcmp(subcommand, "save") == 0) {
        static const char *prompt_format =
            "Администратор просит сохранить повторяемый процесс из текущего диалога как ЧЕРНОВИК runtime Skill с ID `%s`. "
            "Активируй системный skill_creator и следуй его формату. Сохрани единственный файл SKILL.md в каталоге "
            "`<DATA_ROOT>/skill-drafts/%s/`, используя resolve_draft_root.lua для получения DATA_ROOT. "
            "Сделай навык инструкционным, без скриптов и дополнительных файлов. Не записывай его в каталог skills, "
            "не вызывай publish_skill или remove_skill и не активируй черновик. После записи покажи полный текст SKILL.md, "
            "назови ID и сообщи, что администратор может проверить его командой /skill show %s и сохранить командой /skill approve %s.";
        char *prompt = NULL;
        int prompt_len;
        bool skill_exists = false;

        if (!claw_skill_id_is_valid(argument)) {
            cap_im_tg_send_text(chat_id, "Укажите ASCII-ID: /skill save my_workflow");
            return;
        }
        err = cap_im_tg_skill_id_exists(argument, &skill_exists);
        if (err != ESP_OK) {
            cap_im_tg_send_text(chat_id, "Каталог Skills пока недоступен. Повторите позже.");
            return;
        }
        if (skill_exists) {
            cap_im_tg_send_text(chat_id, "Такой Skill уже существует. Выберите новый ID.");
            return;
        }
        err = cap_im_tg_skill_dir_path("skill-drafts", argument, draft_dir, sizeof(draft_dir));
        if (err != ESP_OK) {
            cap_im_tg_send_text(chat_id, "Не удалось определить путь для черновика.");
            return;
        }
        if (stat(draft_dir, &st) == 0) {
            cap_im_tg_send_text(chat_id, "Черновик с таким ID уже существует. Используйте другой ID или сначала удалите этот черновик.");
            return;
        }
        if (errno != ENOENT) {
            cap_im_tg_send_text(chat_id, "Не удалось проверить каталог черновика.");
            return;
        }
        prompt_len = snprintf(NULL, 0, prompt_format, argument, argument, argument, argument);
        if (prompt_len < 0) {
            cap_im_tg_send_text(chat_id, "Не удалось подготовить запрос на создание черновика.");
            return;
        }
        prompt = malloc((size_t)prompt_len + 1);
        if (!prompt) {
            cap_im_tg_send_text(chat_id, "Недостаточно памяти, чтобы подготовить черновик.");
            return;
        }
        if (snprintf(prompt,
                     (size_t)prompt_len + 1,
                     prompt_format,
                     argument, argument, argument, argument) != prompt_len) {
            free(prompt);
            cap_im_tg_send_text(chat_id, "Не удалось подготовить запрос на создание черновика.");
            return;
        }
        err = publish(chat_id, admin_user_id, message_id, prompt);
        free(prompt);
        if (err != ESP_OK) {
            cap_im_tg_send_text(chat_id, "Не удалось передать запрос агенту. Повторите позже.");
        }
        return;
    }

    if (!claw_skill_id_is_valid(argument)) {
        cap_im_tg_send_text(chat_id, "Укажите ID навыка. Команды: /skill show ID, /skill approve ID, /skill discard ID.");
        return;
    }
    err = cap_im_tg_skill_dir_path("skill-drafts", argument, draft_dir, sizeof(draft_dir));
    if (err != ESP_OK) {
        cap_im_tg_send_text(chat_id, "Не удалось определить путь для черновика.");
        return;
    }

    if (strcmp(subcommand, "show") == 0) {
        FILE *file;
        long file_size;
        char *contents;
        char *document;
        size_t prefix_len;

        struct stat draft_st = {0};
        if (stat(draft_dir, &draft_st) != 0 || !S_ISDIR(draft_st.st_mode) ||
                snprintf(path, sizeof(path), "%s/SKILL.md", draft_dir) < 0 ||
                stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
                (size_t)st.st_size > CAP_IM_TG_SKILL_MAX_BYTES) {
            cap_im_tg_send_text(chat_id, "Черновик не найден или его SKILL.md слишком велик.");
            return;
        }
        file_size = st.st_size;
        contents = calloc(1, (size_t)file_size + 1);
        if (!contents) {
            cap_im_tg_send_text(chat_id, "Недостаточно памяти, чтобы прочитать черновик.");
            return;
        }
        file = fopen(path, "rb");
        if (!file || fread(contents, 1, (size_t)file_size, file) != (size_t)file_size) {
            if (file) {
                fclose(file);
            }
            free(contents);
            cap_im_tg_send_text(chat_id, "Не удалось прочитать SKILL.md черновика.");
            return;
        }
        fclose(file);
        prefix_len = (size_t)snprintf(NULL, 0, "Черновик Skill `%s`:\n\n", argument);
        document = calloc(1, prefix_len + (size_t)file_size + 1);
        if (!document) {
            free(contents);
            cap_im_tg_send_text(chat_id, "Недостаточно памяти, чтобы подготовить просмотр.");
            return;
        }
        snprintf(document, prefix_len + 1, "Черновик Skill `%s`:\n\n", argument);
        memcpy(document + prefix_len, contents, (size_t)file_size);
        cap_im_tg_send_text(chat_id, document);
        free(document);
        free(contents);
        return;
    }

    if (strcmp(subcommand, "approve") == 0) {
        char skills_root[CAP_IM_TG_SKILL_PATH_SIZE];
        char published_dir[CAP_IM_TG_SKILL_PATH_SIZE];
        bool skill_exists = false;

        if (argument[0]) {
            const char *extra = cap_im_tg_skip_spaces(argument);
            if (*extra) {
                cap_im_tg_send_text(chat_id, "Использование: /skill approve ID");
                return;
            }
        }
        err = cap_im_tg_validate_instruction_only_draft(draft_dir);
        if (err != ESP_OK) {
            cap_im_tg_send_text(chat_id, "Не удалось подтвердить черновик: допускается только один обычный файл SKILL.md размером до 32 КБ.");
            return;
        }
        err = cap_im_tg_skill_id_exists(argument, &skill_exists);
        if (err != ESP_OK || skill_exists) {
            cap_im_tg_send_text(chat_id, skill_exists ?
                                "Такой Skill уже существует. Команда не перезаписывает Skills." :
                                "Каталог Skills пока недоступен. Повторите позже.");
            return;
        }
        if (claw_paths_join(CLAW_PATH_DATA, "skills", skills_root, sizeof(skills_root)) != ESP_OK ||
                cap_im_tg_ensure_directory(skills_root) != ESP_OK ||
                cap_im_tg_skill_dir_path("skills", argument, published_dir, sizeof(published_dir)) != ESP_OK) {
            cap_im_tg_send_text(chat_id, "Не удалось подготовить каталог опубликованных навыков.");
            return;
        }
        if (stat(published_dir, &st) == 0) {
            cap_im_tg_send_text(chat_id, "Навык с таким ID уже существует. Существующие навыки команда не перезаписывает.");
            return;
        }
        if (rename(draft_dir, published_dir) != 0) {
            cap_im_tg_send_text(chat_id, "Не удалось перенести черновик в каталог навыков.");
            return;
        }
        err = cap_skill_mgr_publish_admin_approved(argument);
        if (err != ESP_OK) {
            if (rename(published_dir, draft_dir) != 0) {
                ESP_LOGE(TAG, "Skill draft rollback failed: id=%s", argument);
            }
            (void)claw_skill_reload_registry();
            cap_im_tg_send_text(chat_id, "Публикация не прошла проверку формата. Черновик возвращён в очередь; исправьте его и попробуйте снова.");
            return;
        }
        snprintf(reply, sizeof(reply), "Skill `%s` сохранён и опубликован.", argument);
        cap_im_tg_send_text(chat_id, reply);
        return;
    }

    if (strcmp(subcommand, "discard") == 0) {
        err = cap_im_tg_validate_instruction_only_draft(draft_dir);
        if (err == ESP_OK) {
            int written = snprintf(path, sizeof(path), "%s/SKILL.md", draft_dir);
            err = written >= 0 && (size_t)written < sizeof(path) &&
                  unlink(path) == 0 && rmdir(draft_dir) == 0 ? ESP_OK : ESP_FAIL;
        }
        if (err == ESP_OK) {
            snprintf(reply, sizeof(reply), "Черновик `%s` удалён.", argument);
            cap_im_tg_send_text(chat_id, reply);
        } else {
            cap_im_tg_send_text(chat_id, "Удалить можно только черновик с единственным файлом SKILL.md; проверьте его каталог вручную.");
        }
        return;
    }

    cap_im_tg_send_text(chat_id, "Команды навыков: /skill save ID, /skill list, /skill show ID, /skill approve ID, /skill discard ID.");
}

static bool cap_im_tg_try_handle_command(const char *chat_id,
                                         const char *admin_user_id,
                                         const char *message_id,
                                         const char *text,
                                         cap_im_tg_command_publish_fn publish)
{
    const char *cursor = cap_im_tg_skip_spaces(text);
    char command[48];
    char reply[256];
    const char *args;

    if (!cursor[0] || cursor[0] != '/') {
        return false;
    }
    if (!cap_im_tg_read_token(&cursor, command, sizeof(command))) {
        cap_im_tg_send_text(chat_id, "Неизвестная команда. Отправьте /help.");
        return true;
    }
    char *mention = strchr(command, '@');
    if (mention) {
        *mention = '\0';
    }
    args = cap_im_tg_skip_spaces(cursor);

    if (strcmp(command, "/help") == 0) {
        if (args[0]) {
            cap_im_tg_send_text(chat_id, "Использование: /help");
        } else {
            cap_im_tg_send_text(chat_id,
                                "Команды ESP-Claw:\n"
                                "/help — список команд\n"
                                "/status — состояние устройства и сессии\n"
                                "/new — начать новую сессию\n"
                                "/stop — остановить текущий ответ\n"
                                "/skill save ID — подготовить черновик Skill по текущему диалогу\n"
                                "/skill list — список черновиков\n"
                                "/skill show ID — посмотреть черновик\n"
                                "/skill approve ID — сохранить и опубликовать черновик\n"
                                "/skill discard ID — удалить черновик");
        }
        return true;
    }
    if (strcmp(command, "/status") == 0) {
        claw_session_mgr_alias_map_t map = {0};
        char session_id[CLAW_SESSION_MGR_ID_SIZE] = {0};
        claw_core_handle_t core = claw_agent_mgr_get_root_core();
        claw_core_agent_loop_phase_t phase = core ? claw_core_get_agent_loop_phase(core) : CLAW_CORE_AGENT_LOOP_PHASE_IDLE;
        int64_t uptime_minutes = (esp_timer_get_time() / 1000LL) / 60000;
        esp_err_t err = args[0] ? ESP_ERR_INVALID_ARG : cap_im_tg_get_current_session(chat_id,
                                                                                       &map,
                                                                                       session_id,
                                                                                       sizeof(session_id));
        if (err == ESP_OK) {
            snprintf(reply, sizeof(reply),
                     "ESP-Claw\nСессия: %s\nИИ: %s\nАптайм: %lld ч %lld мин\nСвободная память: %u КБ",
                     map.current_alias,
                     phase == CLAW_CORE_AGENT_LOOP_PHASE_IDLE ? "свободен" : "занят",
                     (long long)(uptime_minutes / 60),
                     (long long)(uptime_minutes % 60),
                     (unsigned int)(esp_get_free_heap_size() / 1024));
        } else {
            snprintf(reply, sizeof(reply), "ESP-Claw\nСессия: недоступна (%s)\nАптайм: %lld ч %lld мин",
                     args[0] ? "лишние аргументы" : "менеджер сессий не готов",
                     (long long)(uptime_minutes / 60),
                     (long long)(uptime_minutes % 60));
        }
        cap_im_tg_send_text(chat_id, reply);
        return true;
    }
    if (strcmp(command, "/new") == 0) {
        char alias[CLAW_SESSION_MGR_ALIAS_MAX + 1];
        esp_err_t err;

        if (args[0]) {
            cap_im_tg_send_text(chat_id, "Использование: /new");
            return true;
        }
        err = claw_session_mgr_new_chat_session(0, "telegram", chat_id, NULL, false,
                                                alias, sizeof(alias));
        if (err == ESP_OK) {
            snprintf(reply, sizeof(reply), "Начата новая сессия: %s", alias);
        } else {
            snprintf(reply, sizeof(reply), "Не удалось создать сессию (%s).", esp_err_to_name(err));
        }
        cap_im_tg_send_text(chat_id, reply);
        return true;
    }
    if (strcmp(command, "/stop") == 0) {
        claw_session_mgr_alias_map_t map = {0};
        char session_id[CLAW_SESSION_MGR_ID_SIZE] = {0};
        claw_core_handle_t core = claw_agent_mgr_get_root_core();
        esp_err_t err;

        if (args[0]) {
            cap_im_tg_send_text(chat_id, "Использование: /stop");
            return true;
        }
        err = core ? cap_im_tg_get_current_session(chat_id, &map, session_id, sizeof(session_id)) : ESP_ERR_INVALID_STATE;
        if (err == ESP_OK) {
            err = claw_core_cancel_session(core, session_id);
        }
        cap_im_tg_send_text(chat_id, err == ESP_OK ? "Останавливаю текущий ответ." :
                            err == ESP_ERR_NOT_FOUND ? "В текущей сессии нет активного ответа." :
                            "Не удалось остановить ответ: проверьте состояние устройства.");
        return true;
    }
    if (strcmp(command, "/skill") == 0) {
        char subcommand[24];
        char argument[CLAW_SKILL_ID_MAX_LEN + 1];

        if (!cap_im_tg_read_token(&args, subcommand, sizeof(subcommand))) {
            cap_im_tg_send_text(chat_id, "Команды навыков: /skill save ID, /skill list, /skill show ID, /skill approve ID, /skill discard ID.");
            return true;
        }
        args = cap_im_tg_skip_spaces(args);
        if (strcmp(subcommand, "list") == 0) {
            cap_im_tg_handle_skill_command(chat_id, admin_user_id, message_id, subcommand, args, publish);
            return true;
        }
        if (!cap_im_tg_read_token(&args, argument, sizeof(argument))) {
            argument[0] = '\0';
        }
        if (*cap_im_tg_skip_spaces(args)) {
            cap_im_tg_send_text(chat_id, "Слишком много аргументов. Использование: /skill <save|show|approve|discard|list> [ID]");
            return true;
        }
        cap_im_tg_handle_skill_command(chat_id, admin_user_id, message_id, subcommand, argument, publish);
        return true;
    }

    cap_im_tg_send_text(chat_id, "Неизвестная команда. Отправьте /help.");
    return true;
}


bool cap_im_tg_commands_handle(const char *chat_id,
                               const char *admin_user_id,
                               const char *message_id,
                               const char *text,
                               cap_im_tg_command_publish_fn publish)
{
    if (!chat_id || !admin_user_id || !message_id || !text || !publish) {
        return false;
    }
    return cap_im_tg_try_handle_command(chat_id, admin_user_id, message_id, text, publish);
}
