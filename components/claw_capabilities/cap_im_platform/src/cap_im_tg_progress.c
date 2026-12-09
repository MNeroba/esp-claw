/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Live agent progress for Telegram.
 *
 * One message per run, edited in place. Stages come from the real Agent Loop
 * phase and diagnostics snapshot; nothing here fabricates text or simulates
 * streaming. Edits are rate limited well below Telegram's limits and skipped
 * when the rendered content did not change.
 */
#include "cap_im_tg_internal.h"

#include <stdio.h>
#include <inttypes.h>
#include <string.h>

#include "claw_agent_mgr.h"
#include "claw_core.h"
#include "claw_task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "cap_im_tg_progress";

#define CAP_IM_TG_PROGRESS_TICK_MS      500
#define CAP_IM_TG_PROGRESS_FIRST_MS     900
#define CAP_IM_TG_PROGRESS_EDIT_MS      2500
#define CAP_IM_TG_PROGRESS_TIMEOUT_MS   (10 * 60 * 1000)
#define CAP_IM_TG_PROGRESS_TEXT_MAX     512
#define CAP_IM_TG_PROGRESS_ID_MAX       24
#define CAP_IM_TG_PROGRESS_MARKUP_MAX   192

typedef struct {
    bool active;
    char chat_id[32];
    char session_id[CLAW_CORE_ACTIVE_SESSION_ID_SIZE];
    char message_id[CAP_IM_TG_PROGRESS_ID_MAX];
    uint32_t generation;
    uint32_t request_id;
    int64_t started_ms;
    int64_t last_edit_ms;
    char last_text[CAP_IM_TG_PROGRESS_TEXT_MAX];
    char stage_label[96];
} cap_im_tg_progress_state_t;

static struct {
    TaskHandle_t task;
    SemaphoreHandle_t lock;
    volatile bool stop;
    uint32_t generation;
    cap_im_tg_progress_state_t run;
} s_progress;

static int64_t cap_im_tg_progress_now_ms(void)
{
    return esp_timer_get_time() / 1000LL;
}

static void cap_im_tg_progress_lock(void)
{
    if (s_progress.lock) {
        xSemaphoreTake(s_progress.lock, portMAX_DELAY);
    }
}

static void cap_im_tg_progress_unlock(void)
{
    if (s_progress.lock) {
        xSemaphoreGive(s_progress.lock);
    }
}

static const char *cap_im_tg_progress_tool_icon(const char *tool)
{
    if (!tool || !tool[0]) return "🔧";
    if (strstr(tool, "search")) return "🔎";
    if (strstr(tool, "file") || strstr(tool, "dir")) return "📁";
    if (strstr(tool, "image") || strstr(tool, "vision")) return "🖼";
    if (strstr(tool, "scheduler") || strstr(tool, "automation") || strstr(tool, "cron")) return "📅";
    if (strstr(tool, "memor") || strstr(tool, "recall")) return "🧠";
    return "🔧";
}

static const char *cap_im_tg_progress_phase_icon(claw_core_agent_loop_phase_t phase,
                                                  const char *tool)
{
    switch (phase) {
    case CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_BUILD_ITERATION_CONTEXT:
    case CLAW_CORE_AGENT_LOOP_PHASE_BUILDING_ITERATION_CONTEXT:
        return "🧩";
    case CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_LLM_HTTP:
    case CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP:
        return "🤖";
    case CLAW_CORE_AGENT_LOOP_PHASE_AFTER_LLM_BEFORE_TOOL:
        return "⚙️";
    case CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL:
        return cap_im_tg_progress_tool_icon(tool);
    case CLAW_CORE_AGENT_LOOP_PHASE_FINALIZING:
        return "✍️";
    default:
        return "⏳";
    }
}

static const char *cap_im_tg_progress_stage_text(cap_im_tg_lang_t lang,
                                                 claw_core_agent_loop_phase_t phase,
                                                 const char *tool,
                                                 char *buf,
                                                 size_t size)
{
    switch (phase) {
    case CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_BUILD_ITERATION_CONTEXT:
    case CLAW_CORE_AGENT_LOOP_PHASE_BUILDING_ITERATION_CONTEXT:
        return cap_im_tg_tr(lang, CAP_IM_TG_STR_PROGRESS_PREPARING);
    case CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_LLM_HTTP:
    case CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP:
        return cap_im_tg_tr(lang, CAP_IM_TG_STR_PROGRESS_LLM);
    case CLAW_CORE_AGENT_LOOP_PHASE_AFTER_LLM_BEFORE_TOOL:
        return cap_im_tg_tr(lang, CAP_IM_TG_STR_PROGRESS_RESULT);
    case CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL:
        if (tool && tool[0]) {
            cap_im_tg_fmt(buf, size, lang, CAP_IM_TG_STR_PROGRESS_TOOL, tool);
            return buf;
        }
        return cap_im_tg_tr(lang, CAP_IM_TG_STR_PROGRESS_TOOL_GENERIC);
    case CLAW_CORE_AGENT_LOOP_PHASE_FINALIZING:
        return cap_im_tg_tr(lang, CAP_IM_TG_STR_PROGRESS_FINALIZING);
    default:
        return cap_im_tg_tr(lang, CAP_IM_TG_STR_PROGRESS_PREPARING);
    }
}

