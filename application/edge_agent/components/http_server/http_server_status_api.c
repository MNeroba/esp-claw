/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include <limits.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "app_claw.h"
#include "claw_core.h"
#include "claw_cap.h"
#include "llm/claw_llm_runtime.h"
#include "claw_skill.h"
#include "claw_version.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_private/esp_clk.h"
#include "apps/esp_sntp.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/task.h"
#include "soc/soc_caps.h"
#if SOC_TEMP_SENSOR_SUPPORTED
#include "driver/temperature_sensor.h"
#endif
#if CONFIG_APP_CLAW_CAP_SCHEDULER
#include "cap_scheduler.h"
#endif

#define STATUS_SAMPLE_INTERVAL_MS 5000
#define STATUS_TASK_STACK_SIZE    8192
#define STATUS_TASK_PRIORITY      1
#define STATUS_PARTITION_MAX      16
#define STATUS_CPU_TASK_MAX       64
#define STATUS_FILE_SCAN_INTERVAL_MS 60000
#define STATUS_FILE_SCAN_BUDGET      512
#define STATUS_FILE_SCAN_DEPTH       4

typedef struct {
    char label[17];
    uint32_t size;
    uint32_t used;
    bool used_available;
    uint8_t type;
    uint8_t subtype;
} status_partition_t;

typedef struct {
    bool sampled;
    uint64_t captured_uptime_ms;
    uint64_t uptime_seconds;
    bool wifi_available;
    http_server_wifi_status_t wifi;
    bool config_available;
    char llm_provider[32];
    char llm_model[64];
    char llm_backend[32];
    bool llm_supports_tools;
    bool llm_supports_vision;
    bool telegram_configured;
    bool telegram_enabled;
    bool webim_enabled;
    bool memory_enabled;
    bool web_search_configured;
    char enabled_cap_groups[APP_CONFIG_STR_LEN];
    claw_llm_runtime_diagnostics_t llm;
    char llm_last_error[160];
    bool core_available;
    claw_core_diagnostics_t core;
    uint32_t skill_count;
    bool skill_count_available;
    uint32_t tool_count;
    bool tool_count_available;
    uint32_t scheduled_task_count;
    bool scheduled_task_count_available;
    uint32_t task_count;
    uint32_t cpu_frequency_mhz;
    bool cpu_load_available;
    uint8_t cpu_load_percent[CONFIG_FREERTOS_NUMBER_OF_CORES];
    uint8_t cpu_cores;
    uint16_t chip_revision;
    char soc[24];
    char board[64];
    char firmware_version[32];
    char firmware_git_version[48];
    char firmware_git_commit[16];
    char idf_version[32];
    char build_date[32];
    char reset_reason[24];
    bool system_time_valid;
    int64_t system_time_unix;
    bool ntp_synced;
    bool ntp_enabled;
    bool temperature_available;
    float temperature_celsius;
    bool flash_size_available;
    uint32_t flash_size;
    bool app_partition_available;
    uint32_t app_partition_size;
    char app_partition_label[17];
    status_partition_t partitions[STATUS_PARTITION_MAX];
    size_t partition_count;
    bool internal_heap_available;
    uint32_t internal_total;
    uint32_t internal_free;
    uint32_t internal_min_free;
    uint32_t internal_largest_free;
    bool psram_available;
    uint32_t psram_total;
    uint32_t psram_free;
    uint32_t psram_min_free;
    uint32_t psram_largest_free;
    bool storage_available;
    uint64_t storage_total;
    uint64_t storage_free;
    bool memory_files_available;
    uint64_t memory_files_bytes;
    bool history_files_available;
    uint64_t history_files_bytes;
    char storage_path[HTTP_SERVER_PATH_MAX];
} status_snapshot_t;

static SemaphoreHandle_t s_status_lock;
static TaskHandle_t s_status_task;
static app_config_t *s_status_config;
static status_snapshot_t s_status_snapshot;
static uint64_t s_last_file_scan_ms;
static bool s_memory_scan_available;
static uint64_t s_memory_file_bytes;
static bool s_history_scan_available;
static uint64_t s_history_file_bytes;
#if SOC_TEMP_SENSOR_SUPPORTED
static temperature_sensor_handle_t s_temperature_sensor;
static bool s_temperature_init_attempted;
#endif

static bool error_contains_secret(const char *error, const char *secret);
static bool capability_group_enabled(const char *groups, const char *wanted);

#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
static TaskStatus_t s_task_stats[STATUS_CPU_TASK_MAX];
static uint32_t s_previous_idle_runtime[CONFIG_FREERTOS_NUMBER_OF_CORES];
static int64_t s_previous_cpu_sample_us;
static bool s_previous_cpu_sample_valid;
#endif

static void json_add_u64(cJSON *object, const char *key, uint64_t value, bool available)
{
    if (available) cJSON_AddNumberToObject(object, key, (double)value);
    else cJSON_AddNullToObject(object, key);
}

static void json_add_string_or_null(cJSON *object, const char *key, const char *value)
{
    if (value && value[0]) cJSON_AddStringToObject(object, key, value);
    else cJSON_AddNullToObject(object, key);
}

static const char *chip_model_name(esp_chip_model_t model)
{
    switch (model) {
    case CHIP_ESP32: return "ESP32";
    case CHIP_ESP32S2: return "ESP32-S2";
    case CHIP_ESP32S3: return "ESP32-S3";
    case CHIP_ESP32C2: return "ESP32-C2";
    case CHIP_ESP32C3: return "ESP32-C3";
    case CHIP_ESP32C5: return "ESP32-C5";
    case CHIP_ESP32C6: return "ESP32-C6";
    case CHIP_ESP32C61: return "ESP32-C61";
    case CHIP_ESP32H2: return "ESP32-H2";
    case CHIP_ESP32H21: return "ESP32-H21";
    case CHIP_ESP32H4: return "ESP32-H4";
    case CHIP_ESP32P4: return "ESP32-P4";
    default: return "Unavailable";
    }
}

