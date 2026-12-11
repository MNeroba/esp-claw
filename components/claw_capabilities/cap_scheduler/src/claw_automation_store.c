/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Automation persistence: definitions, instructions, baseline state,
 * execution history and drafts under DATA/automations.
 *
 * A definition and its instruction are one logical document. Both are staged
 * and published through the shared two-file pair helper: the definition is the
 * first target and the instruction is the second target, so an interrupted
 * publication is restored to the prior pair (or kept as a verified new pair)
 * at boot. The instruction lives next to the definition because the pair
 * helper owns same-directory transaction artifacts. The pre-pair
 * `instructions/<id>.txt` layout is still read and is removed after the next
 * successful pair publication. History is pruned to 20 entries per automation
 * and 512 KiB in total.
 */
#include "claw_automation_internal.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "esp_log.h"
#include "claw_paths.h"
#include "claw_utils_file.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "claw_automation_store";

/* Serialize pair publication with definition+instruction readers. The pair
 * helper makes an interrupted publication recoverable at the next boot, but a
 * live reader can otherwise observe the two renames in sequence (new
 * definition with the old instruction). The manager mutex alone does not cover
 * direct HTTP readers, so the store owns a small recursive lock. All writes
 * and instruction-bearing reads go through it. */
static SemaphoreHandle_t s_store_lock;
static bool s_store_lock_failed;

static esp_err_t store_lock_init(void)
{
    if (s_store_lock) {
        return ESP_OK;
    }
    if (s_store_lock_failed) {
        return ESP_ERR_NO_MEM;
    }
    s_store_lock = xSemaphoreCreateRecursiveMutex();
    if (!s_store_lock) {
        s_store_lock_failed = true;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static void store_lock(void)
{
    if (s_store_lock) {
        (void)xSemaphoreTakeRecursive(s_store_lock, portMAX_DELAY);
    }
}

static void store_unlock(void)
{
    if (s_store_lock) {
        (void)xSemaphoreGiveRecursive(s_store_lock);
    }
}

/* Late JSON setters used by delivery reconciliation and the explicit retry. */
static void json_set_bool(cJSON *root, const char *name, bool value);
static void json_set_string(cJSON *root, const char *name, const char *value);
static void json_set_number(cJSON *root, const char *name, double value);

/* Resolve interrupted definition/instruction pair transactions before any
 * definition is read. Defined with the path helpers below. */
static esp_err_t recover_pending_pairs(void);

claw_automation_runtime_t s_automation;

const char *claw_automation_root(void)
{
    return s_automation.root_dir;
}

static void path_join(char *dst, size_t size, const char *a, const char *b)
{
    strlcpy(dst, a, size);
    strlcat(dst, "/", size);
    strlcat(dst, b, size);
}

static void path_join3(char *dst, size_t size, const char *a, const char *b, const char *c)
{
    path_join(dst, size, a, b);
    strlcat(dst, "/", size);
    strlcat(dst, c, size);
}

/* FATFS can surface an entry whose name is not usable as a path component
 * (for example "?" for a damaged/stale directory record). Such an entry is
 * not recoverable by this walker and must not abort store initialization. */
static bool s_recovery_name_warned;

static bool recovery_name_is_safe(const char *name)
{
    if (!name || !name[0]) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        if (*p < 0x20U || *p == '?' || *p == '*' || *p == ':' || *p == '"' ||
                *p == '<' || *p == '>' || *p == '|' || *p == '\\' || *p == '/') {
            return false;
        }
    }
    return true;
}

static bool name_has_suffix(const char *name, const char *suffix)
{
    size_t name_len;
    size_t suffix_len;

    if (!name || !suffix) {
        return false;
    }
    name_len = strlen(name);
    suffix_len = strlen(suffix);
    return name_len > suffix_len &&
           strcmp(name + name_len - suffix_len, suffix) == 0;
}

static esp_err_t ensure_dir(const char *path)
{
    struct stat st = {0};

    if (stat(path, &st) == 0) {
        return S_ISDIR(st.st_mode) ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    if (mkdir(path, 0755) == 0 || errno == EEXIST) {
        return ESP_OK;
    }
    ESP_LOGE(TAG, "mkdir %s failed: errno=%d", path, errno);
    return ESP_FAIL;
}

static esp_err_t write_atomic(const char *path, const char *data, size_t len)
{
    if (!path || !data) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = claw_utils_file_write_atomic(path, data, len);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "write %s failed: %s", path, esp_err_to_name(err));
    }
    return err;
}

/* Restore unfinished writes left by the former direct .new/.bak writer. Pair
 * publications use the shared skippable `<target>.claw-pair` directory and are
 * resolved separately before the manager reads a definition.
 *
 * Any enumeration or close failure makes the recovery incomplete, so the
 * caller fails store initialization closed. Independent entries are still
 * visited to preserve as much user data as possible, and the first error is
 * returned. */
static esp_err_t recover_atomic_dir(const char *dir)
{
    DIR *handle = opendir(dir);
    struct dirent *entry;
    esp_err_t result = ESP_OK;

    if (!handle) {
        if (errno == ENOENT) {
            return ESP_OK;
        }
        ESP_LOGE(TAG, "opendir %s failed: errno=%d", dir, errno);
        return ESP_FAIL;
    }
    for (;;) {
        errno = 0;
        entry = readdir(handle);
        if (!entry) {
            if (errno != 0) {
                ESP_LOGE(TAG, "readdir %s failed: errno=%d", dir, errno);
                if (result == ESP_OK) {
                    result = ESP_FAIL;
                }
            }
            break;
        }
        size_t len = strlen(entry->d_name);
        char base[CLAW_AUTOMATION_PATH_MAX];
        char from[CLAW_AUTOMATION_PATH_MAX];
        char to[CLAW_AUTOMATION_PATH_MAX];

        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        if (!recovery_name_is_safe(entry->d_name)) {
            if (!s_recovery_name_warned) {
                ESP_LOGW(TAG,
                         "Skipping unrecoverable automation entry name in %s "
                         "(further entries suppressed)",
                         dir);
                s_recovery_name_warned = true;
            }
            continue;
        }
        /* Pair helper artifacts are owned by claw_utils_file_pair_recovery.c;
         * this legacy walker must never inspect or reinterpret them. */
        if (name_has_suffix(entry->d_name, CLAW_UTILS_FILE_PAIR_TXN_SUFFIX)) {
            continue;
        }
        if (entry->d_type == DT_DIR) {
            char child[CLAW_AUTOMATION_PATH_MAX];
            struct stat child_st;

            strlcpy(child, dir, sizeof(child));
            strlcat(child, "/", sizeof(child));
            strlcat(child, entry->d_name, sizeof(child));
            /* FATFS can expose a directory entry whose name/type is not
             * readable (for example a stale or corrupted name that maps to
             * "?"). Do not turn that into a boot failure: verify the child is
             * a directory before opening it, and leave the entry untouched for
             * an operator. */
            if (stat(child, &child_st) != 0 || !S_ISDIR(child_st.st_mode)) {
                ESP_LOGW(TAG,
                         "Skipping unreadable automation directory entry %s (errno=%d)",
                         child,
                         errno);
                continue;
            }
            esp_err_t child_err = recover_atomic_dir(child);
            if (child_err != ESP_OK && result == ESP_OK) {
                result = child_err;
            }
            continue;
        }
        if (len > 4 && strcmp(entry->d_name + len - 5, ".used") == 0) {
            char used_path[CLAW_AUTOMATION_PATH_MAX];

            strlcpy(used_path, dir, sizeof(used_path));
            strlcat(used_path, "/", sizeof(used_path));
            strlcat(used_path, entry->d_name, sizeof(used_path));
            remove(used_path); /* interrupted confirmation: discard the claim */
            continue;
        }
        if (len < 5 || (strcmp(entry->d_name + len - 4, ".bak") != 0 &&
                        strcmp(entry->d_name + len - 4, ".new") != 0)) {
            continue;
        }
        strlcpy(base, dir, sizeof(base));
        strlcat(base, "/", sizeof(base));
        strlcat(base, entry->d_name, sizeof(base));
        base[strlen(base) - 4] = '\0';
        strlcpy(from, dir, sizeof(from));
        strlcat(from, "/", sizeof(from));
        strlcat(from, entry->d_name, sizeof(from));
        strlcpy(to, base, sizeof(to));
        if (strcmp(entry->d_name + len - 4, ".bak") == 0) {
            struct stat base_st;

            if (stat(base, &base_st) != 0) {
                if (rename(from, to) == 0) {
                    ESP_LOGW(TAG, "recovered %s from journal", base);
                } else if (result == ESP_OK) {
                    ESP_LOGE(TAG, "rename %s -> %s failed: errno=%d", from, to, errno);
                    result = ESP_FAIL;
                }
            } else if (remove(from) != 0 && errno != ENOENT && result == ESP_OK) {
                ESP_LOGE(TAG, "remove %s failed: errno=%d", from, errno);
                result = ESP_FAIL;
            }
        } else {
            struct stat base_st;

            if (stat(base, &base_st) == 0) {
                if (remove(from) != 0 && errno != ENOENT && result == ESP_OK) {
                    ESP_LOGE(TAG, "remove %s failed: errno=%d", from, errno);
                    result = ESP_FAIL;
                }
            } else if (rename(from, to) == 0) {
                ESP_LOGW(TAG, "recovered %s from staged write", base);
            } else if (result == ESP_OK) {
                ESP_LOGE(TAG, "rename %s -> %s failed: errno=%d", from, to, errno);
                result = ESP_FAIL;
            }
        }
    }
    if (closedir(handle) != 0) {
        ESP_LOGE(TAG, "closedir %s failed: errno=%d", dir, errno);
        if (result == ESP_OK) {
            result = ESP_FAIL;
        }
    }
    return result;
}

static esp_err_t read_file_alloc(const char *path, size_t max_size, char **out)
{
    FILE *file;
    long size;
    char *data;

    *out = NULL;
    file = fopen(path, "rb");
    if (!file) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    if (fseek(file, 0, SEEK_END) != 0 || (size = ftell(file)) < 0 ||
            (size_t)size > max_size || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return ESP_ERR_INVALID_SIZE;
    }
    data = calloc(1, (size_t)size + 1);
    if (!data) {
        fclose(file);
        return ESP_ERR_NO_MEM;
    }
    if (fread(data, 1, (size_t)size, file) != (size_t)size) {
        free(data);
        fclose(file);
        return ESP_FAIL;
    }
    fclose(file);
    *out = data;
    return ESP_OK;
}