static void cap_im_tg_progress_format_elapsed(char *buf, size_t size,
                                               int64_t elapsed_ms,
                                               cap_im_tg_lang_t lang)
{
    int64_t seconds = elapsed_ms / 1000;
    const char *sec = cap_im_tg_tr(lang, CAP_IM_TG_STR_PROGRESS_SECOND_SHORT);
    const char *min = cap_im_tg_tr(lang, CAP_IM_TG_STR_PROGRESS_MINUTE_SHORT);

    if (seconds < 60) {
        snprintf(buf, size, "%lld %s", (long long)seconds, sec);
    } else {
        snprintf(buf, size, "%lld %s %lld %s",
                 (long long)(seconds / 60), min,
                 (long long)(seconds % 60), sec);
    }
}

static void cap_im_tg_progress_render(char *buf,
                                      size_t size,
                                      const cap_im_tg_progress_state_t *run,
                                      const claw_core_diagnostics_t *diag,
                                      claw_core_agent_loop_phase_t phase,
                                      const char *stage)
{
    cap_im_tg_lang_t lang = cap_im_tg_lang_current();
    char elapsed[32];
    const char *phase_icon = run->stage_label[0]
                             ? "🖼"
                             : cap_im_tg_progress_phase_icon(phase, diag ? diag->current_tool : NULL);
    stage = run->stage_label[0] ? run->stage_label : stage;
    int written;

    cap_im_tg_progress_format_elapsed(elapsed, sizeof(elapsed),
                                      cap_im_tg_progress_now_ms() - run->started_ms, lang);
    if (run->stage_label[0]) {
        written = snprintf(buf, size, "⏳ %s\n%s\n⏱️ %s: %s",
                           cap_im_tg_tr(lang, CAP_IM_TG_STR_PROGRESS_TITLE), stage,
                           cap_im_tg_tr(lang, CAP_IM_TG_STR_PROGRESS_ELAPSED), elapsed);
    } else {
        written = snprintf(buf, size, "⏳ %s\n%s %s\n⏱️ %s: %s",
                           cap_im_tg_tr(lang, CAP_IM_TG_STR_PROGRESS_TITLE),
                           phase_icon, stage,
                           cap_im_tg_tr(lang, CAP_IM_TG_STR_PROGRESS_ELAPSED), elapsed);
    }
    if (written < 0 || (size_t)written >= size) {
        return;
    }
    size_t used = (size_t)written;

    if (diag && diag->model[0]) {
        written = snprintf(buf + used, size - used, "\n🤖 %s: %s",
                           cap_im_tg_tr(lang, CAP_IM_TG_STR_PROGRESS_LABEL_MODEL), diag->model);
        if (written > 0 && (size_t)written < size - used) {
            used += (size_t)written;
        }
    }
    if (diag) {
        unsigned active_tools = (unsigned)diag->active_tool_calls;
        written = snprintf(buf + used, size - used, "\n🛠️ %s: %u",
                           cap_im_tg_tr(lang, CAP_IM_TG_STR_PROGRESS_LABEL_TOOLS), active_tools);
        if (written > 0 && (size_t)written < size - used) {
            used += (size_t)written;
        }
    }
}

static void cap_im_tg_progress_send_stop_button(char *out, size_t size, uint32_t request_id)
{
    /* A queued message or image preprocessing stage has no cancellable core
     * run yet. Never offer an unbound Stop action. */
    if (!request_id) {
        strlcpy(out, "{\"inline_keyboard\":[]}", size);
        return;
    }
    cJSON *keyboard = cap_im_tg_kb_new();
    char data[32];

    if (!keyboard) {
        out[0] = '\0';
        return;
    }
    snprintf(data, sizeof(data), "prg:stop:%" PRIu32, request_id);
    (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(cap_im_tg_lang_current(), CAP_IM_TG_STR_BTN_STOP), data);
    char *json = cap_im_tg_kb_finish(keyboard);

    if (!json) {
        out[0] = '\0';
        return;
    }
    strlcpy(out, json, size);
    free(json);
}