static const char *reset_reason_name(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_POWERON: return "Power on";
    case ESP_RST_EXT: return "External pin";
    case ESP_RST_SW: return "Software restart";
    case ESP_RST_PANIC: return "Panic";
    case ESP_RST_INT_WDT: return "Interrupt watchdog";
    case ESP_RST_TASK_WDT: return "Task watchdog";
    case ESP_RST_WDT: return "Watchdog";
    case ESP_RST_DEEPSLEEP: return "Deep sleep wake";
    case ESP_RST_BROWNOUT: return "Brownout";
    case ESP_RST_SDIO: return "SDIO";
    case ESP_RST_USB: return "USB";
    case ESP_RST_JTAG: return "JTAG";
    case ESP_RST_EFUSE: return "eFuse";
    case ESP_RST_PWR_GLITCH: return "Power glitch";
    case ESP_RST_CPU_LOCKUP: return "CPU lockup";
    default: return "Unknown";
    }
}

static uint32_t size_to_u32(size_t value)
{
    return value > UINT32_MAX ? UINT32_MAX : (uint32_t)value;
}

static bool scan_directory_bytes(const char *path, unsigned depth, size_t *budget, uint64_t *out_bytes)
{
    DIR *dir;
    struct dirent *entry;
    bool complete = true;

    if (!path || !budget || !out_bytes) return false;
    dir = opendir(path);
    if (!dir) return errno == ENOENT;
    while ((entry = readdir(dir)) != NULL) {
        char child[HTTP_SERVER_PATH_MAX];
        struct stat info;
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        if (*budget == 0) {
            complete = false;
            break;
        }
        (*budget)--;
        int written = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (written < 0 || (size_t)written >= sizeof(child) || stat(child, &info) != 0) {
            complete = false;
            continue;
        }
        if (S_ISDIR(info.st_mode)) {
            if (depth == 0 || !scan_directory_bytes(child, depth - 1, budget, out_bytes)) complete = false;
        } else if (S_ISREG(info.st_mode)) {
            uint64_t size = (uint64_t)info.st_size;
            if (UINT64_MAX - *out_bytes < size) *out_bytes = UINT64_MAX;
            else *out_bytes += size;
        }
    }
    closedir(dir);
    return complete;
}

static void collect_file_sizes(status_snapshot_t *snapshot)
{
    uint64_t now_ms = (uint64_t)(esp_timer_get_time() / 1000);
    if (!snapshot->storage_available) {
        s_memory_scan_available = false;
        s_history_scan_available = false;
    } else if (s_last_file_scan_ms == 0 || now_ms - s_last_file_scan_ms >= STATUS_FILE_SCAN_INTERVAL_MS) {
        char memory_path[HTTP_SERVER_PATH_MAX];
        char sessions_path[HTTP_SERVER_PATH_MAX];
        size_t memory_budget = STATUS_FILE_SCAN_BUDGET;
        size_t sessions_budget = STATUS_FILE_SCAN_BUDGET;
        uint64_t memory_bytes = 0;
        uint64_t history_bytes = 0;
        int memory_written = snprintf(memory_path, sizeof(memory_path), "%s/memory", snapshot->storage_path);
        int sessions_written = snprintf(sessions_path, sizeof(sessions_path), "%s/sessions", snapshot->storage_path);
        s_memory_scan_available = memory_written > 0 && (size_t)memory_written < sizeof(memory_path) &&
                                  scan_directory_bytes(memory_path, STATUS_FILE_SCAN_DEPTH, &memory_budget, &memory_bytes);
        s_history_scan_available = sessions_written > 0 && (size_t)sessions_written < sizeof(sessions_path) &&
                                   scan_directory_bytes(sessions_path, STATUS_FILE_SCAN_DEPTH, &sessions_budget, &history_bytes);
        s_memory_file_bytes = memory_bytes;
        s_history_file_bytes = history_bytes;
        s_last_file_scan_ms = now_ms;
    }
    snapshot->memory_files_available = s_memory_scan_available;
    snapshot->memory_files_bytes = s_memory_file_bytes;
    snapshot->history_files_available = s_history_scan_available;
    snapshot->history_files_bytes = s_history_file_bytes;
}

#if SOC_TEMP_SENSOR_SUPPORTED
static void collect_temperature(status_snapshot_t *snapshot)
{
    if (!s_temperature_init_attempted) {
        temperature_sensor_config_t config = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
        s_temperature_init_attempted = true;
        if (temperature_sensor_install(&config, &s_temperature_sensor) != ESP_OK ||
            temperature_sensor_enable(s_temperature_sensor) != ESP_OK) {
            if (s_temperature_sensor) {
                temperature_sensor_uninstall(s_temperature_sensor);
                s_temperature_sensor = NULL;
            }
        }
    }
    if (s_temperature_sensor &&
        temperature_sensor_get_celsius(s_temperature_sensor, &snapshot->temperature_celsius) == ESP_OK) {
        snapshot->temperature_available = true;
    }
}
#endif