static esp_err_t ensure_layout(void)
{
    char path[CLAW_AUTOMATION_PATH_MAX];
    const char *sub[] = { "defs", "instructions", "state", "history", "drafts", "txn" };

    for (size_t i = 0; i < sizeof(sub) / sizeof(sub[0]); i++) {
        path_join(path, sizeof(path), s_automation.root_dir, sub[i]);
        esp_err_t err = ensure_dir(path);

        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

esp_err_t claw_automation_store_init(const char *root_dir)
{
    if (!root_dir || !root_dir[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    strlcpy(s_automation.root_dir, root_dir, sizeof(s_automation.root_dir));
    esp_err_t err = ensure_dir(s_automation.root_dir);

    if (err != ESP_OK) {
        return err;
    }
    err = store_lock_init();
    if (err != ESP_OK) {
        return err;
    }
    err = ensure_layout();
    if (err == ESP_OK) {
        const char *sub[] = { "defs", "instructions", "state", "drafts", "history", "txn" };

        for (size_t i = 0; i < sizeof(sub) / sizeof(sub[0]); i++) {
            char path[CLAW_AUTOMATION_PATH_MAX];

            path_join(path, sizeof(path), s_automation.root_dir, sub[i]);
            esp_err_t recovery_err = recover_atomic_dir(path);

            if (err == ESP_OK) {
                err = recovery_err;
            }
        }
        /* Fail the whole store instead of exposing a possibly mixed
         * definition/instruction pair to listings, runs or the authorizer.
         * Pair recovery is attempted even after a legacy-walker error so the
         * first failure is reported without skipping provable repairs. */
        esp_err_t pair_err = recover_pending_pairs();

        if (err == ESP_OK) {
            err = pair_err;
        }
    }
    if (err == ESP_OK) {
        s_automation.initialized = true;
    }
    return err;
}

/* ---------------------------------------------------------------------- */
/* Definition JSON                                                        */
/* ---------------------------------------------------------------------- */

static const char *type_to_string(claw_automation_type_t type)
{
    switch (type) {
    case CLAW_AUTOMATION_TYPE_REMINDER:
        return "reminder";
    case CLAW_AUTOMATION_TYPE_AGENT_TASK:
        return "agent_task";
    case CLAW_AUTOMATION_TYPE_MONITORING:
        return "monitoring";
    case CLAW_AUTOMATION_TYPE_CAPABILITY_TASK:
    default:
        return "capability_task";
    }
}

static const char *schedule_kind_to_string(claw_automation_schedule_kind_t kind)
{
    switch (kind) {
    case CLAW_AUTOMATION_SCHEDULE_ONCE:
        return "once";
    case CLAW_AUTOMATION_SCHEDULE_DAILY:
        return "daily";
    case CLAW_AUTOMATION_SCHEDULE_WEEKLY:
        return "weekly";
    case CLAW_AUTOMATION_SCHEDULE_INTERVAL:
        return "interval";
    case CLAW_AUTOMATION_SCHEDULE_CRON:
    default:
        return "cron";
    }
}

static const char *policy_to_string(claw_automation_notify_policy_t policy)
{
    switch (policy) {
    case CLAW_AUTOMATION_POLICY_ON_CHANGE:
        return "on_change";
    case CLAW_AUTOMATION_POLICY_ON_ERROR:
        return "on_error";
    case CLAW_AUTOMATION_POLICY_NEVER:
        return "never";
    case CLAW_AUTOMATION_POLICY_ALWAYS:
    default:
        return "always";
    }
}

static const char *channel_to_string(claw_automation_delivery_channel_t channel)
{
    switch (channel) {
    case CLAW_AUTOMATION_DELIVERY_TELEGRAM:
        return "telegram";
    case CLAW_AUTOMATION_DELIVERY_NONE:
        return "none";
    case CLAW_AUTOMATION_DELIVERY_WEB:
    default:
        return "web";
    }
}

const char *claw_automation_state_name(claw_automation_exec_state_t state)
{
    switch (state) {
    case CLAW_AUTOMATION_STATE_QUEUED:
        return "queued";
    case CLAW_AUTOMATION_STATE_RUNNING:
        return "running";
    case CLAW_AUTOMATION_STATE_SUCCESS:
        return "success";
    case CLAW_AUTOMATION_STATE_NO_CHANGES:
        return "no_changes";
    case CLAW_AUTOMATION_STATE_FAILED:
        return "failed";
    case CLAW_AUTOMATION_STATE_TIMEOUT:
        return "timeout";
    case CLAW_AUTOMATION_STATE_CANCELLED:
        return "cancelled";
    case CLAW_AUTOMATION_STATE_SKIPPED:
        return "skipped";
    case CLAW_AUTOMATION_STATE_INTERRUPTED:
        return "interrupted";
    case CLAW_AUTOMATION_STATE_DELIVERY_FAILED:
        return "delivery_failed";
    default:
        return "unknown";
    }
}

static claw_automation_exec_state_t state_from_string(const char *text)
{
    if (!text) {
        return CLAW_AUTOMATION_STATE_FAILED;
    }
    if (strcmp(text, "queued") == 0) return CLAW_AUTOMATION_STATE_QUEUED;
    if (strcmp(text, "running") == 0) return CLAW_AUTOMATION_STATE_RUNNING;
    if (strcmp(text, "success") == 0) return CLAW_AUTOMATION_STATE_SUCCESS;
    if (strcmp(text, "no_changes") == 0) return CLAW_AUTOMATION_STATE_NO_CHANGES;
    if (strcmp(text, "timeout") == 0) return CLAW_AUTOMATION_STATE_TIMEOUT;
    if (strcmp(text, "cancelled") == 0) return CLAW_AUTOMATION_STATE_CANCELLED;
    if (strcmp(text, "skipped") == 0) return CLAW_AUTOMATION_STATE_SKIPPED;
    if (strcmp(text, "interrupted") == 0) return CLAW_AUTOMATION_STATE_INTERRUPTED;
    if (strcmp(text, "delivery_failed") == 0) return CLAW_AUTOMATION_STATE_DELIVERY_FAILED;
    return CLAW_AUTOMATION_STATE_FAILED;
}

static claw_automation_type_t type_from_string(const char *text)
{
    if (text && strcmp(text, "reminder") == 0) return CLAW_AUTOMATION_TYPE_REMINDER;
    if (text && strcmp(text, "agent_task") == 0) return CLAW_AUTOMATION_TYPE_AGENT_TASK;
    if (text && strcmp(text, "monitoring") == 0) return CLAW_AUTOMATION_TYPE_MONITORING;
    return CLAW_AUTOMATION_TYPE_CAPABILITY_TASK;
}

static claw_automation_schedule_kind_t schedule_kind_from_string(const char *text)
{
    if (text && strcmp(text, "once") == 0) return CLAW_AUTOMATION_SCHEDULE_ONCE;
    if (text && strcmp(text, "daily") == 0) return CLAW_AUTOMATION_SCHEDULE_DAILY;
    if (text && strcmp(text, "weekly") == 0) return CLAW_AUTOMATION_SCHEDULE_WEEKLY;
    if (text && strcmp(text, "interval") == 0) return CLAW_AUTOMATION_SCHEDULE_INTERVAL;
    return CLAW_AUTOMATION_SCHEDULE_CRON;
}

static claw_automation_notify_policy_t policy_from_string(const char *text)
{
    if (text && strcmp(text, "on_change") == 0) return CLAW_AUTOMATION_POLICY_ON_CHANGE;
    if (text && strcmp(text, "on_error") == 0) return CLAW_AUTOMATION_POLICY_ON_ERROR;
    if (text && strcmp(text, "never") == 0) return CLAW_AUTOMATION_POLICY_NEVER;
    return CLAW_AUTOMATION_POLICY_ALWAYS;
}

static claw_automation_delivery_channel_t channel_from_string(const char *text)
{
    if (text && strcmp(text, "telegram") == 0) return CLAW_AUTOMATION_DELIVERY_TELEGRAM;
    if (text && strcmp(text, "none") == 0) return CLAW_AUTOMATION_DELIVERY_NONE;
    return CLAW_AUTOMATION_DELIVERY_WEB;
}

static void copy_string(cJSON *root, const char *key, char *dst, size_t size)
{
    const char *value = cJSON_GetStringValue(cJSON_GetObjectItem(root, key));

    if (value) {
        strlcpy(dst, value, size);
    }
}

static int64_t json_int64(cJSON *root, const char *key, int64_t fallback)
{
    cJSON *value = cJSON_GetObjectItem(root, key);

    return cJSON_IsNumber(value) ? (int64_t)value->valuedouble : fallback;
}

static uint32_t json_u32(cJSON *root, const char *key, uint32_t fallback)
{
    cJSON *value = cJSON_GetObjectItem(root, key);

    if (!cJSON_IsNumber(value) || value->valuedouble < 0) {
        return fallback;
    }
    return (uint32_t)value->valuedouble;
}

esp_err_t claw_automation_def_from_json(cJSON *root, claw_automation_def_t *out)
{
    cJSON *schedule;

    if (!cJSON_IsObject(root) || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    out->timeout_ms = CLAW_AUTOMATION_DEFAULT_TIMEOUT_MS;
    out->token_budget = CLAW_AUTOMATION_DEFAULT_TOKEN_BUDGET;
    out->policy = CLAW_AUTOMATION_POLICY_ALWAYS;
    out->channel = CLAW_AUTOMATION_DELIVERY_WEB;
    out->misfire = CLAW_AUTOMATION_MISFIRE_SKIP;
    out->revision = 1;

    copy_string(root, "id", out->id, sizeof(out->id));
    copy_string(root, "name", out->name, sizeof(out->name));
    copy_string(root, "description", out->description, sizeof(out->description));
    out->type = type_from_string(cJSON_GetStringValue(cJSON_GetObjectItem(root, "type")));
    out->enabled = true;
    if (cJSON_GetObjectItem(root, "enabled")) {
        out->enabled = cJSON_IsTrue(cJSON_GetObjectItem(root, "enabled"));
    }
    out->paused = cJSON_IsTrue(cJSON_GetObjectItem(root, "paused"));

    schedule = cJSON_GetObjectItem(root, "schedule");
    if (cJSON_IsObject(schedule)) {
        out->schedule_kind = schedule_kind_from_string(
            cJSON_GetStringValue(cJSON_GetObjectItem(schedule, "kind")));
        out->at_ms = json_int64(schedule, "at_ms", 0);
        copy_string(schedule, "time", out->time, sizeof(out->time));
        out->interval_ms = json_int64(schedule, "interval_ms", 0);
        copy_string(schedule, "cron", out->cron, sizeof(out->cron));
        out->start_at_ms = json_int64(schedule, "start_at_ms", 0);
        out->end_at_ms = json_int64(schedule, "end_at_ms", 0);
        out->max_runs = (int)json_int64(schedule, "max_runs", 0);
        cJSON *days = cJSON_GetObjectItem(schedule, "weekdays");

        if (cJSON_IsArray(days)) {
            cJSON *day = NULL;

            cJSON_ArrayForEach(day, days) {
                if (cJSON_IsNumber(day) && day->valuedouble >= 0 && day->valuedouble <= 6) {
                    out->weekdays |= (uint8_t)(1U << (int)day->valuedouble);
                }
            }
        } else {
            out->weekdays = (uint8_t)json_u32(schedule, "weekdays", 0);
        }
    }

    copy_string(root, "capability", out->capability, sizeof(out->capability));
    cJSON *input = cJSON_GetObjectItem(root, "input");
    if (cJSON_IsObject(input)) {
        char *rendered = cJSON_PrintUnformatted(input);

        if (rendered) {
            strlcpy(out->cap_input, rendered, sizeof(out->cap_input));
            free(rendered);
        }
    } else if (cJSON_IsString(input)) {
        strlcpy(out->cap_input, input->valuestring, sizeof(out->cap_input));
    }

    cJSON *delivery = cJSON_GetObjectItem(root, "delivery");
    if (cJSON_IsObject(delivery)) {
        out->channel = channel_from_string(
            cJSON_GetStringValue(cJSON_GetObjectItem(delivery, "channel")));
        copy_string(delivery, "chat_id", out->chat_id, sizeof(out->chat_id));
        out->policy = policy_from_string(
            cJSON_GetStringValue(cJSON_GetObjectItem(delivery, "policy")));
    }

    cJSON *limits = cJSON_GetObjectItem(root, "limits");
    if (cJSON_IsObject(limits)) {
        out->timeout_ms = json_u32(limits, "timeout_ms", out->timeout_ms);
        out->token_budget = json_u32(limits, "token_budget", out->token_budget);
        out->max_output_tokens = json_u32(limits, "max_output_tokens", 0);
        out->max_tool_calls = json_u32(limits, "max_tool_calls", 0);
        out->max_iterations = json_u32(limits, "max_iterations", 0);
        out->retries = json_u32(limits, "retries", 0);
    }
    const char *misfire = cJSON_GetStringValue(cJSON_GetObjectItem(root, "misfire"));
    out->misfire = (misfire && strcmp(misfire, "run_once") == 0) ?
                   CLAW_AUTOMATION_MISFIRE_RUN_ONCE : CLAW_AUTOMATION_MISFIRE_SKIP;

    cJSON *compare = cJSON_GetObjectItem(root, "compare");
    if (cJSON_IsObject(compare)) {
        copy_string(compare, "op", out->compare_op, sizeof(out->compare_op));
        out->compare_threshold = cJSON_GetNumberValue(
                                     cJSON_GetObjectItem(compare, "threshold"));
        copy_string(compare, "path", out->compare_path, sizeof(out->compare_path));
    }
    cJSON *tools = cJSON_GetObjectItem(root, "tools");

    if (cJSON_IsArray(tools)) {
        size_t used = 0;
        cJSON *tool = NULL;

        cJSON_ArrayForEach(tool, tools) {
            const char *value = cJSON_GetStringValue(tool);
            int written;

            if (!value || !value[0]) {
                continue;
            }
            written = snprintf(out->tools_csv + used, sizeof(out->tools_csv) - used,
                               "%s%s", used ? "," : "", value);
            if (written <= 0 || (size_t)written >= sizeof(out->tools_csv) - used) {
                break;
            }
            used += (size_t)written;
        }
    }
    out->revision = json_u32(root, "revision", 1);
    return ESP_OK;
}

cJSON *claw_automation_def_to_json(const claw_automation_def_t *def)
{
    cJSON *root;
    cJSON *schedule;
    cJSON *delivery;
    cJSON *limits;
    cJSON *compare;

    if (!def) {
        return NULL;
    }
    root = cJSON_CreateObject();
    schedule = cJSON_CreateObject();
    delivery = cJSON_CreateObject();
    limits = cJSON_CreateObject();
    compare = cJSON_CreateObject();
    if (!root || !schedule || !delivery || !limits || !compare) {
        cJSON_Delete(root);
        cJSON_Delete(schedule);
        cJSON_Delete(delivery);
        cJSON_Delete(limits);
        cJSON_Delete(compare);
        return NULL;
    }
    cJSON_AddStringToObject(root, "id", def->id);
    cJSON_AddStringToObject(root, "name", def->name);
    cJSON_AddStringToObject(root, "description", def->description);
    cJSON_AddStringToObject(root, "type", type_to_string(def->type));
    cJSON_AddBoolToObject(root, "enabled", def->enabled);
    cJSON_AddBoolToObject(root, "paused", def->paused);

    cJSON_AddStringToObject(schedule, "kind", schedule_kind_to_string(def->schedule_kind));
    cJSON_AddNumberToObject(schedule, "at_ms", (double)def->at_ms);
    cJSON_AddStringToObject(schedule, "time", def->time);
    cJSON *days = cJSON_CreateArray();

    if (days) {
        for (int day = 0; day < 7; day++) {
            if (def->weekdays & (1U << day)) {
                cJSON_AddItemToArray(days, cJSON_CreateNumber(day));
            }
        }
        cJSON_AddItemToObject(schedule, "weekdays", days);
    }
    cJSON_AddNumberToObject(schedule, "interval_ms", (double)def->interval_ms);
    cJSON_AddStringToObject(schedule, "cron", def->cron);
    cJSON_AddNumberToObject(schedule, "start_at_ms", (double)def->start_at_ms);
    cJSON_AddNumberToObject(schedule, "end_at_ms", (double)def->end_at_ms);
    cJSON_AddNumberToObject(schedule, "max_runs", def->max_runs);
    cJSON_AddItemToObject(root, "schedule", schedule);

    cJSON_AddStringToObject(root, "capability", def->capability);
    cJSON *input = NULL;

    if (def->cap_input[0]) {
        input = cJSON_Parse(def->cap_input);
    }
    cJSON_AddItemToObject(root, "input", input ? input : cJSON_CreateObject());

    cJSON_AddStringToObject(delivery, "channel", channel_to_string(def->channel));
    cJSON_AddStringToObject(delivery, "chat_id", def->chat_id);
    cJSON_AddStringToObject(delivery, "policy", policy_to_string(def->policy));
    cJSON_AddItemToObject(root, "delivery", delivery);

    cJSON_AddNumberToObject(limits, "timeout_ms", def->timeout_ms);
    cJSON_AddNumberToObject(limits, "token_budget", def->token_budget);
    cJSON_AddNumberToObject(limits, "max_output_tokens", def->max_output_tokens);
    cJSON_AddNumberToObject(limits, "max_tool_calls", def->max_tool_calls);
    cJSON_AddNumberToObject(limits, "max_iterations", def->max_iterations);
    cJSON_AddNumberToObject(limits, "retries", def->retries);
    cJSON_AddItemToObject(root, "limits", limits);

    cJSON_AddStringToObject(root, "misfire",
                            def->misfire == CLAW_AUTOMATION_MISFIRE_RUN_ONCE ?
                            "run_once" : "skip");
    cJSON_AddStringToObject(compare, "op", def->compare_op);
    cJSON_AddNumberToObject(compare, "threshold", def->compare_threshold);
    cJSON_AddStringToObject(compare, "path", def->compare_path);
    cJSON_AddItemToObject(root, "compare", compare);

    cJSON *tools = cJSON_CreateArray();

    if (tools) {
        char buffer[CLAW_AUTOMATION_TOOLS_LEN];
        char *save = NULL;
        char *token;

        strlcpy(buffer, def->tools_csv, sizeof(buffer));
        for (token = strtok_r(buffer, ",", &save); token;
                token = strtok_r(NULL, ",", &save)) {
            cJSON_AddItemToArray(tools, cJSON_CreateString(token));
        }
        cJSON_AddItemToObject(root, "tools", tools);
    }
    cJSON_AddNumberToObject(root, "revision", def->revision);
    return root;
}

/* ---------------------------------------------------------------------- */
/* Definition files                                                       */
/* ---------------------------------------------------------------------- */

static void def_path(char *dst, size_t size, const char *id)
{
    char name[CLAW_AUTOMATION_ID_LEN + 8];

    snprintf(name, sizeof(name), "%s.json", id);
    path_join(dst, size, s_automation.root_dir, "defs");
    strlcat(dst, "/", size);
    strlcat(dst, name, size);
}

/* Pair member 2: the instruction lives beside the definition so the shared
 * same-directory pair helper can stage, journal and recover both names. */
static void instruction_path(char *dst, size_t size, const char *id)
{
    char name[CLAW_AUTOMATION_ID_LEN + 8];

    snprintf(name, sizeof(name), "%s.txt", id);
    path_join(dst, size, s_automation.root_dir, "defs");
    strlcat(dst, "/", size);
    strlcat(dst, name, size);
}

/* Pre-pair layout, still read for upgrades and removed after a successful
 * pair publication or a delete. */
static void legacy_instruction_path(char *dst, size_t size, const char *id)
{
    char name[CLAW_AUTOMATION_ID_LEN + 8];

    snprintf(name, sizeof(name), "%s.txt", id);
    path_join(dst, size, s_automation.root_dir, "instructions");
    strlcat(dst, "/", size);
    strlcat(dst, name, size);
}

static void txn_path(char *dst, size_t size, const char *id)
{
    char name[CLAW_AUTOMATION_ID_LEN + 8];

    snprintf(name, sizeof(name), "%s.json", id);
    path_join(dst, size, s_automation.root_dir, "txn");
    strlcat(dst, "/", size);
    strlcat(dst, name, size);
}

/* Resolve every helper-owned pair transaction directory under defs/. The
 * directory name always derives from the first target, `<id>.json`. Any
 * directory that cannot be proved to belong to exactly that pair is a hard
 * error: the caller must not start with possibly mixed old/new bytes. */
static esp_err_t recover_pending_pairs(void)
{
    char dir[CLAW_AUTOMATION_PATH_MAX];
    DIR *handle;
    struct dirent *entry;
    esp_err_t result = ESP_OK;

    path_join(dir, sizeof(dir), s_automation.root_dir, "defs");
    handle = opendir(dir);
    if (!handle) {
        return errno == ENOENT ? ESP_OK : ESP_FAIL;
    }
    for (;;) {
        errno = 0;
        entry = readdir(handle);
        if (!entry) {
            /* A NULL entry is EOF only when errno stayed zero. A failed
             * enumeration proves nothing about the directories that were not
             * visited, so the store must fail closed instead of reporting a
             * normal recovery. */
            if (errno != 0) {
                ESP_LOGE(TAG, "readdir %s failed: errno=%d", dir, errno);
                result = ESP_FAIL;
            }
            break;
        }
        const char *name = entry->d_name;
        const size_t suffix_len = sizeof(CLAW_UTILS_FILE_PAIR_TXN_SUFFIX) - 1;
        const size_t json_len = sizeof(".json") - 1;
        const size_t name_len = strlen(name);
        size_t base_len;
        char id[CLAW_AUTOMATION_ID_LEN];
        char first[CLAW_AUTOMATION_PATH_MAX];
        char second[CLAW_AUTOMATION_PATH_MAX];
        claw_utils_file_pair_recovery_t action = CLAW_UTILS_FILE_PAIR_RETAINED;
        esp_err_t err;

        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
            continue;
        }
        if (!name_has_suffix(name, CLAW_UTILS_FILE_PAIR_TXN_SUFFIX)) {
            continue;
        }
        base_len = name_len - suffix_len;
        if (base_len <= json_len ||
            strncmp(name + base_len - json_len, ".json", json_len) != 0 ||
            base_len - json_len >= sizeof(id)) {
            ESP_LOGE(TAG, "foreign pair transaction directory in defs: %s", name);
            result = ESP_ERR_INVALID_STATE;
            break;
        }
        memcpy(id, name, base_len - json_len);
        id[base_len - json_len] = '\0';
        def_path(first, sizeof(first), id);
        instruction_path(second, sizeof(second), id);
        err = claw_utils_file_pair_txn_recover(first, second, &action);
        if (err == ESP_ERR_NOT_FOUND) {
            continue; /* Removed concurrently after readdir. */
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "pair recovery for %s did not resolve (action=%d): %s",
                     id, (int)action, esp_err_to_name(err));
            result = err;
            break;
        }
        ESP_LOGW(TAG, "recovered automation pair %s action=%d", id, (int)action);
    }
    if (closedir(handle) != 0) {
        ESP_LOGE(TAG, "closedir %s failed: errno=%d", dir, errno);
        if (result == ESP_OK) {
            result = ESP_FAIL;
        }
    }
    return result;
}

/* Current instruction text: pair member first, then the legacy directory.
 * A missing instruction is an empty string, matching the load contract. */
static esp_err_t read_instruction_alloc(const char *id, char **out)
{
    char path[CLAW_AUTOMATION_PATH_MAX];
    esp_err_t err;

    if (!id || !id[0] || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    instruction_path(path, sizeof(path), id);
    err = read_file_alloc(path, CLAW_AUTOMATION_INSTRUCTION_MAX, out);
    if (err == ESP_ERR_NOT_FOUND) {
        legacy_instruction_path(path, sizeof(path), id);
        err = read_file_alloc(path, CLAW_AUTOMATION_INSTRUCTION_MAX, out);
    }
    if (err == ESP_ERR_NOT_FOUND) {
        *out = strdup("");
        return *out ? ESP_OK : ESP_ERR_NO_MEM;
    }
    return err;
}

/* Publish the definition JSON and instruction as one recoverable pair. The
 * definition is first so its transaction directory and revision stay the
 * canonical anchor named by txn/<id>.json; the instruction is second. */
static esp_err_t publish_def_pair(const char *id, const char *json,
                                  const char *instruction)
{
    char first[CLAW_AUTOMATION_PATH_MAX];
    char second[CLAW_AUTOMATION_PATH_MAX];
    char legacy[CLAW_AUTOMATION_PATH_MAX];
    const size_t instruction_len = instruction ? strlen(instruction) : 0;
    esp_err_t err;

    if (!id || !id[0] || !json) {
        return ESP_ERR_INVALID_ARG;
    }
    def_path(first, sizeof(first), id);
    instruction_path(second, sizeof(second), id);
    err = claw_utils_file_pair_publish(first, json, strlen(json),
                                       second, instruction, instruction_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "pair publication for %s failed: %s", id, esp_err_to_name(err));
        return err;
    }
    /* Best-effort upgrade cleanup; the new pair is already verified. */
    legacy_instruction_path(legacy, sizeof(legacy), id);
    if (remove(legacy) != 0 && errno != ENOENT) {
        ESP_LOGW(TAG, "published pair for %s but could not remove legacy instruction %s: errno=%d",
                 id, legacy, errno);
    }
    return ESP_OK;
}

esp_err_t claw_automation_store_begin_txn(const char *id, cJSON *def,
                                          const char *instruction)
{
    cJSON *root = cJSON_CreateObject();
    char path[CLAW_AUTOMATION_PATH_MAX];
    char *json;
    esp_err_t err;

    if (!root || !id || !def) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    cJSON_AddStringToObject(root, "id", id);
    cJSON_AddItemToObject(root, "def", cJSON_Duplicate(def, true));
    cJSON_AddStringToObject(root, "instruction", instruction ? instruction : "");
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) {
        return ESP_ERR_NO_MEM;
    }
    txn_path(path, sizeof(path), id);
    err = write_atomic(path, json, strlen(json));
    free(json);
    return err;
}

esp_err_t claw_automation_store_commit_txn(const char *id)
{
    char path[CLAW_AUTOMATION_PATH_MAX];

    txn_path(path, sizeof(path), id);
    if (remove(path) == 0 || errno == ENOENT) {
        return ESP_OK;
    }
    ESP_LOGE(TAG, "could not remove transaction journal %s: errno=%d", path, errno);
    return ESP_FAIL;
}

esp_err_t claw_automation_store_txn_list_json(char **out_json)
{
    char dir[CLAW_AUTOMATION_PATH_MAX];
    DIR *handle;
    struct dirent *entry;
    cJSON *array = cJSON_CreateArray();

    *out_json = NULL;
    if (!array) {
        return ESP_ERR_NO_MEM;
    }
    path_join(dir, sizeof(dir), s_automation.root_dir, "txn");
    handle = opendir(dir);
    if (handle) {
        while ((entry = readdir(handle)) != NULL) {
            size_t len = strlen(entry->d_name);

            if (len < 6 || strcmp(entry->d_name + len - 5, ".json") != 0) {
                continue;
            }
            char path[CLAW_AUTOMATION_PATH_MAX];
            char *json = NULL;

            strlcpy(path, dir, sizeof(path));
            strlcat(path, "/", sizeof(path));
            strlcat(path, entry->d_name, sizeof(path));
            if (read_file_alloc(path, 40000, &json) != ESP_OK) {
                cJSON *bad = cJSON_CreateObject();

                if (bad) {
                    char id[CLAW_AUTOMATION_ID_LEN];
                    strlcpy(id, entry->d_name, sizeof(id));
                    id[strlen(id) - 5] = '\0';
                    cJSON_AddStringToObject(bad, "id", id);
                    cJSON_AddStringToObject(bad, "error", "unreadable");
                    cJSON_AddItemToArray(array, bad);
                }
                continue;
            }
            cJSON *root = cJSON_Parse(json);

            free(json);
            if (cJSON_IsObject(root)) {
                cJSON_AddItemToArray(array, root);
            } else {
                cJSON *bad = cJSON_CreateObject();

                if (bad) {
                    char id[CLAW_AUTOMATION_ID_LEN];
                    strlcpy(id, entry->d_name, sizeof(id));
                    id[strlen(id) - 5] = '\0';
                    cJSON_AddStringToObject(bad, "id", id);
                    cJSON_AddStringToObject(bad, "error", "corrupt");
                    cJSON_AddItemToArray(array, bad);
                }
                cJSON_Delete(root);
            }
        }
        closedir(handle);
    }
    *out_json = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    return *out_json ? ESP_OK : ESP_ERR_NO_MEM;
}

/* Strict tools-list validation for the autonomous authorizer. The tolerant
 * parser silently ignores a malformed or oversized list; authorization must
 * instead fail closed because an unidentified/partially parsed list cannot
 * prove that an effectful tool was not requested. */
static esp_err_t validate_tools_json(const cJSON *root)
{
    cJSON *tools = cJSON_GetObjectItem(root, "tools");
    cJSON *tool = NULL;
    size_t used = 0;

    if (!tools) {
        return ESP_OK;
    }
    if (!cJSON_IsArray(tools)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    cJSON_ArrayForEach(tool, tools) {
        const char *value = cJSON_GetStringValue(tool);
        size_t length;
        size_t separator;

        if (!value || !value[0]) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        length = strlen(value);
        separator = used ? 1 : 0;
        if (length >= CLAW_AUTOMATION_TOOLS_LEN ||
                used + separator + length >= CLAW_AUTOMATION_TOOLS_LEN) {
            return ESP_ERR_INVALID_SIZE;
        }
        used += separator + length;
    }
    return ESP_OK;
}

static esp_err_t load_def_impl_locked(const char *id,
                                      claw_automation_def_t *out_def,
                                      char **out_instruction,
                                      bool strict)
{
    char path[CLAW_AUTOMATION_PATH_MAX];
    char *json = NULL;
    cJSON *root;
    esp_err_t err;

    if (!id || !id[0] || !out_def) {
        return ESP_ERR_INVALID_ARG;
    }
    if (out_instruction) {
        *out_instruction = NULL;
    }
    def_path(path, sizeof(path), id);
    err = read_file_alloc(path, 8192, &json);
    if (err != ESP_OK) {
        return err;
    }
    root = cJSON_Parse(json);
    free(json);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (strict) {
        err = validate_tools_json(root);
        if (err != ESP_OK) {
            cJSON_Delete(root);
            return err;
        }
    }
    err = claw_automation_def_from_json(root, out_def);
    cJSON_Delete(root);
    if (err != ESP_OK) {
        return err;
    }
    if (strict && strcmp(out_def->id, id) != 0) {
        /* The definition file must describe the automation named by the
         * session; otherwise the authorizer would apply another task's policy. */
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (out_instruction) {
        err = read_instruction_alloc(id, out_instruction);
    }
    return err;
}

/* Serialize the definition read with pair publication: both members are read
 * under the same lock that protects the two renames, so a live reader cannot
 * return a new definition with the previous instruction. */
static esp_err_t load_def_impl(const char *id,
                               claw_automation_def_t *out_def,
                               char **out_instruction,
                               bool strict)
{
    store_lock();
    esp_err_t err = load_def_impl_locked(id, out_def, out_instruction, strict);

    store_unlock();
    return err;
}

esp_err_t claw_automation_store_load_def(const char *id,
                                         claw_automation_def_t *out_def,
                                         char **out_instruction)
{
    return load_def_impl(id, out_def, out_instruction, false);
}

esp_err_t claw_automation_store_load_def_checked(const char *id,
                                                 claw_automation_def_t *out_def,
                                                 char **out_instruction)
{
    return load_def_impl(id, out_def, out_instruction, true);
}

static esp_err_t save_def_locked(const claw_automation_def_t *def,
                                 const char *instruction)
{
    cJSON *root;
    char *json;
    char *current_instruction = NULL;
    esp_err_t err;

    if (!def || !def->id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    root = claw_automation_def_to_json(def);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) {
        return ESP_ERR_NO_MEM;
    }
    if (!instruction) {
        /* NULL means "do not change the instruction". Read the current text
         * (pair member or legacy file) and republish it in the same pair so a
         * definition-only update cannot split the document. Every production
         * caller already supplies the text explicitly. */
        err = read_instruction_alloc(def->id, &current_instruction);
        if (err != ESP_OK) {
            free(json);
            return err;
        }
    }
    err = publish_def_pair(def->id, json,
                           instruction ? instruction : current_instruction);
    free(current_instruction);
    free(json);
    return err;
}

esp_err_t claw_automation_store_save_def(const claw_automation_def_t *def,
                                         const char *instruction)
{
    store_lock();
    esp_err_t err = save_def_locked(def, instruction);

    store_unlock();
    return err;
}

static bool remove_optional_file(const char *path)
{
    if (remove(path) == 0 || errno == ENOENT) {
        return true;
    }
    ESP_LOGE(TAG, "remove %s failed: errno=%d", path, errno);
    return false;
}

static esp_err_t delete_def_locked(const char *id)
{
    char path[CLAW_AUTOMATION_PATH_MAX];
    bool ok = true;

    def_path(path, sizeof(path), id);
    ok = remove_optional_file(path) && ok;
    instruction_path(path, sizeof(path), id);
    ok = remove_optional_file(path) && ok;
    legacy_instruction_path(path, sizeof(path), id);
    ok = remove_optional_file(path) && ok;
    path_join3(path, sizeof(path), s_automation.root_dir, "state", id);
    strlcat(path, ".json", sizeof(path));
    ok = remove_optional_file(path) && ok;
    return ok ? ESP_OK : ESP_FAIL;
}

esp_err_t claw_automation_store_delete_def(const char *id)
{
    store_lock();
    esp_err_t err = delete_def_locked(id);

    store_unlock();
    return err;
}

/* ---------------------------------------------------------------------- */
/* State                                                                  */
/* ---------------------------------------------------------------------- */

static void state_path(char *dst, size_t size, const char *id)
{
    char name[CLAW_AUTOMATION_ID_LEN + 8];

    snprintf(name, sizeof(name), "%s.json", id);
    path_join(dst, size, s_automation.root_dir, "state");
    strlcat(dst, "/", size);
    strlcat(dst, name, size);
}

esp_err_t claw_automation_store_load_state(const char *id, cJSON **out_state)
{
    char path[CLAW_AUTOMATION_PATH_MAX];
    char *json = NULL;
    esp_err_t err;

    *out_state = NULL;
    state_path(path, sizeof(path), id);
    err = read_file_alloc(path, 8192, &json);
    if (err != ESP_OK) {
        return err;
    }
    *out_state = cJSON_Parse(json);
    free(json);
    if (!cJSON_IsObject(*out_state)) {
        cJSON_Delete(*out_state);
        *out_state = NULL;
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

esp_err_t claw_automation_store_save_state(const char *id, cJSON *state)
{
    char path[CLAW_AUTOMATION_PATH_MAX];
    char dir[CLAW_AUTOMATION_PATH_MAX];
    char *json;
    esp_err_t err;

    if (!state) {
        return ESP_ERR_INVALID_ARG;
    }
    path_join(dir, sizeof(dir), s_automation.root_dir, "state");
    err = ensure_dir(dir);
    if (err != ESP_OK) {
        return err;
    }
    json = cJSON_PrintUnformatted(state);
    if (!json) {
        return ESP_ERR_NO_MEM;
    }
    state_path(path, sizeof(path), id);
    err = write_atomic(path, json, strlen(json));
    free(json);
    return err;
}

/* A notification was requested but not confirmed; keep it visible to clients
 * without turning the execution itself into a failure. */
static bool execution_delivery_missed(const char *delivery)
{
    claw_automation_delivery_state_t state;

    return claw_automation_delivery_state_parse(delivery, &state) &&
           claw_automation_delivery_state_missed(state);
}

static uint8_t delivery_retries_from_u32(uint32_t retries)
{
    return retries > UINT8_MAX ? UINT8_MAX : (uint8_t)retries;
}

/* Fill the pure retry decision input from one persisted execution. */
static void delivery_retry_record_from_json(
    cJSON *root,
    claw_automation_delivery_retry_record_t *out)
{
    cJSON *attempted = cJSON_GetObjectItemCaseSensitive(root, "delivery_attempted");

    memset(out, 0, sizeof(*out));
    copy_string(root, "id", out->execution_id, sizeof(out->execution_id));
    copy_string(root, "automation_id", out->automation_id,
                sizeof(out->automation_id));
    copy_string(root, "state", out->state, sizeof(out->state));
    out->terminal = claw_automation_delivery_retry_execution_terminal(out->state);
    copy_string(root, "delivery", out->delivery, sizeof(out->delivery));
    out->provenance_present = cJSON_IsBool(attempted);
    out->delivery_attempted = cJSON_IsTrue(attempted);
    out->retries_done = delivery_retries_from_u32(
                            json_u32(root, "delivery_retries", 0));
    copy_string(root, "delivery_text", out->text, sizeof(out->text));
    copy_string(root, "delivery_channel", out->channel, sizeof(out->channel));
    copy_string(root, "delivery_chat_id", out->chat_id, sizeof(out->chat_id));
    out->notified = cJSON_IsTrue(
                        cJSON_GetObjectItemCaseSensitive(root, "notified"));
    /* This is a display/decision helper for a handler with an authenticated
     * admin. The actual execute path re-checks the live transport callback. */
    out->transport_available = true;
}

static void delivery_retry_record_from_exec(
    const claw_automation_execution_t *exec,
    claw_automation_delivery_retry_record_t *out)
{
    memset(out, 0, sizeof(*out));
    strlcpy(out->execution_id, exec->id, sizeof(out->execution_id));
    strlcpy(out->automation_id, exec->automation_id, sizeof(out->automation_id));
    strlcpy(out->state, claw_automation_state_name(exec->state), sizeof(out->state));
    out->terminal = exec->state != CLAW_AUTOMATION_STATE_QUEUED &&
                    exec->state != CLAW_AUTOMATION_STATE_RUNNING;
    strlcpy(out->delivery, exec->delivery, sizeof(out->delivery));
    out->provenance_present = true; /* execution_to_json always emits it */
    out->delivery_attempted = exec->delivery_attempted;
    out->retries_done = delivery_retries_from_u32(exec->delivery_retries);
    strlcpy(out->text, exec->delivery_text, sizeof(out->text));
    strlcpy(out->channel, exec->delivery_channel, sizeof(out->channel));
    strlcpy(out->chat_id, exec->delivery_chat_id, sizeof(out->chat_id));
    out->notified = exec->notified;
    out->transport_available = true;
}

bool claw_automation_execution_json_retryable(cJSON *root)
{
    claw_automation_delivery_retry_record_t record;

    if (!cJSON_IsObject(root)) {
        return false;
    }
    delivery_retry_record_from_json(root, &record);
    return claw_automation_delivery_retry_decide(
               CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, &record, NULL) ==
           CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_ALLOWED;
}

static bool execution_retryable(const claw_automation_execution_t *exec)
{
    claw_automation_delivery_retry_record_t record;

    delivery_retry_record_from_exec(exec, &record);
    return claw_automation_delivery_retry_decide(
               CLAW_AUTOMATION_DELIVERY_CALLER_ADMIN, &record, NULL) ==
           CLAW_AUTOMATION_DELIVERY_RETRY_DECISION_ALLOWED;
}

/* Compact execution snapshot kept in the state file. The Automations list and
 * the summary use it instead of walking every history directory on each poll. */
static cJSON *execution_compact_json(const claw_automation_execution_t *exec)
{
    cJSON *root = cJSON_CreateObject();

    if (!root) {
        return NULL;
    }
    cJSON_AddStringToObject(root, "id", exec->id);
    cJSON_AddStringToObject(root, "state", claw_automation_state_name(exec->state));
    cJSON_AddStringToObject(root, "delivery", exec->delivery);
    cJSON_AddBoolToObject(root, "delivery_attempted", exec->delivery_attempted);
    cJSON_AddNumberToObject(root, "delivery_retries", exec->delivery_retries);
    cJSON_AddBoolToObject(root, "delivery_retryable", execution_retryable(exec));
    cJSON_AddBoolToObject(root, "notified", exec->notified);
    cJSON_AddBoolToObject(root, "delivery_missed",
                          execution_delivery_missed(exec->delivery));
    cJSON_AddNumberToObject(root, "started_ms", (double)exec->started_ms);
    cJSON_AddNumberToObject(root, "finished_ms", (double)exec->finished_ms);
    cJSON_AddNumberToObject(root, "duration_ms", exec->duration_ms);
    cJSON_AddNumberToObject(root, "iterations", exec->iterations);
    cJSON_AddNumberToObject(root, "tool_calls", exec->tool_calls);
    cJSON_AddNumberToObject(root, "prompt_tokens", exec->prompt_tokens);
    cJSON_AddNumberToObject(root, "completion_tokens", exec->completion_tokens);
    cJSON_AddBoolToObject(root, "changed", exec->changed);
    cJSON_AddBoolToObject(root, "usage_estimated", exec->usage_estimated);
    cJSON_AddStringToObject(root, "outcome",
                            claw_automation_attempt_outcome_name(exec->outcome));
    cJSON_AddBoolToObject(root, "response_received",
                          exec->core_outcome.response_received);
    cJSON_AddNumberToObject(root, "tool_calls_dispatched",
                            exec->core_outcome.tool_calls_dispatched);
    cJSON_AddBoolToObject(root, "tool_effects_uncertain",
                          exec->core_outcome.tool_effects_uncertain);
    cJSON_AddBoolToObject(root, "context_persisted",
                          exec->core_outcome.context_persisted);
    cJSON_AddStringToObject(root, "summary", exec->summary);
    cJSON_AddStringToObject(root, "error", exec->error);
    return root;
}

esp_err_t claw_automation_store_record_last_execution(const claw_automation_execution_t *exec)
{
    cJSON *state = NULL;
    cJSON *compact;

    if (!exec || !exec->automation_id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    if (claw_automation_store_load_state(exec->automation_id, &state) != ESP_OK ||
            !cJSON_IsObject(state)) {
        cJSON_Delete(state);
        state = cJSON_CreateObject();
    }
    if (!state) {
        return ESP_ERR_NO_MEM;
    }
    compact = execution_compact_json(exec);
    if (!compact) {
        cJSON_Delete(state);
        return ESP_ERR_NO_MEM;
    }
    cJSON_DeleteItemFromObjectCaseSensitive(state, "last_execution");
    cJSON_AddItemToObject(state, "last_execution", compact);
    esp_err_t err = claw_automation_store_save_state(exec->automation_id, state);

    cJSON_Delete(state);
    return err;
}

esp_err_t claw_automation_store_last_execution_json(const char *id, char **out_json)
{
    cJSON *state = NULL;

    *out_json = NULL;
    if (claw_automation_store_load_state(id, &state) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    cJSON *last = cJSON_GetObjectItemCaseSensitive(state, "last_execution");

    if (!cJSON_IsObject(last)) {
        cJSON_Delete(state);
        return ESP_ERR_NOT_FOUND;
    }
    cJSON *copy = cJSON_Duplicate(last, true);

    cJSON_Delete(state);
    if (!copy) {
        return ESP_ERR_NO_MEM;
    }
    *out_json = cJSON_PrintUnformatted(copy);
    cJSON_Delete(copy);
    return *out_json ? ESP_OK : ESP_ERR_NO_MEM;
}

/* ---------------------------------------------------------------------- */
/* Executions                                                             */
/* ---------------------------------------------------------------------- */

static void history_dir(char *dst, size_t size, const char *automation_id)
{
    path_join3(dst, size, s_automation.root_dir, "history", automation_id);
}

static esp_err_t ensure_history_dir(const char *automation_id)
{
    char dir[CLAW_AUTOMATION_PATH_MAX];

    history_dir(dir, sizeof(dir), automation_id);
    return ensure_dir(dir);
}

static void execution_path(char *dst, size_t size, const char *automation_id, const char *exec_id)
{
    char dir[CLAW_AUTOMATION_PATH_MAX];
    char name[CLAW_AUTOMATION_EXEC_ID_LEN + 8];

    history_dir(dir, sizeof(dir), automation_id);
    snprintf(name, sizeof(name), "%s.json", exec_id);
    path_join(dst, size, dir, name);
}

static cJSON *execution_to_json(const claw_automation_execution_t *exec, const char *result)
{
    cJSON *root = cJSON_CreateObject();

    if (!root) {
        return NULL;
    }
    cJSON_AddStringToObject(root, "id", exec->id);
    cJSON_AddStringToObject(root, "automation_id", exec->automation_id);
    cJSON_AddStringToObject(root, "automation_name", exec->automation_name);
    cJSON_AddStringToObject(root, "event_id", exec->event_id);
    cJSON_AddNumberToObject(root, "request_id", exec->request_id);
    cJSON_AddStringToObject(root, "state", claw_automation_state_name(exec->state));
    cJSON_AddNumberToObject(root, "scheduled_ms", (double)exec->scheduled_ms);
    cJSON_AddNumberToObject(root, "started_ms", (double)exec->started_ms);
    cJSON_AddNumberToObject(root, "finished_ms", (double)exec->finished_ms);
    cJSON_AddNumberToObject(root, "duration_ms", exec->duration_ms);
    cJSON_AddNumberToObject(root, "iterations", exec->iterations);
    cJSON_AddNumberToObject(root, "tool_calls", exec->tool_calls);
    cJSON_AddNumberToObject(root, "prompt_tokens", exec->prompt_tokens);
    cJSON_AddNumberToObject(root, "completion_tokens", exec->completion_tokens);
    cJSON_AddBoolToObject(root, "changed", exec->changed);
    cJSON_AddBoolToObject(root, "notified", exec->notified);
    cJSON_AddBoolToObject(root, "delivery_attempted", exec->delivery_attempted);
    cJSON_AddBoolToObject(root, "delivery_missed",
                          execution_delivery_missed(exec->delivery));
    cJSON_AddBoolToObject(root, "usage_estimated", exec->usage_estimated);
    /* Explicit side-effect accounting. `outcome` is never omitted so a
     * downgraded success cannot be mistaken for a clean one. */
    cJSON_AddStringToObject(root, "outcome",
                            claw_automation_attempt_outcome_name(exec->outcome));
    cJSON_AddBoolToObject(root, "response_received",
                          exec->core_outcome.response_received);
    cJSON_AddNumberToObject(root, "tool_calls_dispatched",
                            exec->core_outcome.tool_calls_dispatched);
    cJSON_AddBoolToObject(root, "tool_effects_uncertain",
                          exec->core_outcome.tool_effects_uncertain);
    cJSON_AddBoolToObject(root, "context_persisted",
                          exec->core_outcome.context_persisted);
    cJSON_AddStringToObject(root, "delivery", exec->delivery);
    cJSON_AddStringToObject(root, "delivery_text", exec->delivery_text);
    cJSON_AddStringToObject(root, "delivery_channel", exec->delivery_channel);
    cJSON_AddStringToObject(root, "delivery_chat_id", exec->delivery_chat_id);
    cJSON_AddNumberToObject(root, "delivery_retries", exec->delivery_retries);
    cJSON_AddBoolToObject(root, "delivery_retryable", execution_retryable(exec));
    cJSON_AddStringToObject(root, "summary", exec->summary);
    cJSON_AddStringToObject(root, "error", exec->error);
    cJSON_AddStringToObject(root, "hash", exec->hash);
    if (result && result[0]) {
        char truncated[CLAW_AUTOMATION_RESULT_MAX + 1];

        strlcpy(truncated, result, sizeof(truncated));
        cJSON_AddStringToObject(root, "result", truncated);
    }
    return root;
}

static esp_err_t write_execution_file(const claw_automation_execution_t *exec,
                                      const char *result)
{
    char path[CLAW_AUTOMATION_PATH_MAX];
    cJSON *root;
    char *json;
    esp_err_t err;

    err = ensure_history_dir(exec->automation_id);
    if (err != ESP_OK) {
        return err;
    }
    root = execution_to_json(exec, result);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) {
        return ESP_ERR_NO_MEM;
    }
    execution_path(path, sizeof(path), exec->automation_id, exec->id);
    err = write_atomic(path, json, strlen(json));
    free(json);
    if (err == ESP_OK) {
        (void)claw_automation_store_prune();
    }
    return err;
}

esp_err_t claw_automation_store_write_running(const claw_automation_execution_t *exec)
{
    return write_execution_file(exec, NULL);
}

esp_err_t claw_automation_store_write_execution(const claw_automation_execution_t *exec,
                                                const char *result_text)
{
    return write_execution_file(exec, result_text);
}

/* Directory helpers */
typedef struct {
    char path[CLAW_AUTOMATION_PATH_MAX];
    int64_t mtime_ms;
    size_t size;
} history_file_t;

static int compare_history_desc(const void *a, const void *b)
{
    const history_file_t *fa = a;
    const history_file_t *fb = b;

    if (fa->mtime_ms != fb->mtime_ms) {
        return fa->mtime_ms < fb->mtime_ms ? 1 : -1;
    }
    return strcmp(fb->path, fa->path);
}

static int compare_names_desc(const void *a, const void *b)
{
    const char *na = *(const char *const *)a;
    const char *nb = *(const char *const *)b;

    return strcmp(nb, na);
}

static size_t collect_history_files(const char *automation_id,
                                    history_file_t *files,
                                    size_t max_files)
{
    char dir[CLAW_AUTOMATION_PATH_MAX];
    DIR *handle;
    struct dirent *entry;
    size_t count = 0;

    if (automation_id && automation_id[0]) {
        history_dir(dir, sizeof(dir), automation_id);
    } else {
        path_join(dir, sizeof(dir), s_automation.root_dir, "history");
    }
    handle = opendir(dir);
    if (!handle) {
        return 0;
    }
    while ((entry = readdir(handle)) != NULL && count < max_files) {
        char full[CLAW_AUTOMATION_PATH_MAX];
        struct stat st;

        if (entry->d_name[0] == '.') {
            continue;
        }
        if (automation_id && automation_id[0]) {
            if (strstr(entry->d_name, ".json") == NULL) {
                continue;
            }
            strlcpy(full, dir, sizeof(full));
            strlcat(full, "/", sizeof(full));
            strlcat(full, entry->d_name, sizeof(full));
        } else {
            /* Global scan: entry is a task directory. */
            DIR *task = NULL;
            struct dirent *file = NULL;
            char task_dir[CLAW_AUTOMATION_PATH_MAX];

            if (strstr(entry->d_name, ".json") != NULL) {
                continue;
            }
            strlcpy(task_dir, dir, sizeof(task_dir));
            strlcat(task_dir, "/", sizeof(task_dir));
            strlcat(task_dir, entry->d_name, sizeof(task_dir));
            task = opendir(task_dir);
            if (!task) {
                continue;
            }
            while ((file = readdir(task)) != NULL && count < max_files) {
                char file_path[CLAW_AUTOMATION_PATH_MAX];

                if (file->d_name[0] == '.' || strstr(file->d_name, ".json") == NULL) {
                    continue;
                }
                strlcpy(file_path, task_dir, sizeof(file_path));
                strlcat(file_path, "/", sizeof(file_path));
                strlcat(file_path, file->d_name, sizeof(file_path));
                if (stat(file_path, &st) != 0) {
                    continue;
                }
                strlcpy(files[count].path, file_path, sizeof(files[count].path));
                files[count].mtime_ms = (int64_t)st.st_mtime * 1000;
                files[count].size = (size_t)st.st_size;
                count++;
            }
            closedir(task);
            continue;
        }
        if (stat(full, &st) != 0) {
            continue;
        }
        strlcpy(files[count].path, full, sizeof(files[count].path));
        files[count].mtime_ms = (int64_t)st.st_mtime * 1000;
        files[count].size = (size_t)st.st_size;
        count++;
    }
    closedir(handle);
    qsort(files, count, sizeof(files[0]), compare_history_desc);
    return count;
}

static char *read_json_file(const char *path)
{
    char *json = NULL;

    if (read_file_alloc(path, 8192, &json) != ESP_OK) {
        return NULL;
    }
    return json;
}

esp_err_t claw_automation_store_history_json(const char *automation_id,
                                             size_t offset,
                                             size_t limit,
                                             char **out_json)
{
    const size_t max_files = 256;
    history_file_t *files = calloc(max_files, sizeof(history_file_t));
    cJSON *array = cJSON_CreateArray();

    *out_json = NULL;
    if (!files || !array) {
        free(files);
        cJSON_Delete(array);
        return ESP_ERR_NO_MEM;
    }
    size_t count = collect_history_files(automation_id, files, max_files);
    size_t emitted = 0;

    for (size_t i = offset; i < count && emitted < limit; i++) {
        char *json = read_json_file(files[i].path);
        cJSON *item = json ? cJSON_Parse(json) : NULL;

        free(json);
        if (cJSON_IsObject(item)) {
            cJSON_AddItemToArray(array, item);
            emitted++;
        } else {
            cJSON_Delete(item);
        }
    }
    *out_json = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    free(files);
    return *out_json ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t claw_automation_store_add_execution_metrics(const char *exec_id,
                                                      uint32_t iterations,
                                                      uint32_t tool_calls,
                                                      uint32_t prompt_tokens,
                                                      uint32_t completion_tokens,
                                                      bool usage_estimated)
{
    const size_t max_files = 512;
    history_file_t *files = calloc(max_files, sizeof(history_file_t));
    esp_err_t err = ESP_ERR_NO_MEM;

    if (!files) {
        return ESP_ERR_NO_MEM;
    }
    size_t count = collect_history_files(NULL, files, max_files);

    err = ESP_ERR_NOT_FOUND;
    for (size_t i = 0; i < count; i++) {
        if (strstr(files[i].path, exec_id) == NULL) {
            continue;
        }
        char *json = read_json_file(files[i].path);

        if (!json) {
            err = ESP_FAIL;
            break;
        }
        cJSON *root = cJSON_Parse(json);

        free(json);
        if (!cJSON_IsObject(root)) {
            cJSON_Delete(root);
            err = ESP_ERR_INVALID_RESPONSE;
            break;
        }
        cJSON *v;
        v = cJSON_GetObjectItem(root, "iterations");
        cJSON_ReplaceItemInObjectCaseSensitive(root, "iterations",
            cJSON_CreateNumber((cJSON_IsNumber(v) ? (double)v->valuedouble : 0) + iterations));
        v = cJSON_GetObjectItem(root, "tool_calls");
        cJSON_ReplaceItemInObjectCaseSensitive(root, "tool_calls",
            cJSON_CreateNumber((cJSON_IsNumber(v) ? (double)v->valuedouble : 0) + tool_calls));
        v = cJSON_GetObjectItem(root, "prompt_tokens");
        cJSON_ReplaceItemInObjectCaseSensitive(root, "prompt_tokens",
            cJSON_CreateNumber((cJSON_IsNumber(v) ? (double)v->valuedouble : 0) + prompt_tokens));
        v = cJSON_GetObjectItem(root, "completion_tokens");
        cJSON_ReplaceItemInObjectCaseSensitive(root, "completion_tokens",
            cJSON_CreateNumber((cJSON_IsNumber(v) ? (double)v->valuedouble : 0) + completion_tokens));
        cJSON_ReplaceItemInObjectCaseSensitive(root, "usage_estimated",
            cJSON_CreateBool(usage_estimated ||
                cJSON_IsTrue(cJSON_GetObjectItem(root, "usage_estimated"))));
        char *rendered = cJSON_PrintUnformatted(root);

        cJSON_Delete(root);
        if (!rendered) {
            err = ESP_ERR_NO_MEM;
            break;
        }
        err = write_atomic(files[i].path, rendered, strlen(rendered));
        free(rendered);
        break;
    }
    free(files);
    return err;
}

esp_err_t claw_automation_store_execution_json(const char *exec_id, char **out_json)
{
    const size_t max_files = 512;
    history_file_t *files = calloc(max_files, sizeof(history_file_t));

    *out_json = NULL;
    if (!files) {
        return ESP_ERR_NO_MEM;
    }
    size_t count = collect_history_files(NULL, files, max_files);
    esp_err_t err = ESP_ERR_NOT_FOUND;

    for (size_t i = 0; i < count; i++) {
        if (strstr(files[i].path, exec_id) == NULL) {
            continue;
        }
        *out_json = read_json_file(files[i].path);
        err = *out_json ? ESP_OK : ESP_FAIL;
        break;
    }
    free(files);
    return err;
}

/* Exact `<exec_id>.json` basename match, never a substring of another id.
 * A known automation id scopes the scan to its own history directory so a
 * large global history cannot hide the record behind the 512-file cap. */
static bool execution_file_path(const char *automation_id,
                                const char *exec_id,
                                char *out,
                                size_t out_size)
{
    const size_t max_files = 256;
    history_file_t *files = calloc(max_files, sizeof(history_file_t));
    bool found = false;
    size_t id_len;

    if (!files) {
        return false;
    }
    if (!exec_id || !exec_id[0]) {
        free(files);
        return false;
    }
    id_len = strlen(exec_id);
    size_t count = collect_history_files(
                       automation_id && automation_id[0] ? automation_id : NULL,
                       files, max_files);

    for (size_t i = 0; i < count; i++) {
        const char *base = strrchr(files[i].path, '/');
        size_t base_len;

        base = base ? base + 1 : files[i].path;
        base_len = strlen(base);
        if (base_len != id_len + 5 || strncmp(base, exec_id, id_len) != 0 ||
                strcmp(base + id_len, ".json") != 0) {
            continue;
        }
        strlcpy(out, files[i].path, out_size);
        found = true;
        break;
    }
    free(files);
    return found;
}

esp_err_t claw_automation_store_latest_terminal_execution_json(
    const char *automation_id,
    char **out_json)
{
    const size_t max_files = 256;
    history_file_t *files = calloc(max_files, sizeof(history_file_t));
    esp_err_t err = ESP_ERR_NOT_FOUND;

    *out_json = NULL;
    if (!automation_id || !automation_id[0]) {
        free(files);
        return ESP_ERR_INVALID_ARG;
    }
    if (!files) {
        return ESP_ERR_NO_MEM;
    }
    size_t count = collect_history_files(automation_id, files, max_files);

    for (size_t i = 0; i < count; i++) {
        size_t path_len = strlen(files[i].path);
        char *json;
        cJSON *root;
        const char *state;

        /* Ignore journaled .json.new/.bak siblings left by an interrupted
         * atomic replace; only a complete execution file is authoritative. */
        if (path_len < 5 || strcmp(files[i].path + path_len - 5, ".json") != 0) {
            continue;
        }
        json = read_json_file(files[i].path);
        root = json ? cJSON_Parse(json) : NULL;
        if (!cJSON_IsObject(root)) {
            free(json);
            cJSON_Delete(root);
            continue;
        }
        state = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "state"));
        if (claw_automation_delivery_retry_execution_terminal(state)) {
            cJSON_Delete(root);
            *out_json = json;
            err = ESP_OK;
            break;
        }
        free(json);
        cJSON_Delete(root);
    }
    free(files);
    return err;
}

esp_err_t claw_automation_store_update_execution_json(const char *automation_id,
                                                      const char *exec_id,
                                                      cJSON *root)
{
    char path[CLAW_AUTOMATION_PATH_MAX];
    char *rendered;
    esp_err_t err;

    if (!cJSON_IsObject(root) ||
            !execution_file_path(automation_id, exec_id, path, sizeof(path))) {
        return ESP_ERR_NOT_FOUND;
    }
    rendered = cJSON_PrintUnformatted(root);
    if (!rendered) {
        return ESP_ERR_NO_MEM;
    }
    err = write_atomic(path, rendered, strlen(rendered));
    free(rendered);
    return err;
}

/* Keep the compact list snapshot consistent with the settled history file.
 * Only the delivery projection changes; execution state/result stay intact. */
static void update_last_execution_retry(const char *automation_id,
                                        const char *exec_id,
                                        cJSON *execution)
{
    cJSON *state = NULL;

    if (!automation_id || !automation_id[0] || !exec_id || !exec_id[0]) {
        return;
    }
    if (claw_automation_store_load_state(automation_id, &state) != ESP_OK ||
            !cJSON_IsObject(state)) {
        cJSON_Delete(state);
        return;
    }
    cJSON *last = cJSON_GetObjectItemCaseSensitive(state, "last_execution");
    const char *last_id = cJSON_IsObject(last) ?
                          cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(last, "id")) : NULL;

    if (!last_id || strcmp(last_id, exec_id) != 0) {
        cJSON_Delete(state);
        return;
    }
    const char *delivery = cJSON_GetStringValue(
                               cJSON_GetObjectItemCaseSensitive(execution, "delivery"));

    json_set_string(last, "delivery", delivery ? delivery : "none");
    json_set_bool(last, "delivery_attempted",
                  cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(
                                   execution, "delivery_attempted")));
    json_set_number(last, "delivery_retries",
                    cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(
                                             execution, "delivery_retries")));
    json_set_bool(last, "delivery_retryable",
                  cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(
                                   execution, "delivery_retryable")));
    json_set_bool(last, "notified",
                  cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(execution, "notified")));
    json_set_bool(last, "delivery_missed",
                  execution_delivery_missed(delivery));
    (void)claw_automation_store_save_state(automation_id, state);
    cJSON_Delete(state);
}

esp_err_t claw_automation_store_settle_delivery_retry(
    const char *automation_id,
    const char *exec_id,
    claw_automation_delivery_state_t state,
    bool attempted,
    uint32_t retries)
{
    char path[CLAW_AUTOMATION_PATH_MAX];
    char *json;
    cJSON *root;
    esp_err_t err;

    if (!execution_file_path(automation_id, exec_id, path, sizeof(path))) {
        return ESP_ERR_NOT_FOUND;
    }
    json = read_json_file(path);
    root = json ? cJSON_Parse(json) : NULL;
    free(json);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_RESPONSE;
    }
    char stored_automation_id[CLAW_AUTOMATION_ID_LEN] = {0};

    copy_string(root, "automation_id", stored_automation_id,
                sizeof(stored_automation_id));
    const char *name = claw_automation_delivery_state_name(state);

    json_set_string(root, "delivery", name);
    json_set_bool(root, "delivery_attempted", attempted);
    json_set_number(root, "delivery_retries",
                    delivery_retries_from_u32(retries));
    json_set_bool(root, "delivery_retry_safe", false);
    json_set_bool(root, "notified",
                  state == CLAW_AUTOMATION_DELIVERY_STATE_DELIVERED);
    json_set_bool(root, "delivery_missed", execution_delivery_missed(name));
    json_set_bool(root, "delivery_retryable",
                  claw_automation_execution_json_retryable(root));
    char *rendered = cJSON_PrintUnformatted(root);

    if (!rendered) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    err = write_atomic(path, rendered, strlen(rendered));
    free(rendered);
    if (err == ESP_OK) {
        update_last_execution_retry(stored_automation_id, exec_id, root);
    }
    cJSON_Delete(root);
    return err;
}