static void cap_im_tg_progress_worker(void *arg)
{
    (void)arg;

    while (!s_progress.stop) {
        vTaskDelay(pdMS_TO_TICKS(CAP_IM_TG_PROGRESS_TICK_MS));
        if (s_progress.stop) {
            break;
        }
        if (!cap_im_tg_ui_config().live_progress) {
            continue;
        }

        cap_im_tg_progress_lock();
        cap_im_tg_progress_state_t run = s_progress.run;

        if (!run.active) {
            cap_im_tg_progress_unlock();
            continue;
        }
        int64_t now = cap_im_tg_progress_now_ms();

        if (now - run.started_ms > CAP_IM_TG_PROGRESS_TIMEOUT_MS) {
            s_progress.run.active = false;
            cap_im_tg_progress_unlock();
            if (run.message_id[0]) {
                (void)cap_im_tg_api_delete_message(run.chat_id, run.message_id);
            }
            ESP_LOGW(TAG, "Progress message dropped after timeout");
            continue;
        }
        cap_im_tg_progress_unlock();

        claw_core_handle_t core = claw_agent_mgr_get_root_core();
        claw_core_diagnostics_t diag = {0};
        char stage_buf[64];
        char text[CAP_IM_TG_PROGRESS_TEXT_MAX];
        const char *stage;

        if (core) {
            (void)claw_core_get_diagnostics(core, &diag);
        }
        bool own_run = !run.stage_label[0] && diag.active_request_id &&
                       strcmp(diag.active_session_id, run.session_id) == 0;
        uint32_t request_id = own_run ? diag.active_request_id : 0;
        claw_core_agent_loop_phase_t phase = own_run ? diag.phase : CLAW_CORE_AGENT_LOOP_PHASE_IDLE;
        if (!own_run) {
            diag.current_tool[0] = '\0';
            diag.active_tool_calls = 0;
        }
        stage = cap_im_tg_progress_stage_text(cap_im_tg_lang_current(), phase,
                                              diag.current_tool,
                                              stage_buf,
                                              sizeof(stage_buf));
        text[0] = '\0';
        cap_im_tg_progress_render(text, sizeof(text), &run, &diag, phase, stage);

        cap_im_tg_progress_lock();
        bool still_active = s_progress.run.active &&
                            s_progress.run.generation == run.generation;
        bool has_message = run.message_id[0] != '\0';
        int64_t last_edit = run.last_edit_ms;
        char message_id[CAP_IM_TG_PROGRESS_ID_MAX];
        char previous[CAP_IM_TG_PROGRESS_TEXT_MAX];

        strlcpy(message_id, run.message_id, sizeof(message_id));
        strlcpy(previous, run.last_text, sizeof(previous));
        cap_im_tg_progress_unlock();

        if (!still_active) {
            continue;
        }

        if (!has_message) {
            if (now - run.started_ms < CAP_IM_TG_PROGRESS_FIRST_MS) {
                continue;
            }
            char stop_json[CAP_IM_TG_PROGRESS_MARKUP_MAX];
            char *response = NULL;
            cJSON *body = cJSON_CreateObject();
            char *body_json;

            cap_im_tg_progress_send_stop_button(stop_json, sizeof(stop_json), request_id);
            if (!body) {
                continue;
            }
            cJSON_AddStringToObject(body, "chat_id", run.chat_id);
            cJSON_AddStringToObject(body, "text", text);
            if (stop_json[0]) {
                cJSON *markup = cJSON_Parse(stop_json);

                if (markup) {
                    cJSON_AddItemToObject(body, "reply_markup", markup);
                }
            }
            body_json = cJSON_PrintUnformatted(body);
            cJSON_Delete(body);
            if (!body_json) {
                continue;
            }
            if (cap_im_tg_api_call("sendMessage", body_json, &response) == ESP_OK && response) {
                cJSON *root = cJSON_Parse(response);
                cJSON *result = cJSON_GetObjectItem(root, "result");
                cJSON *msg_id = cJSON_IsObject(result) ? cJSON_GetObjectItem(result, "message_id") : NULL;

                if (cJSON_IsNumber(msg_id)) {
                    char id[CAP_IM_TG_PROGRESS_ID_MAX];

                    snprintf(id, sizeof(id), "%lld", (long long)msg_id->valuedouble);
                    cap_im_tg_progress_lock();
                    bool current = s_progress.run.active &&
                                   s_progress.run.generation == run.generation;
                    if (current) {
                        strlcpy(s_progress.run.message_id, id, sizeof(s_progress.run.message_id));
                        strlcpy(s_progress.run.last_text, text, sizeof(s_progress.run.last_text));
                        s_progress.run.last_edit_ms = now;
                        s_progress.run.request_id = request_id;
                    }
                    cap_im_tg_progress_unlock();
                    if (!current) (void)cap_im_tg_api_delete_message(run.chat_id, id);
                }
                cJSON_Delete(root);
            }
            free(response);
            free(body_json);
            continue;
        }

        if (now - last_edit < CAP_IM_TG_PROGRESS_EDIT_MS ||
                (strcmp(previous, text) == 0 && run.request_id == request_id)) {
            continue;
        }
        char *markup = NULL;
        if (run.request_id != request_id) {
            markup = malloc(CAP_IM_TG_PROGRESS_MARKUP_MAX);
            if (!markup) continue;
            cap_im_tg_progress_send_stop_button(markup, CAP_IM_TG_PROGRESS_MARKUP_MAX, request_id);
            if (!markup[0]) { free(markup); continue; }
        }
        esp_err_t edited = markup ? cap_im_tg_api_edit_markup(run.chat_id, message_id, text, markup, NULL)
                                  : cap_im_tg_api_edit_text(run.chat_id, message_id, text, NULL);
        free(markup);
        if (edited == ESP_OK) {
            cap_im_tg_progress_lock();
            if (s_progress.run.active && s_progress.run.generation == run.generation) {
                strlcpy(s_progress.run.last_text, text, sizeof(s_progress.run.last_text));
                s_progress.run.last_edit_ms = now;
                s_progress.run.request_id = request_id;
            }
            cap_im_tg_progress_unlock();
        }
    }

    s_progress.task = NULL;
    claw_task_delete(NULL);
}