static void collect_cpu_load(status_snapshot_t *snapshot)
{
    snapshot->task_count = (uint32_t)uxTaskGetNumberOfTasks();
    snapshot->cpu_cores = CONFIG_FREERTOS_NUMBER_OF_CORES;
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    if (snapshot->task_count > STATUS_CPU_TASK_MAX) return;
    UBaseType_t count = uxTaskGetSystemState(s_task_stats, STATUS_CPU_TASK_MAX, NULL);
    int64_t now_us = esp_timer_get_time();
    uint32_t idle_runtime[CONFIG_FREERTOS_NUMBER_OF_CORES] = {0};
    bool idle_found[CONFIG_FREERTOS_NUMBER_OF_CORES] = {false};
    if (count > STATUS_CPU_TASK_MAX) return;

    for (UBaseType_t i = 0; i < count; i++) {
        const char *name = s_task_stats[i].pcTaskName;
        if (!name) continue;
        if (strcmp(name, "IDLE") == 0 || strcmp(name, "IDLE0") == 0) {
            idle_runtime[0] = (uint32_t)s_task_stats[i].ulRunTimeCounter;
            idle_found[0] = true;
        }
#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
        else if (strcmp(name, "IDLE1") == 0) {
            idle_runtime[1] = (uint32_t)s_task_stats[i].ulRunTimeCounter;
            idle_found[1] = true;
        }
#endif
#if CONFIG_FREERTOS_NUMBER_OF_CORES > 2
        else if (strcmp(name, "IDLE2") == 0) {
            idle_runtime[2] = (uint32_t)s_task_stats[i].ulRunTimeCounter;
            idle_found[2] = true;
        }
#endif
    }

    if (!s_previous_cpu_sample_valid) {
        memcpy(s_previous_idle_runtime, idle_runtime, sizeof(idle_runtime));
        s_previous_cpu_sample_us = now_us;
        s_previous_cpu_sample_valid = idle_found[0];
        return;
    }

    int64_t elapsed_us = now_us - s_previous_cpu_sample_us;
    if (elapsed_us <= 0) return;
    for (uint8_t core = 0; core < snapshot->cpu_cores; core++) {
        if (!idle_found[core]) return;
    }
    for (uint8_t core = 0; core < snapshot->cpu_cores; core++) {
        uint32_t idle_delta = idle_runtime[core] - s_previous_idle_runtime[core];
        uint64_t idle_percent = ((uint64_t)idle_delta * 100U) / (uint64_t)elapsed_us;
        snapshot->cpu_load_percent[core] = (uint8_t)(idle_percent >= 100U ? 0U : 100U - idle_percent);
    }
    snapshot->cpu_load_available = true;
    memcpy(s_previous_idle_runtime, idle_runtime, sizeof(idle_runtime));
    s_previous_cpu_sample_us = now_us;
#endif
}

static esp_err_t count_skill(const claw_skill_catalog_entry_t *entry, void *user_ctx)
{
    (void)entry;
    uint32_t *count = user_ctx;
    if (*count < UINT32_MAX) (*count)++;
    return ESP_OK;
}