/* ---------------------------------------------------------------------- */
/* Listing and definitions                                                */
/* ---------------------------------------------------------------------- */

static bool contains_ci(const char *haystack, const char *needle)
{
    size_t len;

    if (!needle || !needle[0]) {
        return true;
    }
    if (!haystack) {
        return false;
    }
    len = strlen(needle);
    for (const char *p = haystack; *p; p++) {
        size_t i = 0;

        while (i < len && p[i] &&
                tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == len) {
            return true;
        }
    }
    return false;
}

esp_err_t claw_automation_store_list_json(size_t offset,
                                          size_t limit,
                                          const char *query,
                                          char **out_json)
{
    char dir[CLAW_AUTOMATION_PATH_MAX];
    DIR *handle;
    struct dirent *entry;
    cJSON *array = cJSON_CreateArray();
    size_t matched = 0;
    size_t emitted = 0;

    *out_json = NULL;
    if (!array) {
        return ESP_ERR_NO_MEM;
    }
    path_join(dir, sizeof(dir), s_automation.root_dir, "defs");
    handle = opendir(dir);
    if (!handle) {
        *out_json = cJSON_PrintUnformatted(array);
        cJSON_Delete(array);
        return *out_json ? ESP_OK : ESP_ERR_NO_MEM;
    }
    while ((entry = readdir(handle)) != NULL) {
        char id[CLAW_AUTOMATION_ID_LEN];
        char path[CLAW_AUTOMATION_PATH_MAX];
        char *json;
        cJSON *root;

        if (entry->d_name[0] == '.' || !name_has_suffix(entry->d_name, ".json")) {
            continue;
        }
        strlcpy(id, entry->d_name, sizeof(id));
        char *dot = strrchr(id, '.');

        if (dot) {
            *dot = '\0';
        }
        strlcpy(path, dir, sizeof(path));
            strlcat(path, "/", sizeof(path));
            strlcat(path, entry->d_name, sizeof(path));
        json = read_json_file(path);
        root = json ? cJSON_Parse(json) : NULL;

        free(json);
        if (!cJSON_IsObject(root)) {
            cJSON_Delete(root);
            continue;
        }
        const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(root, "name"));
        const char *description = cJSON_GetStringValue(
                                      cJSON_GetObjectItem(root, "description"));

        if (!contains_ci(name, query) && !contains_ci(description, query) &&
                !contains_ci(id, query)) {
            cJSON_Delete(root);
            continue;
        }
        matched++;
        if (matched > offset && emitted < limit) {
            cJSON_AddItemToArray(array, root);
            emitted++;
        } else {
            cJSON_Delete(root);
        }
    }
    closedir(handle);
    *out_json = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    return *out_json ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t claw_automation_store_get_json(const char *id,
                                         bool with_instruction,
                                         char **out_json)
{
    claw_automation_def_t def;
    char *instruction = NULL;
    esp_err_t err = claw_automation_store_load_def(id, &def, &instruction);

    *out_json = NULL;
    if (err != ESP_OK) {
        return err;
    }
    cJSON *root = claw_automation_def_to_json(&def);

    if (!root) {
        free(instruction);
        return ESP_ERR_NO_MEM;
    }
    if (with_instruction) {
        cJSON_AddStringToObject(root, "instruction", instruction ? instruction : "");
    }
    *out_json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    free(instruction);
    return *out_json ? ESP_OK : ESP_ERR_NO_MEM;
}