esp_err_t cap_im_tg_progress_start(void)
{
    if (s_progress.task) {
        return ESP_OK;
    }
    if (!s_progress.lock) {
        s_progress.lock = xSemaphoreCreateMutex();
        if (!s_progress.lock) {
            return ESP_ERR_NO_MEM;
        }
    }
    s_progress.stop = false;
    BaseType_t ok = claw_task_create(&(claw_task_config_t) {
                                         .name = "tg_progress",
                                         .stack_size = 8192,
                                         .priority = 4,
                                         .core_id = tskNO_AFFINITY,
                                         .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM,
                                     },
                                     cap_im_tg_progress_worker,
                                     NULL,
                                     &s_progress.task);
    if (ok != pdPASS) {
        s_progress.task = NULL;
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t cap_im_tg_progress_stop(void)
{
    s_progress.stop = true;
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(3000);

    while (s_progress.task && xTaskGetTickCount() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (s_progress.task) {
        return ESP_ERR_TIMEOUT;
    }
    if (s_progress.lock) {
        vSemaphoreDelete(s_progress.lock);
        s_progress.lock = NULL;
    }
    memset(&s_progress.run, 0, sizeof(s_progress.run));
    return ESP_OK;
}

void cap_im_tg_progress_begin(const char *chat_id)
{
    if (!s_progress.task || !chat_id) {
        return;
    }
    char *session_id = malloc(CLAW_SESSION_MGR_ID_SIZE);
    if (!session_id) return;
    if (cap_im_tg_current_session(session_id, CLAW_SESSION_MGR_ID_SIZE) == ESP_OK) {
        cap_im_tg_progress_begin_session(chat_id, session_id);
    }
    free(session_id);
}

uint32_t cap_im_tg_progress_begin_session(const char *chat_id, const char *session_id)
{
    if (!s_progress.task || !chat_id || !session_id || !session_id[0] ||
            strlen(session_id) >= sizeof(s_progress.run.session_id)) return 0;
    char old_chat[32];
    char old_message[CAP_IM_TG_PROGRESS_ID_MAX];
    cap_im_tg_progress_lock();
    strlcpy(old_chat, s_progress.run.chat_id, sizeof(old_chat));
    strlcpy(old_message, s_progress.run.message_id, sizeof(old_message));
    memset(&s_progress.run, 0, sizeof(s_progress.run));
    s_progress.run.active = true;
    s_progress.run.generation = ++s_progress.generation;
    if (!s_progress.run.generation) s_progress.run.generation = ++s_progress.generation;
    uint32_t generation = s_progress.run.generation;
    s_progress.run.started_ms = cap_im_tg_progress_now_ms();
    strlcpy(s_progress.run.chat_id, chat_id, sizeof(s_progress.run.chat_id));
    strlcpy(s_progress.run.session_id, session_id, sizeof(s_progress.run.session_id));
    cap_im_tg_progress_unlock();
    if (old_message[0]) (void)cap_im_tg_api_delete_message(old_chat, old_message);
    return generation;
}

void cap_im_tg_progress_set_label(const char *stage_label)
{
    cap_im_tg_progress_set_label_session(NULL, stage_label);
}

void cap_im_tg_progress_set_label_session(const char *session_id, const char *stage_label)
{
    if (!stage_label) return;
    cap_im_tg_progress_lock();
    if (s_progress.run.active &&
            (!session_id || strcmp(s_progress.run.session_id, session_id) == 0)) {
        strlcpy(s_progress.run.stage_label, stage_label, sizeof(s_progress.run.stage_label));
    }
    cap_im_tg_progress_unlock();
}

void cap_im_tg_progress_set_label_generation(uint32_t generation, const char *stage_label)
{
    if (!generation || !stage_label) return;
    cap_im_tg_progress_lock();
    if (s_progress.run.active && s_progress.run.generation == generation) {
        strlcpy(s_progress.run.stage_label, stage_label, sizeof(s_progress.run.stage_label));
    }
    cap_im_tg_progress_unlock();
}

void cap_im_tg_progress_finish_generation(uint32_t generation)
{
    if (!generation) return;
    char chat_id[32] = {0};
    char message_id[CAP_IM_TG_PROGRESS_ID_MAX] = {0};
    cap_im_tg_progress_lock();
    if (s_progress.run.active && s_progress.run.generation == generation) {
        strlcpy(chat_id, s_progress.run.chat_id, sizeof(chat_id));
        strlcpy(message_id, s_progress.run.message_id, sizeof(message_id));
        s_progress.run.active = false;
    }
    cap_im_tg_progress_unlock();
    if (message_id[0]) (void)cap_im_tg_api_delete_message(chat_id, message_id);
}

void cap_im_tg_progress_begin_label(const char *chat_id, const char *stage_label)
{
    cap_im_tg_progress_begin(chat_id);
    if (!s_progress.task || !chat_id || !stage_label) {
        return;
    }
    cap_im_tg_progress_lock();
    strlcpy(s_progress.run.stage_label, stage_label, sizeof(s_progress.run.stage_label));
    cap_im_tg_progress_unlock();
}

void cap_im_tg_progress_finish(const char *chat_id, bool cancelled, bool failed)
{
    cap_im_tg_progress_finish_session(chat_id, NULL, cancelled, failed);
}

void cap_im_tg_progress_finish_session(const char *chat_id, const char *session_id,
                                        bool cancelled, bool failed)
{
    (void)cancelled;
    (void)failed;
    if (!s_progress.task) {
        return;
    }
    cap_im_tg_progress_lock();
    bool active = s_progress.run.active &&
                  (!chat_id || strcmp(s_progress.run.chat_id, chat_id) == 0) &&
                  (!session_id || strcmp(s_progress.run.session_id, session_id) == 0);
    char message_id[CAP_IM_TG_PROGRESS_ID_MAX];
    char run_chat[32];

    strlcpy(message_id, s_progress.run.message_id, sizeof(message_id));
    strlcpy(run_chat, s_progress.run.chat_id, sizeof(run_chat));
    if (active) {
        s_progress.run.active = false;
    }
    cap_im_tg_progress_unlock();

    if (!active || !message_id[0]) {
        return;
    }
    /* The temporary progress message must never outlive the run. */
    (void)cap_im_tg_api_delete_message(run_chat, message_id);
}

bool cap_im_tg_progress_active(void)
{
    bool active;

    cap_im_tg_progress_lock();
    active = s_progress.run.active;
    cap_im_tg_progress_unlock();
    return active;
}

void cap_im_tg_progress_dismiss(const char *chat_id, const char *message_id)
{
    if (!chat_id || !message_id || !message_id[0]) return;
    cap_im_tg_progress_lock();
    if (strcmp(s_progress.run.chat_id, chat_id) == 0 &&
            strcmp(s_progress.run.message_id, message_id) == 0) {
        s_progress.run.active = false;
    }
    cap_im_tg_progress_unlock();
    (void)cap_im_tg_api_delete_message(chat_id, message_id);
}

bool cap_im_tg_progress_stop_matches(const char *chat_id, const char *message_id, uint32_t request_id)
{
    if (!chat_id || !message_id || !request_id) return false;
    cap_im_tg_progress_lock();
    bool matches = s_progress.run.active && s_progress.run.request_id == request_id &&
                   strcmp(s_progress.run.chat_id, chat_id) == 0 &&
                   strcmp(s_progress.run.message_id, message_id) == 0;
    cap_im_tg_progress_unlock();
    return matches;
}