static void collect_snapshot(status_snapshot_t *snapshot)
{
    http_server_ctx_t *ctx = http_server_ctx();
    app_config_t *config = s_status_config;
    esp_chip_info_t chip = {0};
    const esp_partition_t *running_partition;
    uint32_t physical_flash_size = 0;
    uint64_t fs_total = 0;
    uint64_t fs_free = 0;
    time_t now;

    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->captured_uptime_ms = (uint64_t)(esp_timer_get_time() / 1000);
    snapshot->uptime_seconds = snapshot->captured_uptime_ms / 1000U;
    strlcpy(snapshot->storage_path, ctx->storage_base_path, sizeof(snapshot->storage_path));

    snapshot->wifi_available = ctx->services.get_wifi_status &&
                               ctx->services.get_wifi_status(&snapshot->wifi) == ESP_OK;
    if (config) {
        memset(config, 0, sizeof(*config));
        snapshot->config_available = ctx->services.load_config &&
                                     ctx->services.load_config(config) == ESP_OK;
    }
    if (snapshot->config_available) {
        strlcpy(snapshot->llm_provider, config->llm_endpoint_provider, sizeof(snapshot->llm_provider));
        strlcpy(snapshot->llm_model, config->llm_model, sizeof(snapshot->llm_model));
        strlcpy(snapshot->llm_backend, config->llm_backend_type, sizeof(snapshot->llm_backend));
        snapshot->llm_supports_tools = strcmp(config->llm_supports_tools, "true") == 0 ||
                                       strcmp(config->llm_supports_tools, "1") == 0;
        snapshot->llm_supports_vision = strcmp(config->llm_supports_vision, "true") == 0 ||
                                        strcmp(config->llm_supports_vision, "1") == 0;
        snapshot->telegram_enabled = capability_group_enabled(config->enabled_cap_groups, "cap_im_tg");
        snapshot->webim_enabled = capability_group_enabled(config->enabled_cap_groups, "cap_im_local");
#if CONFIG_APP_CLAW_CAP_MEMORY && CONFIG_APP_CLAW_MEMORY_MODE_FULL
        snapshot->memory_enabled = capability_group_enabled(config->enabled_cap_groups, "claw_memory");
#endif
        snapshot->telegram_configured = config->tg_bot_token[0] && config->tg_admin_user_id[0];
        snapshot->web_search_configured = config->search_provider[0] &&
                                         (config->search_brave_key[0] || config->search_tavily_key[0]);
        strlcpy(snapshot->enabled_cap_groups,
                config->enabled_cap_groups,
                sizeof(snapshot->enabled_cap_groups));
    }
    claw_llm_runtime_get_diagnostics(&snapshot->llm);
    strlcpy(snapshot->llm_last_error, snapshot->llm.last_error, sizeof(snapshot->llm_last_error));
    if (snapshot->config_available &&
        (error_contains_secret(snapshot->llm_last_error, config->llm_api_key) ||
         error_contains_secret(snapshot->llm_last_error, config->tg_bot_token) ||
         error_contains_secret(snapshot->llm_last_error, config->search_brave_key) ||
         error_contains_secret(snapshot->llm_last_error, config->search_tavily_key) ||
         error_contains_secret(snapshot->llm_last_error, config->llm_base_url) ||
         error_contains_secret(snapshot->llm_last_error, config->wifi_password) ||
         error_contains_secret(snapshot->llm_last_error, config->ap_password))) {
        strlcpy(snapshot->llm_last_error,
                "Provider error details redacted because they contained a credential.",
                sizeof(snapshot->llm_last_error));
    } else if (!snapshot->config_available) {
        snapshot->llm_last_error[0] = '\0';
    }

    claw_core_handle_t core = app_claw_get_core();
    if (core && claw_core_get_diagnostics(core, &snapshot->core) == ESP_OK) {
        snapshot->core_available = true;
    }
    snapshot->skill_count_available = claw_skill_foreach_catalog_entry(count_skill,
                                                                         &snapshot->skill_count) == ESP_OK;
    claw_cap_list_t tools = claw_cap_list();
    snapshot->tool_count = tools.count > UINT32_MAX ? UINT32_MAX : (uint32_t)tools.count;
    snapshot->tool_count_available = snapshot->core_available && tools.items != NULL;
#if CONFIG_APP_CLAW_CAP_SCHEDULER
    uint32_t scheduler_enabled = 0;
    snapshot->scheduled_task_count_available = cap_scheduler_get_counts(&snapshot->scheduled_task_count,
                                                                         &scheduler_enabled) == ESP_OK;
    (void)scheduler_enabled;
#endif

    esp_chip_info(&chip);
    strlcpy(snapshot->soc, chip_model_name(chip.model), sizeof(snapshot->soc));
    snapshot->cpu_cores = chip.cores;
    snapshot->chip_revision = chip.revision;
#ifdef CONFIG_ESP_BOARD_NAME
    strlcpy(snapshot->board, CONFIG_ESP_BOARD_NAME, sizeof(snapshot->board));
#endif
    snapshot->cpu_frequency_mhz = (uint32_t)(esp_clk_cpu_freq() / 1000000);
    strlcpy(snapshot->firmware_version, ctx->firmware_version, sizeof(snapshot->firmware_version));
    strlcpy(snapshot->firmware_git_version, claw_get_git_version(), sizeof(snapshot->firmware_git_version));
    strlcpy(snapshot->firmware_git_commit, claw_get_git_commit(), sizeof(snapshot->firmware_git_commit));
    strlcpy(snapshot->idf_version, esp_get_idf_version(), sizeof(snapshot->idf_version));
    snprintf(snapshot->build_date, sizeof(snapshot->build_date), "%s %s", __DATE__, __TIME__);
    strlcpy(snapshot->reset_reason, reset_reason_name(esp_reset_reason()), sizeof(snapshot->reset_reason));
    snapshot->internal_total = size_to_u32(heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    snapshot->internal_free = size_to_u32(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    snapshot->internal_min_free = size_to_u32(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    snapshot->internal_largest_free = size_to_u32(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    snapshot->internal_heap_available = snapshot->internal_total > 0;
    snapshot->psram_total = size_to_u32(heap_caps_get_total_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    snapshot->psram_free = size_to_u32(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    snapshot->psram_min_free = size_to_u32(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    snapshot->psram_largest_free = size_to_u32(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    snapshot->psram_available = snapshot->psram_total > 0;

    now = time(NULL);
    if (now > 1600000000) {
        snapshot->system_time_valid = true;
        snapshot->system_time_unix = (int64_t)now;
    }
    snapshot->ntp_enabled = esp_sntp_enabled();
    snapshot->ntp_synced = sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED;
#if SOC_TEMP_SENSOR_SUPPORTED
    collect_temperature(snapshot);
#endif

    snapshot->flash_size_available = esp_flash_get_size(NULL, &physical_flash_size) == ESP_OK;
    snapshot->flash_size = physical_flash_size;
    running_partition = esp_ota_get_running_partition();
    if (running_partition) {
        snapshot->app_partition_available = true;
        snapshot->app_partition_size = running_partition->size;
        strlcpy(snapshot->app_partition_label, running_partition->label, sizeof(snapshot->app_partition_label));
    }
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY,
                                                      ESP_PARTITION_SUBTYPE_ANY,
                                                      NULL);
    if (ctx->services.get_storage_info &&
        ctx->services.get_storage_info(&fs_total, &fs_free) == ESP_OK && fs_free <= fs_total) {
        snapshot->storage_available = true;
        snapshot->storage_total = fs_total;
        snapshot->storage_free = fs_free;
    }
    for (; it && snapshot->partition_count < STATUS_PARTITION_MAX; it = esp_partition_next(it)) {
        const esp_partition_t *partition = esp_partition_get(it);
        status_partition_t *entry = &snapshot->partitions[snapshot->partition_count++];
        strlcpy(entry->label, partition->label, sizeof(entry->label));
        entry->size = partition->size;
        entry->type = partition->type;
        entry->subtype = partition->subtype;
        if (strcmp(partition->label, "system") == 0) {
            uint64_t system_total = 0;
            uint64_t system_free = 0;
            if (esp_vfs_fat_info("/system", &system_total, &system_free) == ESP_OK &&
                system_free <= system_total) {
                entry->used_available = true;
                entry->used = size_to_u32((size_t)(system_total - system_free));
            }
        } else if (strcmp(snapshot->storage_path, "/fatfs") == 0 &&
            strcmp(partition->label, "storage") == 0 && snapshot->storage_available) {
            entry->used_available = true;
            entry->used = size_to_u32((size_t)(fs_total - fs_free));
        }
    }
    if (it) esp_partition_iterator_release(it);

    collect_cpu_load(snapshot);
    collect_file_sizes(snapshot);
    snapshot->sampled = true;
    if (config) memset(config, 0, sizeof(*config));
}

static void status_snapshot_task(void *arg)
{
    (void)arg;
    for (;;) {
        status_snapshot_t next;
        collect_snapshot(&next);
        if (xSemaphoreTake(s_status_lock, pdMS_TO_TICKS(100)) == pdTRUE) {
            s_status_snapshot = next;
            xSemaphoreGive(s_status_lock);
        }
        vTaskDelay(pdMS_TO_TICKS(STATUS_SAMPLE_INTERVAL_MS));
    }
}

static bool capability_group_enabled(const char *groups, const char *wanted)
{
    if (!groups || !groups[0]) return true;
    char copy[APP_CONFIG_STR_LEN];
    strlcpy(copy, groups, sizeof(copy));
    char *saveptr = NULL;
    for (char *token = strtok_r(copy, ",; ", &saveptr); token;
         token = strtok_r(NULL, ",; ", &saveptr)) {
        if (strcmp(token, wanted) == 0) return true;
    }
    return false;
}

static void add_service(cJSON *services, const char *name, const char *state)
{
    cJSON *item = cJSON_CreateObject();
    if (!item) return;
    cJSON_AddStringToObject(item, "name", name);
    cJSON_AddStringToObject(item, "status", state);
    cJSON_AddItemToArray(services, item);
}

static void add_services(cJSON *root, const status_snapshot_t *snapshot)
{
    cJSON *services = cJSON_CreateArray();
    if (!services) return;
    add_service(services, "Web Server", http_server_ctx()->server ? "Running" : "Disabled");
    if (!snapshot->config_available) {
        add_service(services, "LLM Backend", "Unavailable");
    } else if (!snapshot->llm_model[0] || !snapshot->llm_backend[0]) {
        add_service(services, "LLM Backend", "Disabled");
    } else {
        add_service(services, "LLM Backend", snapshot->llm.has_request && !snapshot->llm.last_success ? "Error" : "Idle");
    }
#if CONFIG_APP_CLAW_CAP_IM_TG
    add_service(services, "Telegram", snapshot->config_available && snapshot->telegram_enabled &&
                snapshot->telegram_configured ? "Idle" : "Disabled");
#else
    add_service(services, "Telegram", "Unavailable");
#endif
#if CONFIG_APP_CLAW_CAP_IM_LOCAL
    add_service(services, "Web IM", !snapshot->config_available ? "Unavailable" :
                !snapshot->webim_enabled ? "Disabled" :
                http_server_ctx()->webim_server ? "Running" : "Idle");
#else
    add_service(services, "Web IM", "Unavailable");
#endif
#if CONFIG_APP_CLAW_CAP_WEB_SEARCH
    add_service(services, "Web Search", snapshot->config_available && snapshot->web_search_configured &&
                capability_group_enabled(snapshot->enabled_cap_groups, "cap_web_search") ? "Idle" : "Disabled");
#else
    add_service(services, "Web Search", "Unavailable");
#endif
#if CONFIG_APP_CLAW_CAP_SCHEDULER
    add_service(services, "Scheduler", snapshot->config_available &&
                capability_group_enabled(snapshot->enabled_cap_groups, "cap_scheduler") ? "Idle" : "Disabled");
#else
    add_service(services, "Scheduler", "Unavailable");
#endif
#if CONFIG_APP_CLAW_CAP_MEMORY && CONFIG_APP_CLAW_MEMORY_MODE_FULL
    add_service(services, "Memory", snapshot->config_available && snapshot->memory_enabled ? "Idle" : "Disabled");
#else
    add_service(services, "Memory", "Unavailable");
#endif
#if CONFIG_APP_CLAW_CAP_EVENT_ROUTER
    add_service(services, "Event Router", "Idle");
#else
    add_service(services, "Event Router", "Unavailable");
#endif
#if CONFIG_APP_CLAW_CAP_MCP_SERVER
    add_service(services, "MCP", "Idle");
#else
    add_service(services, "MCP", "Unavailable");
#endif
#if CONFIG_APP_CLAW_CAP_LUA
    add_service(services, "Lua Runtime", snapshot->config_available &&
                capability_group_enabled(snapshot->enabled_cap_groups, "cap_lua") ? "Idle" : "Disabled");
#else
    add_service(services, "Lua Runtime", "Unavailable");
#endif
    add_service(services, "Storage", snapshot->storage_available ? "Running" : "Unavailable");
    cJSON_AddItemToObject(root, "services", services);
}

static bool error_contains_secret(const char *error, const char *secret)
{
    return error && secret && secret[0] && strstr(error, secret) != NULL;
}

static esp_err_t send_service_unavailable(httpd_req_t *req, const char *message)
{
    httpd_resp_set_status(req, "503 Service Unavailable");
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, message);
}

static esp_err_t status_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    if (!s_status_lock || xSemaphoreTake(s_status_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        return send_service_unavailable(req, "Status snapshot is busy");
    }
    status_snapshot_t snapshot = s_status_snapshot;
    xSemaphoreGive(s_status_lock);
    if (!snapshot.sampled) return send_service_unavailable(req, "Status snapshot is initializing");

    http_server_ctx_t *ctx = http_server_ctx();
    cJSON *root = cJSON_CreateObject();
    cJSON *device = cJSON_CreateObject();
    cJSON *memory = cJSON_CreateObject();
    cJSON *internal = cJSON_CreateObject();
    cJSON *psram = cJSON_CreateObject();
    cJSON *processor = cJSON_CreateObject();
    cJSON *cpu_cores = cJSON_CreateArray();
    cJSON *storage = cJSON_CreateObject();
    cJSON *filesystem = cJSON_CreateObject();
    cJSON *partitions = cJSON_CreateArray();
    cJSON *network = cJSON_CreateObject();
    cJSON *llm = cJSON_CreateObject();
    cJSON *tokens = cJSON_CreateObject();
    cJSON *agent = cJSON_CreateObject();
    if (!root || !device || !memory || !internal || !psram || !processor || !cpu_cores ||
        !storage || !filesystem || !partitions || !network || !llm || !tokens || !agent) {
        cJSON_Delete(root); cJSON_Delete(device); cJSON_Delete(memory); cJSON_Delete(internal);
        cJSON_Delete(psram); cJSON_Delete(processor); cJSON_Delete(cpu_cores); cJSON_Delete(storage);
        cJSON_Delete(filesystem); cJSON_Delete(partitions); cJSON_Delete(network); cJSON_Delete(llm);
        cJSON_Delete(tokens); cJSON_Delete(agent);
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }

    http_server_json_add_string(root, "boot_id", ctx->boot_id);
    cJSON_AddBoolToObject(root, "wifi_connected", snapshot.wifi_available && snapshot.wifi.wifi_connected);
    json_add_string_or_null(root, "ip", snapshot.wifi_available && snapshot.wifi.wifi_connected ? snapshot.wifi.ip : NULL);
    cJSON_AddBoolToObject(root, "ap_active", snapshot.wifi_available && snapshot.wifi.ap_active);
    json_add_string_or_null(root, "ap_ssid", snapshot.wifi_available && snapshot.wifi.ap_active ? snapshot.wifi.ap_ssid : NULL);
    json_add_string_or_null(root, "ap_ip", snapshot.wifi_available && snapshot.wifi.ap_active ? snapshot.wifi.ap_ip : NULL);
    json_add_string_or_null(root, "wifi_mode", snapshot.wifi_available ? snapshot.wifi.wifi_mode : NULL);
    http_server_json_add_string(root, "storage_base_path", snapshot.storage_path);
    json_add_u64(root, "updated_uptime_ms", snapshot.captured_uptime_ms, snapshot.sampled);
    json_add_u64(root, "updated_unix_seconds", snapshot.system_time_unix, snapshot.system_time_valid);

    json_add_string_or_null(device, "board", snapshot.board);
    json_add_string_or_null(device, "soc", snapshot.soc);
    cJSON_AddNumberToObject(device, "chip_revision", snapshot.chip_revision);
    cJSON_AddNumberToObject(device, "cores", snapshot.cpu_cores);
    cJSON_AddNumberToObject(device, "cpu_frequency_mhz", snapshot.cpu_frequency_mhz);
    json_add_string_or_null(device, "firmware_version", snapshot.firmware_version);
    json_add_string_or_null(device, "git_version", snapshot.firmware_git_version);
    json_add_string_or_null(device, "git_commit", snapshot.firmware_git_commit);
    json_add_string_or_null(device, "build_date", snapshot.build_date);
    json_add_string_or_null(device, "idf_version", snapshot.idf_version);
    json_add_u64(device, "uptime_seconds", snapshot.uptime_seconds, snapshot.sampled);
    json_add_string_or_null(device, "reset_reason", snapshot.reset_reason);
    json_add_u64(device, "system_time_unix", (uint64_t)snapshot.system_time_unix, snapshot.system_time_valid);
    cJSON_AddStringToObject(device, "ntp_status", snapshot.ntp_synced ? "synced" :
                            snapshot.ntp_enabled ? "waiting" : "disabled");
    cJSON_AddItemToObject(root, "device", device);

    uint32_t internal_used = snapshot.internal_total > snapshot.internal_free ?
                             snapshot.internal_total - snapshot.internal_free : 0;
    cJSON_AddNumberToObject(internal, "total_bytes", snapshot.internal_total);
    cJSON_AddNumberToObject(internal, "used_bytes", internal_used);
    cJSON_AddNumberToObject(internal, "free_bytes", snapshot.internal_free);
    cJSON_AddNumberToObject(internal, "minimum_free_bytes", snapshot.internal_min_free);
    cJSON_AddNumberToObject(internal, "largest_free_block_bytes", snapshot.internal_largest_free);
    cJSON_AddNumberToObject(internal, "used_percent", snapshot.internal_total ?
                            (double)internal_used * 100.0 / snapshot.internal_total : 0.0);
    json_add_u64(internal, "fragmentation_percent",
                 snapshot.internal_free ? 100U - ((uint64_t)snapshot.internal_largest_free * 100U / snapshot.internal_free) : 0,
                 snapshot.internal_heap_available && snapshot.internal_free > 0);
    cJSON_AddBoolToObject(internal, "fragmentation_warning",
                          snapshot.internal_free > 0 && snapshot.internal_largest_free * 2U < snapshot.internal_free);
    cJSON_AddItemToObject(memory, "internal_ram", internal);

    cJSON_AddBoolToObject(psram, "available", snapshot.psram_available);
    json_add_u64(psram, "total_bytes", snapshot.psram_total, snapshot.psram_available);
    json_add_u64(psram, "used_bytes", snapshot.psram_total > snapshot.psram_free ? snapshot.psram_total - snapshot.psram_free : 0,
                 snapshot.psram_available);
    json_add_u64(psram, "free_bytes", snapshot.psram_free, snapshot.psram_available);
    json_add_u64(psram, "minimum_free_bytes", snapshot.psram_min_free, snapshot.psram_available);
    json_add_u64(psram, "largest_free_block_bytes", snapshot.psram_largest_free, snapshot.psram_available);
    json_add_u64(psram, "used_percent", snapshot.psram_total ?
                 (uint64_t)((uint64_t)(snapshot.psram_total - snapshot.psram_free) * 100U / snapshot.psram_total) : 0,
                 snapshot.psram_available);
    json_add_u64(psram, "fragmentation_percent",
                 snapshot.psram_free ? 100U - ((uint64_t)snapshot.psram_largest_free * 100U / snapshot.psram_free) : 0,
                 snapshot.psram_available && snapshot.psram_free > 0);
    cJSON_AddBoolToObject(psram, "fragmentation_warning",
                          snapshot.psram_available && snapshot.psram_free > 0 &&
                          snapshot.psram_largest_free * 2U < snapshot.psram_free);
    cJSON_AddItemToObject(memory, "psram", psram);
    cJSON_AddItemToObject(root, "memory", memory);

    cJSON_AddNumberToObject(processor, "frequency_mhz", snapshot.cpu_frequency_mhz);
    cJSON_AddNumberToObject(processor, "task_count", snapshot.task_count);
    if (snapshot.temperature_available) cJSON_AddNumberToObject(processor, "temperature_celsius", snapshot.temperature_celsius);
    else cJSON_AddNullToObject(processor, "temperature_celsius");
    for (uint8_t core = 0; core < snapshot.cpu_cores; core++) {
        if (snapshot.cpu_load_available) cJSON_AddItemToArray(cpu_cores, cJSON_CreateNumber(snapshot.cpu_load_percent[core]));
        else cJSON_AddItemToArray(cpu_cores, cJSON_CreateNull());
    }
    cJSON_AddItemToObject(processor, "core_load_percent", cpu_cores);
    uint64_t cpu_load_total = 0;
    for (uint8_t i = 0; i < snapshot.cpu_cores; i++) cpu_load_total += snapshot.cpu_load_percent[i];
    json_add_u64(processor, "load_percent",
                 snapshot.cpu_cores ? cpu_load_total / snapshot.cpu_cores : 0,
                 snapshot.cpu_load_available && snapshot.cpu_cores > 0);
    cJSON_AddItemToObject(root, "processor", processor);

    json_add_u64(storage, "flash_total_bytes", snapshot.flash_size, snapshot.flash_size_available);
    json_add_u64(storage, "app_partition_bytes", snapshot.app_partition_size, snapshot.app_partition_available);
    json_add_string_or_null(storage, "app_partition_label", snapshot.app_partition_label);
    cJSON_AddStringToObject(filesystem, "type", "FATFS");
    json_add_string_or_null(filesystem, "path", snapshot.storage_path);
    cJSON_AddBoolToObject(filesystem, "mounted", snapshot.storage_available);
    json_add_u64(filesystem, "total_bytes", snapshot.storage_total, snapshot.storage_available);
    json_add_u64(filesystem, "used_bytes", snapshot.storage_total - snapshot.storage_free, snapshot.storage_available);
    json_add_u64(filesystem, "free_bytes", snapshot.storage_free, snapshot.storage_available);
    json_add_u64(filesystem, "agent_memory_files_bytes", snapshot.memory_files_bytes, snapshot.memory_files_available);
    json_add_u64(filesystem, "conversation_history_bytes", snapshot.history_files_bytes, snapshot.history_files_available);
    cJSON_AddItemToObject(storage, "filesystem", filesystem);
    for (size_t i = 0; i < snapshot.partition_count; i++) {
        const status_partition_t *source = &snapshot.partitions[i];
        cJSON *item = cJSON_CreateObject();
        if (!item) continue;
        cJSON_AddStringToObject(item, "label", source->label);
        cJSON_AddNumberToObject(item, "type", source->type);
        cJSON_AddNumberToObject(item, "subtype", source->subtype);
        cJSON_AddNumberToObject(item, "size_bytes", source->size);
        json_add_u64(item, "used_bytes", source->used, source->used_available);
        cJSON_AddItemToArray(partitions, item);
    }
    cJSON_AddItemToObject(storage, "partitions", partitions);
    cJSON_AddItemToObject(root, "storage", storage);

    cJSON_AddBoolToObject(network, "wifi_connected", snapshot.wifi_available && snapshot.wifi.wifi_connected);
    json_add_string_or_null(network, "ssid", snapshot.wifi_available && snapshot.wifi.wifi_connected ? snapshot.wifi.sta_ssid : NULL);
    json_add_string_or_null(network, "ip", snapshot.wifi_available && snapshot.wifi.wifi_connected ? snapshot.wifi.ip : NULL);
    json_add_string_or_null(network, "mac", snapshot.wifi_available ? snapshot.wifi.sta_mac : NULL);
    json_add_string_or_null(network, "gateway", snapshot.wifi_available ? snapshot.wifi.gateway : NULL);
    json_add_string_or_null(network, "dns", snapshot.wifi_available ? snapshot.wifi.dns : NULL);
    json_add_string_or_null(network, "netmask", snapshot.wifi_available ? snapshot.wifi.netmask : NULL);
    if (snapshot.wifi_available && snapshot.wifi.rssi_dbm != INT32_MIN) {
        cJSON_AddNumberToObject(network, "rssi_dbm", snapshot.wifi.rssi_dbm);
        int32_t quality = (snapshot.wifi.rssi_dbm + 100) * 2;
        if (quality < 0) quality = 0;
        if (quality > 100) quality = 100;
        cJSON_AddNumberToObject(network, "signal_quality_percent", quality);
    } else {
        cJSON_AddNullToObject(network, "rssi_dbm");
        cJSON_AddNullToObject(network, "signal_quality_percent");
    }
    if (snapshot.wifi_available && snapshot.wifi.channel >= 0) cJSON_AddNumberToObject(network, "channel", snapshot.wifi.channel);
    else cJSON_AddNullToObject(network, "channel");
    json_add_string_or_null(network, "band", snapshot.wifi_available ? snapshot.wifi.wifi_band : NULL);
    json_add_string_or_null(network, "standard", snapshot.wifi_available ? snapshot.wifi.wifi_standard : NULL);
    json_add_u64(network, "reconnect_count", snapshot.wifi.reconnect_count, snapshot.wifi_available);
    cJSON_AddNullToObject(network, "internet_connected");
    cJSON_AddBoolToObject(network, "ap_active", snapshot.wifi_available && snapshot.wifi.ap_active);
    if (snapshot.wifi_available && snapshot.wifi.ap_active) {
        json_add_string_or_null(network, "ap_ssid", snapshot.wifi.ap_ssid);
        json_add_string_or_null(network, "ap_ip", snapshot.wifi.ap_ip);
    }
    cJSON_AddItemToObject(root, "network", network);

    json_add_string_or_null(llm, "provider", snapshot.config_available ? snapshot.llm_provider : NULL);
    json_add_string_or_null(llm, "model", snapshot.config_available ? snapshot.llm_model : NULL);
    json_add_string_or_null(llm, "backend_type", snapshot.config_available ? snapshot.llm_backend : NULL);
    cJSON_AddBoolToObject(llm, "supports_tools", snapshot.config_available && snapshot.llm_supports_tools);
    cJSON_AddBoolToObject(llm, "supports_vision", snapshot.config_available && snapshot.llm_supports_vision);
    const char *request_status = !snapshot.config_available ? "unavailable" :
                                 !snapshot.llm.has_request ? "never" :
                                 snapshot.llm.last_success ? "success" : "error";
    cJSON_AddStringToObject(llm, "last_request_status", request_status);
    json_add_u64(llm, "last_success_unix_seconds", snapshot.llm.last_success_unix_seconds,
                 snapshot.llm.last_success_unix_seconds > 0);
    json_add_u64(llm, "last_duration_ms", snapshot.llm.has_request ? snapshot.llm.last_duration_ms : 0,
                 snapshot.llm.has_request);
    json_add_u64(llm, "average_duration_ms", snapshot.llm.average_duration_ms,
                 snapshot.llm.success_count > 0);
    json_add_u64(llm, "success_count", snapshot.llm.success_count, snapshot.config_available);
    json_add_u64(llm, "failure_count", snapshot.llm.failure_count, snapshot.config_available);
    if (snapshot.llm_last_error[0]) cJSON_AddStringToObject(llm, "last_error", snapshot.llm_last_error);
    else cJSON_AddNullToObject(llm, "last_error");
    json_add_u64(tokens, "input_total", snapshot.llm.input_tokens_total, snapshot.config_available);
    json_add_u64(tokens, "output_total", snapshot.llm.output_tokens_total, snapshot.config_available);
    json_add_u64(tokens, "reasoning_total", snapshot.llm.reasoning_tokens_total, snapshot.config_available);
    json_add_u64(tokens, "total", snapshot.llm.all_tokens_total, snapshot.config_available);
    json_add_u64(tokens, "last_input", snapshot.llm.last_prompt_tokens, snapshot.llm.last_tokens_available);
    json_add_u64(tokens, "last_output", snapshot.llm.last_completion_tokens, snapshot.llm.last_tokens_available);
    json_add_u64(tokens, "last_reasoning", snapshot.llm.last_reasoning_tokens, snapshot.llm.last_tokens_available);
    cJSON_AddItemToObject(llm, "tokens", tokens);
    cJSON_AddItemToObject(root, "llm", llm);

    cJSON_AddStringToObject(agent, "state", !snapshot.core_available ? "Unavailable" :
                            snapshot.core.last_run_failed && snapshot.core.phase == CLAW_CORE_AGENT_LOOP_PHASE_IDLE ? "Error" :
                            snapshot.core.phase == CLAW_CORE_AGENT_LOOP_PHASE_IDLE ? "Idle" :
                            snapshot.core.phase == CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP ? "Waiting for LLM" :
                            snapshot.core.phase == CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL ? "Executing Tool" : "Processing");
    json_add_u64(agent, "active_sessions", snapshot.core.active_sessions, snapshot.core_available);
    uint64_t processed_messages = snapshot.core.successful_runs;
    if (UINT64_MAX - processed_messages < snapshot.core.failed_runs) processed_messages = UINT64_MAX;
    else processed_messages += snapshot.core.failed_runs;
    json_add_u64(agent, "messages_processed", processed_messages, snapshot.core_available);
    json_add_u64(agent, "tool_calls", snapshot.core.tool_calls, snapshot.core_available);
    json_add_u64(agent, "successful_operations", snapshot.core.successful_runs, snapshot.core_available);
    json_add_u64(agent, "failed_operations", snapshot.core.failed_runs, snapshot.core_available);
    json_add_u64(agent, "registered_tools", snapshot.tool_count, snapshot.tool_count_available);
    json_add_u64(agent, "registered_skills", snapshot.skill_count, snapshot.skill_count_available);
    json_add_u64(agent, "queue_size", snapshot.core.queue_depth, snapshot.core_available);
    json_add_u64(agent, "scheduled_tasks", snapshot.scheduled_task_count, snapshot.scheduled_task_count_available);
#if CONFIG_APP_CLAW_CAP_MEMORY && CONFIG_APP_CLAW_MEMORY_MODE_FULL
    cJSON_AddStringToObject(agent, "memory_status", snapshot.config_available && snapshot.memory_enabled ? "Idle" : "Disabled");
#else
    cJSON_AddStringToObject(agent, "memory_status", "Unavailable");
#endif
    cJSON_AddItemToObject(root, "agent", agent);

    add_services(root, &snapshot);
    return http_server_send_json_response(req, root);
}

static esp_err_t restart_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    http_server_ctx_t *ctx = http_server_ctx();
    esp_err_t err = ctx->services.restart_device ? ctx->services.restart_device() : ESP_ERR_NOT_SUPPORTED;
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to restart device");
    }

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddBoolToObject(root, "ok", true);
    http_server_json_add_string(root, "message", "device restart scheduled");
    return http_server_send_json_response(req, root);
}

esp_err_t http_server_register_status_routes(httpd_handle_t server)
{
    const httpd_uri_t handlers[] = {
        { .uri = "/api/status", .method = HTTP_GET, .handler = status_handler },
        { .uri = "/api/restart", .method = HTTP_POST, .handler = restart_handler },
    };

    for (size_t i = 0; i < sizeof(handlers) / sizeof(handlers[0]); i++) {
        esp_err_t err = httpd_register_uri_handler(server, &handlers[i]);
        if (err != ESP_OK) return err;
    }
    if (!s_status_lock) s_status_lock = xSemaphoreCreateMutex();
    if (!s_status_lock) return ESP_ERR_NO_MEM;
    if (!s_status_task) {
        if (!s_status_config) {
            s_status_config = heap_caps_calloc(1,
                                               sizeof(*s_status_config),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!s_status_config) {
                s_status_config = heap_caps_calloc(1,
                                                   sizeof(*s_status_config),
                                                   MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            }
        }
        BaseType_t created = xTaskCreate(status_snapshot_task,
                                         "status_snapshot",
                                         STATUS_TASK_STACK_SIZE,
                                         NULL,
                                         STATUS_TASK_PRIORITY,
                                         &s_status_task);
        if (created != pdPASS) return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