/* ---------------------------------------------------------------------- */
/* Summary                                                                */
/* ---------------------------------------------------------------------- */

static size_t directory_size(const char *path)
{
    DIR *dir = opendir(path);
    struct dirent *entry;
    size_t total = 0;

    if (!dir) {
        return 0;
    }
    while ((entry = readdir(dir)) != NULL) {
        char full[CLAW_AUTOMATION_PATH_MAX];
        struct stat st;

        if (entry->d_name[0] == '.') {
            continue;
        }
        /* Recovery artifacts are transient; report only live definition,
         * instruction and history bytes. */
        if (name_has_suffix(entry->d_name, CLAW_UTILS_FILE_PAIR_TXN_SUFFIX)) {
            continue;
        }
        strlcpy(full, path, sizeof(full));
        strlcat(full, "/", sizeof(full));
        strlcat(full, entry->d_name, sizeof(full));
        if (stat(full, &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            total += directory_size(full);
        } else if (S_ISREG(st.st_mode)) {
            total += (size_t)st.st_size;
        }
    }
    closedir(dir);
    return total;
}

esp_err_t claw_automation_store_summary_json(char **out_json)
{
    char dir[CLAW_AUTOMATION_PATH_MAX];
    DIR *handle;
    struct dirent *entry;
    cJSON *root = cJSON_CreateObject();
    int total = 0;
    int enabled = 0;
    int active = 0;
    int disabled = 0;
    int paused = 0;
    int completed_once = 0;
    int scheduled = 0;
    int failed = 0;
    int timed_out = 0;
    int interrupted = 0;
    int running = 0;
    int64_t next_ms = 0;

    *out_json = NULL;
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    path_join(dir, sizeof(dir), s_automation.root_dir, "defs");
    handle = opendir(dir);
    if (handle) {
        while ((entry = readdir(handle)) != NULL) {
            claw_automation_def_t def;
            char id[CLAW_AUTOMATION_ID_LEN];
            char path[CLAW_AUTOMATION_PATH_MAX];
            char *json;
            cJSON *item;

            if (entry->d_name[0] == '.' || !name_has_suffix(entry->d_name, ".json")) {
                continue;
            }
            strlcpy(id, entry->d_name, sizeof(id));
            char *dot = strrchr(id, '.');

            if (dot) {
                *dot = '\0';
            }
            strlcpy(path, dir, sizeof(path));
            strlcat(path, "/", sizeof(path));
            strlcat(path, entry->d_name, sizeof(path));
            json = read_json_file(path);
            item = json ? cJSON_Parse(json) : NULL;

            free(json);
            if (!cJSON_IsObject(item)) {
                cJSON_Delete(item);
                continue;
            }
            memset(&def, 0, sizeof(def));
            if (claw_automation_def_from_json(item, &def) != ESP_OK) {
                cJSON_Delete(item);
                continue;
            }
            cJSON_Delete(item);
            total++;
            if (def.enabled) {
                enabled++;
            } else {
                disabled++;
            }
            if (def.paused) {
                paused++;
            }

            char sched_id[CAP_SCHEDULER_ID_LEN];
            cap_scheduler_snapshot_t snapshot;
            bool has_snapshot = false;

            snprintf(sched_id, sizeof(sched_id), "auto_%s", id);
            if (cap_scheduler_get_snapshot(sched_id, &snapshot) == ESP_OK) {
                has_snapshot = true;
            }
            bool once_completed = def.schedule_kind == CLAW_AUTOMATION_SCHEDULE_ONCE &&
                                  has_snapshot &&
                                  snapshot.status == CAP_SCHEDULER_STATUS_COMPLETED;

            if (once_completed) {
                completed_once++;
            }
            bool is_active = def.enabled && !def.paused && !once_completed;

            if (is_active) {
                active++;
                if (has_snapshot && snapshot.next_fire_ms > 0) {
                    scheduled++;
                    if (next_ms == 0 || snapshot.next_fire_ms < next_ms) {
                        next_ms = snapshot.next_fire_ms;
                    }
                }
            }

            cJSON *state = NULL;

            if (claw_automation_store_load_state(id, &state) == ESP_OK) {
                cJSON *last = cJSON_GetObjectItemCaseSensitive(state, "last_execution");
                const char *last_state = cJSON_GetStringValue(
                                             cJSON_GetObjectItemCaseSensitive(last, "state"));

                if (last_state && strcmp(last_state, "failed") == 0) {
                    failed++;
                } else if (last_state && strcmp(last_state, "timeout") == 0) {
                    failed++;
                    timed_out++;
                } else if (last_state && strcmp(last_state, "interrupted") == 0) {
                    interrupted++;
                } else if (last_state && strcmp(last_state, "running") == 0) {
                    running++;
                }
                cJSON_Delete(state);
            }
        }
        closedir(handle);
    }
    char history_path[CLAW_AUTOMATION_PATH_MAX];
    char defs_path[CLAW_AUTOMATION_PATH_MAX];
    char instructions_path[CLAW_AUTOMATION_PATH_MAX];

    path_join(history_path, sizeof(history_path), s_automation.root_dir, "history");
    path_join(defs_path, sizeof(defs_path), s_automation.root_dir, "defs");
    path_join(instructions_path, sizeof(instructions_path), s_automation.root_dir,
              "instructions");
    cJSON_AddNumberToObject(root, "total", total);
    cJSON_AddNumberToObject(root, "enabled", enabled);
    cJSON_AddNumberToObject(root, "active", active);
    cJSON_AddNumberToObject(root, "disabled", disabled);
    cJSON_AddNumberToObject(root, "paused", paused);
    cJSON_AddNumberToObject(root, "completed", completed_once);
    cJSON_AddNumberToObject(root, "scheduled", scheduled);
    cJSON_AddNumberToObject(root, "running", running);
    cJSON_AddNumberToObject(root, "queued", 0);
    cJSON_AddNumberToObject(root, "failed", failed);
    cJSON_AddNumberToObject(root, "timed_out", timed_out);
    cJSON_AddNumberToObject(root, "interrupted", interrupted);
    cJSON_AddNumberToObject(root, "next_ms", (double)next_ms);
    cJSON_AddNumberToObject(root, "history_bytes", directory_size(history_path));
    cJSON_AddNumberToObject(root, "defs_bytes", directory_size(defs_path) +
                            directory_size(instructions_path));
    cJSON_AddNumberToObject(root, "history_limit_bytes",
                            CLAW_AUTOMATION_HISTORY_TOTAL_BYTES);
    uint64_t total_space = 0;
    uint64_t free_space = 0;

    if (claw_paths_get_space(CLAW_PATH_DATA, &total_space, &free_space) == ESP_OK) {
        cJSON_AddNumberToObject(root, "storage_total_bytes", (double)total_space);
        cJSON_AddNumberToObject(root, "storage_free_bytes", (double)free_space);
        cJSON_AddBoolToObject(root, "storage_warning", free_space < 256 * 1024);
    }
    uint32_t scheduler_used = 0;
    uint32_t scheduler_max = 0;
    uint32_t scheduler_managed = 0;

    if (cap_scheduler_get_capacity(&scheduler_used, &scheduler_max,
                                   &scheduler_managed) == ESP_OK) {
        cJSON_AddNumberToObject(root, "scheduler_used", scheduler_used);
        cJSON_AddNumberToObject(root, "scheduler_max", scheduler_max);
        cJSON_AddNumberToObject(root, "scheduler_managed", scheduler_managed);
        cJSON_AddNumberToObject(root, "scheduler_legacy",
                                scheduler_used > scheduler_managed ?
                                scheduler_used - scheduler_managed : 0);
        cJSON_AddNumberToObject(root, "scheduler_free",
                                scheduler_used < scheduler_max ?
                                scheduler_max - scheduler_used : 0);
        cJSON_AddBoolToObject(root, "scheduler_full",
                              scheduler_max > 0 && scheduler_used >= scheduler_max);
    }
    *out_json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return *out_json ? ESP_OK : ESP_ERR_NO_MEM;
}

/* ---------------------------------------------------------------------- */
/* Retention and recovery                                                 */
/* ---------------------------------------------------------------------- */

esp_err_t claw_automation_store_prune_limit(size_t total_limit)
{
    const size_t max_files = 512;
    history_file_t *files = calloc(max_files, sizeof(history_file_t));

    if (!files) {
        return ESP_ERR_NO_MEM;
    }
    size_t count = collect_history_files(NULL, files, max_files);
    size_t total = 0;

    for (size_t i = 0; i < count; i++) {
        total += files[i].size;
    }
    /* Delete oldest entries until the global limit is respected. */
    for (size_t i = 0; i < count && total > total_limit; i++) {
        if (remove(files[i].path) == 0) {
            total -= files[i].size;
        }
    }
    free(files);
    return ESP_OK;
}

esp_err_t claw_automation_store_prune(void)
{
    return claw_automation_store_prune_limit(CLAW_AUTOMATION_HISTORY_TOTAL_BYTES);
}

static void json_set_bool(cJSON *root, const char *name, bool value)
{
    cJSON_DeleteItemFromObjectCaseSensitive(root, name);
    cJSON_AddBoolToObject(root, name, value);
}

static void json_set_string(cJSON *root, const char *name, const char *value)
{
    cJSON_DeleteItemFromObjectCaseSensitive(root, name);
    cJSON_AddStringToObject(root, name, value);
}

static void json_set_number(cJSON *root, const char *name, double value)
{
    cJSON_DeleteItemFromObjectCaseSensitive(root, name);
    cJSON_AddNumberToObject(root, name, value);
}

/*
 * Reconcile one terminal execution that was left with delivery pending or
 * sending. Never sends: a pending record with explicit pre-send provenance
 * becomes not_sent (retry-safe), everything else becomes unknown.
 */
static bool reconcile_execution_delivery_json(
    cJSON *root,
    claw_automation_delivery_reconcile_t *out_reconciled)
{
    cJSON *delivery = cJSON_GetObjectItemCaseSensitive(root, "delivery");
    cJSON *attempted = cJSON_GetObjectItemCaseSensitive(root, "delivery_attempted");
    claw_automation_delivery_provenance_t provenance =
        CLAW_AUTOMATION_DELIVERY_PROVENANCE_LEGACY;

    if (!cJSON_IsString(delivery) || !delivery->valuestring || !delivery->valuestring[0]) {
        return false;
    }
    if (cJSON_IsBool(attempted)) {
        provenance = cJSON_IsTrue(attempted) ?
                     CLAW_AUTOMATION_DELIVERY_PROVENANCE_ATTEMPTED :
                     CLAW_AUTOMATION_DELIVERY_PROVENANCE_PREPARED;
    }
    *out_reconciled = claw_automation_delivery_reconcile(delivery->valuestring,
                                                        provenance);
    if (!out_reconciled->changed) {
        return false;
    }
    json_set_string(root, "delivery",
                    claw_automation_delivery_state_name(out_reconciled->outcome));
    json_set_bool(root, "notified", false);
    json_set_bool(root, "delivery_missed",
                  claw_automation_delivery_state_missed(out_reconciled->outcome));
    json_set_bool(root, "delivery_reconciled", true);
    json_set_bool(root, "delivery_retry_safe", out_reconciled->retry_safe);
    json_set_bool(root, "delivery_retryable",
                  claw_automation_execution_json_retryable(root));
    return true;
}

/* Keep the compact list snapshot consistent with the reconciled history file. */
static void update_last_execution_delivery(
    const char *automation_id,
    const char *exec_id,
    cJSON *execution,
    const claw_automation_delivery_reconcile_t *reconciled)
{
    cJSON *state = NULL;

    if (!automation_id || !automation_id[0] || !exec_id || !exec_id[0] ||
            !reconciled || !reconciled->changed) {
        return;
    }
    if (claw_automation_store_load_state(automation_id, &state) != ESP_OK ||
            !cJSON_IsObject(state)) {
        cJSON_Delete(state);
        return;
    }
    cJSON *last = cJSON_GetObjectItemCaseSensitive(state, "last_execution");
    const char *last_id = cJSON_IsObject(last) ?
                          cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(last, "id")) : NULL;

    if (!last_id || strcmp(last_id, exec_id) != 0) {
        cJSON_Delete(state);
        return;
    }
    json_set_string(last, "delivery",
                    claw_automation_delivery_state_name(reconciled->outcome));
    json_set_bool(last, "notified", false);
    json_set_bool(last, "delivery_missed",
                  claw_automation_delivery_state_missed(reconciled->outcome));
    json_set_bool(last, "delivery_reconciled", true);
    json_set_bool(last, "delivery_retry_safe", reconciled->retry_safe);
    json_set_bool(last, "delivery_retryable",
                  cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(
                                   execution, "delivery_retryable")));
    json_set_number(last, "delivery_retries",
                    cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(
                                             execution, "delivery_retries")));
    (void)claw_automation_store_save_state(automation_id, state);
    cJSON_Delete(state);
}

esp_err_t claw_automation_store_mark_interrupted(void)
{
    const size_t max_files = 512;
    history_file_t *files = calloc(max_files, sizeof(history_file_t));
    unsigned reconciled_count = 0;

    if (!files) {
        return ESP_ERR_NO_MEM;
    }
    size_t count = collect_history_files(NULL, files, max_files);

    for (size_t i = 0; i < count; i++) {
        char *json = read_json_file(files[i].path);
        cJSON *root = json ? cJSON_Parse(json) : NULL;

        free(json);
        if (!cJSON_IsObject(root)) {
            cJSON_Delete(root);
            continue;
        }
        const char *state = cJSON_GetStringValue(cJSON_GetObjectItem(root, "state"));
        bool changed = false;
        bool interrupted = false;

        if (state && (strcmp(state, "running") == 0 || strcmp(state, "queued") == 0)) {
            json_set_string(root, "state", "interrupted");
            json_set_string(root, "error", "interrupted by reboot");
            cJSON_DeleteItemFromObjectCaseSensitive(root, "finished_ms");
            cJSON_AddNumberToObject(root, "finished_ms",
                                    (double)(time(NULL) * 1000LL));
            changed = true;
            interrupted = true;
        }
        claw_automation_delivery_reconcile_t delivery = {0};

        if (reconcile_execution_delivery_json(root, &delivery)) {
            changed = true;
            reconciled_count++;
        }
        if (changed) {
            char *rendered = cJSON_PrintUnformatted(root);

            if (rendered) {
                (void)write_atomic(files[i].path, rendered, strlen(rendered));
                free(rendered);
            }
        }
        const char *automation_id = cJSON_GetStringValue(
                                        cJSON_GetObjectItem(root, "automation_id"));
        const char *exec_id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "id"));

        if (interrupted && automation_id && automation_id[0]) {
            claw_automation_execution_t exec = {0};

            strlcpy(exec.automation_id, automation_id, sizeof(exec.automation_id));
            if (exec_id) {
                strlcpy(exec.id, exec_id, sizeof(exec.id));
            }
            exec.state = CLAW_AUTOMATION_STATE_INTERRUPTED;
            exec.started_ms = json_int64(root, "started_ms", 0);
            exec.finished_ms = json_int64(root, "finished_ms", 0);
            strlcpy(exec.error, "interrupted by reboot", sizeof(exec.error));
            (void)claw_automation_store_record_last_execution(&exec);
        }
        if (delivery.changed) {
            update_last_execution_delivery(automation_id, exec_id, root, &delivery);
        }
        cJSON_Delete(root);
    }
    ESP_LOGI(TAG, "recovery scan: %u execution files checked, %u delivery states reconciled",
             (unsigned)count, reconciled_count);
    free(files);
    return ESP_OK;
}

/* ---------------------------------------------------------------------- */
/* Drafts                                                                 */
/* ---------------------------------------------------------------------- */

/* Accept existing numeric IDs and the new random hex IDs. Never interpret
 * a callback-supplied ID as a path. Leave room for ".json" in list buffers. */
static bool draft_id_valid(const char *id)
{
    if (!id || strncmp(id, "dr_", 3) != 0) return false;
    size_t len = strnlen(id, CLAW_AUTOMATION_DRAFT_LEN);
    if (len <= 3 || len + sizeof(".json") > CLAW_AUTOMATION_DRAFT_LEN) return false;
    for (size_t i = 3; i < len; ++i) {
        char ch = id[i];
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') ||
              ch == '_')) return false;
    }
    return true;
}

static bool draft_filename_id(const char *name, char id[CLAW_AUTOMATION_DRAFT_LEN])
{
    size_t len = strlen(name);
    if (len <= 5 || len >= CLAW_AUTOMATION_DRAFT_LEN ||
        strcmp(name + len - 5, ".json") != 0) return false;
    memcpy(id, name, len - 5);
    id[len - 5] = '\0';
    return draft_id_valid(id);
}

static bool draft_path(char *dst, size_t size, const char *draft_id)
{
    if (!draft_id_valid(draft_id)) return false;
    int n = snprintf(dst, size, "%s/drafts/%s.json", s_automation.root_dir, draft_id);
    return n > 0 && (size_t)n < size;
}

/* Called under the manager lock. Preserve any previous draft or journal
 * artifact instead of passing a colliding ID to the replace writer. */
static esp_err_t draft_path_available(const char *path)
{
    const char *suffixes[] = { "", ".used", ".new", ".bak" };
    char candidate[CLAW_AUTOMATION_PATH_MAX + 8];
    struct stat st;
    for (size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); ++i) {
        int n = snprintf(candidate, sizeof(candidate), "%s%s", path, suffixes[i]);
        if (n < 0 || (size_t)n >= sizeof(candidate)) return ESP_ERR_INVALID_SIZE;
        if (stat(candidate, &st) == 0) return ESP_ERR_INVALID_STATE;
        if (errno != ENOENT) return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t claw_automation_store_save_draft(const char *draft_id,
                                           const char *draft_json,
                                           const char *instruction,
                                           const char *owner)
{
    char path[CLAW_AUTOMATION_PATH_MAX];
    if (!draft_path(path, sizeof(path), draft_id) || !owner || !owner[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    if (instruction && strlen(instruction) > CLAW_AUTOMATION_INSTRUCTION_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t err = draft_path_available(path);
    if (err != ESP_OK) return err;
    cJSON *root = cJSON_CreateObject();
    cJSON *def;
    char *def_text;
    char *rendered;
    char approval[CLAW_AUTOMATION_DRAFT_APPROVAL_LEN];
    int64_t now = (int64_t)time(NULL) * 1000;

    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    def = cJSON_Parse(draft_json);
    if (!def) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    /* The approval is computed from the canonical serialization that is also
     * written here. Confirmation recomputes it from the stored definition, so
     * a modified definition/instruction/owner can never inherit an old
     * approval. */
    def_text = cJSON_PrintUnformatted(def);
    if (!def_text) {
        cJSON_Delete(def);
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    claw_automation_draft_approval(def_text, instruction ? instruction : "",
                                   owner, approval, sizeof(approval));
    free(def_text);
    if (!cJSON_AddItemToObject(root, "def", def)) {
        cJSON_Delete(def);
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    if (!cJSON_AddStringToObject(root, "instruction", instruction ? instruction : "") ||
        !cJSON_AddStringToObject(root, "owner", owner) ||
        !cJSON_AddStringToObject(root, "approval", approval) ||
        !cJSON_AddNumberToObject(root, "created_ms", (double)now) ||
        !cJSON_AddNumberToObject(root, "expires_ms", (double)(now + 15 * 60 * 1000))) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    rendered = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!rendered) {
        return ESP_ERR_NO_MEM;
    }
    err = write_atomic(path, rendered, strlen(rendered));
    free(rendered);
    return err;
}

esp_err_t claw_automation_store_claim_draft(const char *draft_id)
{
    char path[CLAW_AUTOMATION_PATH_MAX];
    char used[CLAW_AUTOMATION_PATH_MAX + 8];

    if (!draft_path(path, sizeof(path), draft_id)) return ESP_ERR_INVALID_ARG;
    snprintf(used, sizeof(used), "%s.used", path);
    struct stat st;
    if (stat(used, &st) == 0 || errno != ENOENT) return ESP_ERR_INVALID_STATE;
    return rename(path, used) == 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t claw_automation_store_release_draft(const char *draft_id)
{
    char path[CLAW_AUTOMATION_PATH_MAX];
    char used[CLAW_AUTOMATION_PATH_MAX + 8];

    if (!draft_path(path, sizeof(path), draft_id)) return ESP_ERR_INVALID_ARG;
    snprintf(used, sizeof(used), "%s.used", path);
    return rename(used, path) == 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t claw_automation_store_prune_drafts(size_t max_drafts, int64_t now_ms)
{
    char dir[CLAW_AUTOMATION_PATH_MAX];
    DIR *handle;
    struct dirent *entry;
    size_t count = 0;

    path_join(dir, sizeof(dir), s_automation.root_dir, "drafts");
    handle = opendir(dir);
    if (!handle) {
        return ESP_OK;
    }
    while ((entry = readdir(handle)) != NULL) {
        char id[CLAW_AUTOMATION_DRAFT_LEN];
        if (!draft_filename_id(entry->d_name, id)) continue;
        char path[CLAW_AUTOMATION_PATH_MAX];
        char *json = NULL;
        cJSON *root;

        strlcpy(path, dir, sizeof(path));
        strlcat(path, "/", sizeof(path));
        strlcat(path, entry->d_name, sizeof(path));
        if (read_file_alloc(path, CLAW_AUTOMATION_DRAFT_FILE_MAX, &json) != ESP_OK) {
            continue;
        }
        root = cJSON_Parse(json);
        free(json);
        if (!cJSON_IsObject(root)) {
            /* cJSON does not distinguish an allocation failure from malformed
             * input. Neither is permission to delete a saved draft. */
            cJSON_Delete(root);
            continue;
        }
        cJSON *expires = cJSON_GetObjectItem(root, "expires_ms");

        if (cJSON_IsNumber(expires) && now_ms > 0 &&
                (int64_t)expires->valuedouble < now_ms) {
            cJSON_Delete(root);
            remove(path);
            continue;
        }
        cJSON_Delete(root);
        count++;
        if (count > max_drafts) {
            remove(path);
            count--;
        }
    }
    closedir(handle);
    return ESP_OK;
}

esp_err_t claw_automation_store_list_drafts_json(const char *owner, char **out_json)
{
    char dir[CLAW_AUTOMATION_PATH_MAX];
    DIR *handle;
    struct dirent *entry;
    cJSON *array = cJSON_CreateArray();
    int64_t now = (int64_t)time(NULL) * 1000;

    *out_json = NULL;
    if (!array) {
        return ESP_ERR_NO_MEM;
    }
    path_join(dir, sizeof(dir), s_automation.root_dir, "drafts");
    handle = opendir(dir);
    if (handle) {
        while ((entry = readdir(handle)) != NULL) {
            char id[CLAW_AUTOMATION_DRAFT_LEN];
            if (!draft_filename_id(entry->d_name, id)) continue;
            char path[CLAW_AUTOMATION_PATH_MAX];
            char *json = NULL;

            strlcpy(path, dir, sizeof(path));
            strlcat(path, "/", sizeof(path));
            strlcat(path, entry->d_name, sizeof(path));
            if (read_file_alloc(path, CLAW_AUTOMATION_DRAFT_FILE_MAX, &json) != ESP_OK) {
                continue;
            }
            cJSON *root = cJSON_Parse(json);

            free(json);
            if (!cJSON_IsObject(root)) {
                cJSON_Delete(root);
                continue;
            }
            const char *stored_owner = cJSON_GetStringValue(
                                           cJSON_GetObjectItem(root, "owner"));
            cJSON *expires = cJSON_GetObjectItem(root, "expires_ms");

            if (cJSON_IsNumber(expires) &&
                    (int64_t)expires->valuedouble < now) {
                cJSON_Delete(root);
                remove(path);
                continue;
            }
            if (owner && owner[0] && (!stored_owner ||
                                      strcmp(stored_owner, owner) != 0)) {
                cJSON_Delete(root);
                continue;
            }
            cJSON_AddStringToObject(root, "id", id);
            cJSON_AddItemToArray(array, root);
        }
        closedir(handle);
    }
    *out_json = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    return *out_json ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t claw_automation_store_load_draft(const char *draft_id, char **out_json)
{
    char path[CLAW_AUTOMATION_PATH_MAX];

    *out_json = NULL;
    if (!draft_path(path, sizeof(path), draft_id)) return ESP_ERR_INVALID_ARG;
    return read_file_alloc(path, CLAW_AUTOMATION_DRAFT_FILE_MAX, out_json);
}

esp_err_t claw_automation_store_delete_draft(const char *draft_id)
{
    char path[CLAW_AUTOMATION_PATH_MAX];
    char used[CLAW_AUTOMATION_PATH_MAX + 8];
    bool failed = false;

    if (!draft_path(path, sizeof(path), draft_id)) return ESP_ERR_INVALID_ARG;
    snprintf(used, sizeof(used), "%s.used", path);
    if (remove(path) != 0 && errno != ENOENT) {
        failed = true;
    }
    if (remove(used) != 0 && errno != ENOENT) {
        failed = true;
    }
    return failed ? ESP_FAIL : ESP_OK;
}
