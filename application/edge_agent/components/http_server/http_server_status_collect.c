/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_status_priv.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include "app_claw.h"
#include "claw_cap.h"
#include "claw_skill.h"
#include "claw_version.h"
#include "esp_app_format.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_private/esp_clk.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "http_server_secrets.h"
#include "nvs.h"
#include "apps/esp_sntp.h"
#include "freertos/task.h"
#include "soc/soc_caps.h"
#if SOC_TEMP_SENSOR_SUPPORTED
#include "driver/temperature_sensor.h"
#endif
#if CONFIG_APP_CLAW_CAP_SCHEDULER
#include "cap_scheduler.h"
#endif

static const char *TAG = "status";

/* Fixed mount point of the read-only FATFS image (see the partition table). */
#define STATUS_SYSTEM_MOUNT_POINT "/system"
#define STATUS_STORAGE_MOUNT_POINT "/fatfs"
/* Idle task names are "IDLE" (single core) and "IDLE<core>" (multi core). */
#define STATUS_IDLE_TASK_NAME_PREFIX "IDLE"
#define STATUS_IDLE_TASK_NAME_PREFIX_LEN 4
#define STATUS_REDACTED_ERROR_TEXT \
    "Provider error details redacted because they contained a credential."
#define STATUS_TRUNCATED_ERROR_MARKER "..."

typedef struct {
    UBaseType_t task_number;
    uint32_t counter;
} status_task_prev_t;

static SemaphoreHandle_t s_snapshot_lock;
static SemaphoreHandle_t s_task_stats_lock;
static SemaphoreHandle_t s_task_list_lock;
static TaskHandle_t s_collector_task;
static app_config_t *s_config;
static status_snapshot_t s_snapshot;

/* Bounded background filesystem scan, refreshed at most once per minute. */
static uint64_t s_last_file_scan_ms;
static bool s_memory_scan_available;
static uint64_t s_memory_file_bytes;
static bool s_history_scan_available;
static uint64_t s_history_file_bytes;

/* Idle counters for the per-core CPU load. ulRunTimeCounter is a 32 bit microsecond
 * counter fed by esp_timer, so it wraps every ~71 minutes and every delta must be
 * computed in 32 bit arithmetic against a delta of esp_timer_get_time(). */
static TaskStatus_t s_task_stats[STATUS_TASK_MAX];
static uint32_t s_idle_counter[STATUS_MAX_CORES];
static bool s_idle_core_found[STATUS_MAX_CORES];
static int64_t s_idle_sample_us;
static bool s_idle_sample_valid;

/* Detailed task list cache. Refreshed by requests, at most once per
 * STATUS_TASK_LIST_MIN_INTERVAL_MS, and never allocated per request. */
static status_task_entry_t s_task_cache[STATUS_TASK_MAX];
static size_t s_task_cache_count;
static uint64_t s_task_cache_ms;
static bool s_task_cache_valid;
static status_task_prev_t s_task_prev[STATUS_TASK_MAX];
static size_t s_task_prev_count;
static int64_t s_task_prev_us;
static bool s_task_prev_valid;

/* The running image size is read and verified once per boot. */
static bool s_image_probe_done;
static bool s_image_size_available;
static uint32_t s_image_size_bytes;
static char s_image_version[STATUS_IMAGE_VERSION_LEN];

/* The partition pointers are immutable for the lifetime of the running app.
 * Only the existing collector task accesses these caches. */
static bool s_alternate_selected;
static const esp_partition_t *s_alternate_partition;
static status_ota_image_t s_alternate_ota;
static bool s_nvs_sampled;
static uint64_t s_nvs_sample_ms;
static status_nvs_usage_t s_nvs_usage;

/* SNTP does not expose a last-sync timestamp. sntp_get_sync_status() also consumes
 * the COMPLETED flag (lwIP resets it on read), so the observation is latched in RAM. */
static bool s_ntp_sync_latched;
static int64_t s_ntp_last_sync_unix;

#if SOC_TEMP_SENSOR_SUPPORTED
static temperature_sensor_handle_t s_temperature_sensor;
static bool s_temperature_init_attempted;
#endif

static void collect_snapshot(status_snapshot_t *snapshot);

uint64_t http_server_status_uptime_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

bool http_server_status_percent_permille(uint64_t used, uint64_t total, uint32_t *out_permille)
{
    double scaled;
    uint64_t permille;

    if (!out_permille || total == 0) return false;
    if (used > total) used = total;
    /* round(used / total * 1000) with half-up rounding; no libm dependency. */
    scaled = (double)used * 1000.0 / (double)total;
    permille = (uint64_t)(scaled + 0.5);
    if (permille > 1000) permille = 1000;
    *out_permille = (uint32_t)permille;
    return true;
}

bool http_server_status_percent(uint64_t used, uint64_t total, double *out_percent)
{
    uint32_t permille = 0;

    if (!out_percent) return false;
    if (!http_server_status_percent_permille(used, total, &permille)) return false;
    *out_percent = (double)permille / 10.0;
    return true;
}

bool http_server_status_capability_group_enabled(const char *groups, const char *wanted)
{
    char copy[APP_CONFIG_STR_LEN];
    char *saveptr = NULL;

    if (!groups || !groups[0]) return true;
    if (!wanted || !wanted[0]) return false;
    strlcpy(copy, groups, sizeof(copy));
    for (char *token = strtok_r(copy, ",; ", &saveptr); token;
         token = strtok_r(NULL, ",; ", &saveptr)) {
        if (strcmp(token, wanted) == 0) return true;
    }
    return false;
}

static uint32_t size_to_u32(size_t value)
{
    return value > UINT32_MAX ? UINT32_MAX : (uint32_t)value;
}

static bool config_bool_enabled(const char *value)
{
    return value && (strcmp(value, "true") == 0 || strcmp(value, "1") == 0);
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

static bool text_contains(const char *text, const char *needle)
{
    return text && needle && needle[0] && strstr(text, needle) != NULL;
}

/* Redact any diagnostic text that contains one of the configured credentials.
 * The field list is shared with config GET/POST so a newly added secret cannot
 * be masked on one path while leaking through status diagnostics. */
static bool text_contains_configured_secret(const char *text, const app_config_t *config)
{
    if (!text || !config) return false;
#define CHECK_CONFIG_SECRET(field) \
    if (text_contains(text, config->field)) return true;
    HTTP_SERVER_SECRET_CONFIG_FIELDS(CHECK_CONFIG_SECRET)
#undef CHECK_CONFIG_SECRET
    return false;
}

/* Detect "scheme://user:password@host" fragments without allocating. */
static bool text_contains_credential_url(const char *text)
{
    const char *scheme;

    if (!text) return false;
    scheme = strstr(text, "://");
    while (scheme) {
        const char *at = strchr(scheme + 3, '@');
        const char *slash = strchr(scheme + 3, '/');
        if (at && (!slash || at < slash)) return true;
        scheme = strstr(scheme + 3, "://");
    }
    return false;
}

/* Copy a provider error, marking a truncation so a clipped text never looks complete. */
static void copy_error_text(char *destination, size_t destination_size, const char *source)
{
    size_t source_len;
    size_t marker_len;
    size_t keep;

    if (!destination || destination_size == 0) return;
    destination[0] = '\0';
    if (!source || !source[0]) return;
    source_len = strlen(source);
    marker_len = strlen(STATUS_TRUNCATED_ERROR_MARKER);
    if (source_len < destination_size) {
        memcpy(destination, source, source_len + 1);
        return;
    }
    keep = destination_size - 1;
    if (keep > marker_len) {
        keep -= marker_len;
        memcpy(destination, source, keep);
        memcpy(destination + keep, STATUS_TRUNCATED_ERROR_MARKER, marker_len + 1);
    } else {
        memcpy(destination, source, keep);
        destination[keep] = '\0';
    }
}

static bool url_split_host_path(const char *url,
                                char *host,
                                size_t host_size,
                                char *path,
                                size_t path_size)
{
    const char *start = url;
    const char *host_end;
    const char *colon;
    const char *scheme;
    size_t host_len;

    if (!url || !url[0] || !host || host_size == 0 || !path || path_size == 0) return false;
    scheme = strstr(url, "://");
    if (scheme) start = scheme + 3;
    while (*start == '/') start++;
    host_end = start;
    while (*host_end && *host_end != '/' && *host_end != '?' && *host_end != '#') host_end++;
    colon = memchr(start, ':', (size_t)(host_end - start));
    host_len = colon ? (size_t)(colon - start) : (size_t)(host_end - start);
    if (host_len == 0 || host_len >= host_size) return false;
    memcpy(host, start, host_len);
    host[host_len] = '\0';
    if (*host_end == '/') strlcpy(path, host_end, path_size);
    else path[0] = '\0';
    return true;
}

/* Derive the provider identity from the configured base URL and endpoint mechanism.
 * Endpoint providers such as "static" describe the transport, they are not providers. */
static void resolve_provider_identity(const char *endpoint_provider,
                                      const char *base_url,
                                      char *out_id,
                                      size_t id_size,
                                      char *out_label,
                                      size_t label_size)
{
    char host[64];
    char path[96];

    if (out_label && label_size) out_label[0] = '\0';
    if (!out_id || id_size == 0) return;
    if (endpoint_provider && endpoint_provider[0] &&
        strcasecmp(endpoint_provider, "static") != 0) {
        strlcpy(out_id, "custom", id_size);
        if (out_label && label_size) strlcpy(out_label, "Custom", label_size);
        return;
    }
    if (!base_url || !base_url[0]) {
        strlcpy(out_id, "unknown", id_size);
        return;
    }
    if (!url_split_host_path(base_url, host, sizeof(host), path, sizeof(path))) {
        strlcpy(out_id, "custom", id_size);
        if (out_label && label_size) strlcpy(out_label, "Custom", label_size);
        return;
    }
    if (strcasecmp(host, "opencode.ai") == 0 && strstr(path, "/inference/go") != NULL) {
        strlcpy(out_id, "opencode_go", id_size);
        if (out_label && label_size) strlcpy(out_label, "OpenCode Go", label_size);
    } else if (strcasecmp(host, "openrouter.ai") == 0) {
        strlcpy(out_id, "openrouter", id_size);
        if (out_label && label_size) strlcpy(out_label, "OpenRouter", label_size);
    } else if (strcasecmp(host, "api.openai.com") == 0) {
        strlcpy(out_id, "openai", id_size);
        if (out_label && label_size) strlcpy(out_label, "OpenAI", label_size);
    } else {
        strlcpy(out_id, "custom", id_size);
        if (out_label && label_size) strlcpy(out_label, "Custom", label_size);
    }
}

static void build_build_id(status_snapshot_t *snapshot)
{
    size_t version_len;
    size_t suffix_len = strlen(STATUS_GIT_DIRTY_SUFFIX);

    snapshot->build_id[0] = '\0';
    if (!snapshot->firmware_git_version[0]) return;
    strlcpy(snapshot->build_id, snapshot->firmware_git_version, sizeof(snapshot->build_id));
    if (!snapshot->git_dirty) return;
    version_len = strlen(snapshot->build_id);
    if (version_len >= suffix_len &&
        strcmp(snapshot->build_id + version_len - suffix_len, STATUS_GIT_DIRTY_SUFFIX) == 0) {
        return;
    }
    strlcat(snapshot->build_id, STATUS_GIT_DIRTY_SUFFIX, sizeof(snapshot->build_id));
}

static bool scan_directory_bytes(const char *path,
                                 unsigned depth,
                                 size_t *budget,
                                 uint64_t *out_bytes)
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
            if (depth == 0 || !scan_directory_bytes(child, depth - 1, budget, out_bytes)) {
                complete = false;
            }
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
    uint64_t now_ms = http_server_status_uptime_ms();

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
                                  scan_directory_bytes(memory_path, STATUS_FILE_SCAN_DEPTH,
                                                       &memory_budget, &memory_bytes);
        s_history_scan_available = sessions_written > 0 && (size_t)sessions_written < sizeof(sessions_path) &&
                                   scan_directory_bytes(sessions_path, STATUS_FILE_SCAN_DEPTH,
                                                        &sessions_budget, &history_bytes);
        s_memory_file_bytes = memory_bytes;
        s_history_file_bytes = history_bytes;
        s_last_file_scan_ms = now_ms;
    }
    /* An incomplete scan is not published as a value, it stays null in the JSON. */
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

/* The idle task is named "IDLE" on a single core build and "IDLE0"/"IDLE1" on a
 * multi core build (the kernel appends the core number). */
static uint8_t idle_task_core(const char *name)
{
    size_t name_len;

    if (!name) return STATUS_MAX_CORES;
    name_len = strlen(name);
    if (name_len < STATUS_IDLE_TASK_NAME_PREFIX_LEN ||
        strncmp(name, STATUS_IDLE_TASK_NAME_PREFIX, STATUS_IDLE_TASK_NAME_PREFIX_LEN) != 0) {
        return STATUS_MAX_CORES;
    }
    if (name_len == STATUS_IDLE_TASK_NAME_PREFIX_LEN) return 0;
    if (name_len == STATUS_IDLE_TASK_NAME_PREFIX_LEN + 1 &&
        name[STATUS_IDLE_TASK_NAME_PREFIX_LEN] >= '0' &&
        name[STATUS_IDLE_TASK_NAME_PREFIX_LEN] <= '9') {
        return (uint8_t)(name[STATUS_IDLE_TASK_NAME_PREFIX_LEN] - '0');
    }
    return STATUS_MAX_CORES;
}

static void collect_cpu_load(status_snapshot_t *snapshot)
{
    bool found[STATUS_MAX_CORES] = {false};
    uint32_t counter[STATUS_MAX_CORES] = {0};
    int64_t now_us;
    int64_t elapsed_us;
    uint32_t permille_sum = 0;
    uint32_t permille_count = 0;

    snapshot->task_count = (uint32_t)uxTaskGetNumberOfTasks();
    snapshot->cpu_load_available = false;
    snapshot->cpu_load_average_available = false;
    memset(snapshot->cpu_load_core_valid, 0, sizeof(snapshot->cpu_load_core_valid));
    memset(snapshot->cpu_load_permille, 0, sizeof(snapshot->cpu_load_permille));

#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    if (!s_task_stats_lock ||
        xSemaphoreTake(s_task_stats_lock, pdMS_TO_TICKS(STATUS_LOCK_TIMEOUT_MS)) != pdTRUE) {
        return;
    }
    UBaseType_t task_count = uxTaskGetSystemState(s_task_stats, STATUS_TASK_MAX, NULL);
    now_us = esp_timer_get_time();
    for (UBaseType_t i = 0; i < task_count && i < STATUS_TASK_MAX; i++) {
        uint8_t core = idle_task_core(s_task_stats[i].pcTaskName);
        if (core >= STATUS_MAX_CORES || core >= snapshot->cpu_cores) continue;
        counter[core] = (uint32_t)s_task_stats[i].ulRunTimeCounter;
        found[core] = true;
    }
    xSemaphoreGive(s_task_stats_lock);

    if (!s_idle_sample_valid) {
        memcpy(s_idle_counter, counter, sizeof(counter));
        memcpy(s_idle_core_found, found, sizeof(found));
        s_idle_sample_us = now_us;
        s_idle_sample_valid = true;
        return;
    }

    elapsed_us = now_us - s_idle_sample_us;
    if (elapsed_us <= 0) {
        memcpy(s_idle_counter, counter, sizeof(counter));
        memcpy(s_idle_core_found, found, sizeof(found));
        s_idle_sample_us = now_us;
        return;
    }

    for (uint8_t core = 0; core < snapshot->cpu_cores && core < STATUS_MAX_CORES; core++) {
        uint32_t idle_delta;
        uint32_t permille = 0;

        /* Publish a value only for a core whose idle task was really found in both
         * samples; a missing core stays null and does not contribute to the average. */
        if (!found[core] || !s_idle_core_found[core]) continue;
        idle_delta = (uint32_t)(counter[core] - s_idle_counter[core]);
        if ((uint64_t)idle_delta > (uint64_t)elapsed_us) continue;
        if (!http_server_status_percent_permille((uint64_t)elapsed_us - (uint64_t)idle_delta,
                                                 (uint64_t)elapsed_us, &permille)) {
            continue;
        }
        snapshot->cpu_load_permille[core] = permille;
        snapshot->cpu_load_core_valid[core] = true;
        permille_sum += permille;
        permille_count++;
    }
    memcpy(s_idle_counter, counter, sizeof(counter));
    memcpy(s_idle_core_found, found, sizeof(found));
    s_idle_sample_us = now_us;
    if (permille_count > 0) {
        snapshot->cpu_load_available = true;
        snapshot->cpu_load_average_available = true;
        snapshot->cpu_load_average_permille =
            (uint32_t)((permille_sum + permille_count / 2U) / permille_count);
    }
#else
    (void)found;
    (void)counter;
    (void)now_us;
    (void)elapsed_us;
    (void)permille_sum;
    (void)permille_count;
#endif
}

static uint32_t stack_high_water_mark_bytes(const TaskStatus_t *task)
{
    size_t bytes = (size_t)task->usStackHighWaterMark * sizeof(StackType_t);
    return size_to_u32(bytes);
}

static void task_affinity_name(const TaskStatus_t *task, char *out, size_t out_size)
{
    if (!out || out_size == 0) return;
    out[0] = '\0';
#if CONFIG_FREERTOS_SMP && (CONFIG_FREERTOS_NUMBER_OF_CORES > 1)
    UBaseType_t mask = task->uxCoreAffinityMask;
    bool core0 = (mask & 0x1U) != 0;
    bool core1 = (mask & 0x2U) != 0;

    if (core0 && core1) strlcpy(out, "both", out_size);
    else if (core0) strlcpy(out, "CPU0", out_size);
    else if (core1) strlcpy(out, "CPU1", out_size);
#elif defined(CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID)
    if (task->xCoreID == tskNO_AFFINITY) {
        strlcpy(out, "both", out_size);
    } else if (task->xCoreID >= 0) {
        strlcpy(out, task->xCoreID == 0 ? "CPU0" : "CPU1", out_size);
    }
#else
    (void)task;
#endif
}

static const status_task_prev_t *task_prev_find(UBaseType_t task_number)
{
    for (size_t i = 0; i < s_task_prev_count; i++) {
        if (s_task_prev[i].task_number == task_number) return &s_task_prev[i];
    }
    return NULL;
}

/* Refresh the cached detailed task list. Called with the task list lock held. */
static void task_list_refresh(void)
{
    UBaseType_t task_count = 0;
    UBaseType_t used;
    int64_t now_us = esp_timer_get_time();
    int64_t elapsed_us = s_task_prev_valid ? now_us - s_task_prev_us : 0;
    size_t out_count = 0;

    s_task_cache_count = 0;
    if (!s_task_stats_lock ||
        xSemaphoreTake(s_task_stats_lock, pdMS_TO_TICKS(STATUS_LOCK_TIMEOUT_MS)) != pdTRUE) {
        return;
    }
    task_count = uxTaskGetSystemState(s_task_stats, STATUS_TASK_MAX, NULL);
    used = task_count > STATUS_TASK_MAX ? STATUS_TASK_MAX : task_count;
    for (UBaseType_t i = 0; i < used; i++) {
        const TaskStatus_t *task = &s_task_stats[i];
        status_task_entry_t *entry = &s_task_cache[out_count];
        uint32_t permille = 0;

        /* A task can be deleted between the kernel walk and this loop; its name
         * pointer would then be unusable, so skip nameless entries. */
        if (!task->pcTaskName || !task->pcTaskName[0]) continue;
        memset(entry, 0, sizeof(*entry));
        strlcpy(entry->name, task->pcTaskName, sizeof(entry->name));
        entry->priority = (uint16_t)task->uxCurrentPriority;
        task_affinity_name(task, entry->affinity, sizeof(entry->affinity));
        entry->stack_high_water_mark_bytes = stack_high_water_mark_bytes(task);
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
        {
            const status_task_prev_t *prev =
                s_task_prev_valid ? task_prev_find(task->xTaskNumber) : NULL;
            if (prev && elapsed_us > 0) {
                uint32_t delta = (uint32_t)((uint32_t)task->ulRunTimeCounter - prev->counter);
                if ((uint64_t)delta <= (uint64_t)elapsed_us &&
                    http_server_status_percent_permille((uint64_t)elapsed_us - (uint64_t)delta,
                                                        (uint64_t)elapsed_us, &permille)) {
                    entry->run_time_available = true;
                    entry->run_time_permille = permille;
                }
            }
        }
#endif
        out_count++;
    }

    /* Remember this sample as the baseline for the next refresh. */
    s_task_prev_count = 0;
    for (UBaseType_t i = 0; i < used && s_task_prev_count < STATUS_TASK_MAX; i++) {
        if (!s_task_stats[i].pcTaskName || !s_task_stats[i].pcTaskName[0]) continue;
        s_task_prev[s_task_prev_count].task_number = s_task_stats[i].xTaskNumber;
        s_task_prev[s_task_prev_count].counter = (uint32_t)s_task_stats[i].ulRunTimeCounter;
        s_task_prev_count++;
    }
    s_task_prev_us = now_us;
    s_task_prev_valid = s_task_prev_count > 0;
    xSemaphoreGive(s_task_stats_lock);

    s_task_cache_count = out_count;
}

bool http_server_status_task_list_acquire(const status_task_entry_t **out_entries, size_t *out_count)
{
    if (!out_entries || !out_count) return false;
    *out_entries = NULL;
    *out_count = 0;
    if (!s_task_list_lock) return false;
    if (xSemaphoreTake(s_task_list_lock, pdMS_TO_TICKS(STATUS_LOCK_TIMEOUT_MS)) != pdTRUE) {
        return false;
    }
    uint64_t now_ms = http_server_status_uptime_ms();
    if (!s_task_cache_valid || now_ms - s_task_cache_ms >= STATUS_TASK_LIST_MIN_INTERVAL_MS) {
        task_list_refresh();
        s_task_cache_ms = now_ms;
        s_task_cache_valid = true;
    }
    *out_entries = s_task_cache;
    *out_count = s_task_cache_count;
    return true;
}

void http_server_status_task_list_release(void)
{
    if (s_task_list_lock) xSemaphoreGive(s_task_list_lock);
}

static void collect_llm_error(status_snapshot_t *snapshot, const app_config_t *config)
{
    char error[STATUS_ERROR_TEXT_LEN];

    snapshot->llm_last_error[0] = '\0';
    if (!snapshot->config_available || !snapshot->llm_production_available || !config) return;
    /* Work on a bounded copy so a provider buffer without a terminator can never
     * make the redaction or the truncation read past its own field. */
    memcpy(error, snapshot->llm_production.last_error, sizeof(error) - 1);
    error[sizeof(error) - 1] = '\0';
    if (!error[0]) return;
    if (text_contains_credential_url(error) ||
        text_contains_configured_secret(error, config) ||
        text_contains(error, config->llm_base_url)) {
        strlcpy(snapshot->llm_last_error, STATUS_REDACTED_ERROR_TEXT, sizeof(snapshot->llm_last_error));
        return;
    }
    /* Provider errors are truncated and the truncation is marked. */
    copy_error_text(snapshot->llm_last_error, sizeof(snapshot->llm_last_error), error);
}

/* Reset the in-RAM copy of the configuration so secrets do not stay resident. */
static void clear_config(app_config_t *config)
{
    if (config) memset(config, 0, sizeof(*config));
}

static void collect_config(status_snapshot_t *snapshot, app_config_t *config)
{
    http_server_ctx_t *ctx = http_server_ctx();

    if (!config) return;
    clear_config(config);
    snapshot->config_available = ctx->services.load_config &&
                                 ctx->services.load_config(config) == ESP_OK;
    if (!snapshot->config_available) {
        strlcpy(snapshot->provider_identity, "unknown", sizeof(snapshot->provider_identity));
        return;
    }
    strlcpy(snapshot->endpoint_provider, config->llm_endpoint_provider,
            sizeof(snapshot->endpoint_provider));
    strlcpy(snapshot->llm_model, config->llm_model, sizeof(snapshot->llm_model));
    strlcpy(snapshot->llm_backend, config->llm_backend_type, sizeof(snapshot->llm_backend));
    snapshot->llm_supports_tools = config_bool_enabled(config->llm_supports_tools);
    snapshot->llm_supports_vision = config_bool_enabled(config->llm_supports_vision);
    snapshot->telegram_configured = config->tg_bot_token[0] && config->tg_admin_user_id[0];
    snapshot->telegram_enabled =
        http_server_status_capability_group_enabled(config->enabled_cap_groups, "cap_im_tg");
    snapshot->webim_enabled =
        http_server_status_capability_group_enabled(config->enabled_cap_groups, "cap_im_local");
#if CONFIG_APP_CLAW_CAP_MEMORY && CONFIG_APP_CLAW_MEMORY_MODE_FULL
    snapshot->memory_enabled =
        http_server_status_capability_group_enabled(config->enabled_cap_groups, "claw_memory");
#endif
    snapshot->web_search_configured = config->search_provider[0] &&
                                      (config->search_brave_key[0] || config->search_tavily_key[0]);
    strlcpy(snapshot->enabled_cap_groups, config->enabled_cap_groups,
            sizeof(snapshot->enabled_cap_groups));
    resolve_provider_identity(config->llm_endpoint_provider,
                              config->llm_base_url,
                              snapshot->provider_identity,
                              sizeof(snapshot->provider_identity),
                              snapshot->provider_label,
                              sizeof(snapshot->provider_label));
}

static void collect_llm(status_snapshot_t *snapshot, const app_config_t *config)
{
    /* Production and diagnostic requests keep separate statistics, so both scopes
     * are read. A failing getter leaves the scope unavailable and its JSON null. */
    snapshot->llm_production_available =
        claw_llm_runtime_get_diagnostics(CLAW_LLM_SCOPE_PRODUCTION, &snapshot->llm_production) == ESP_OK;
    snapshot->llm_diagnostic_available =
        claw_llm_runtime_get_diagnostics(CLAW_LLM_SCOPE_DIAGNOSTIC, &snapshot->llm_diagnostic) == ESP_OK;
    collect_llm_error(snapshot, config);
}

static esp_err_t count_skill(const claw_skill_catalog_entry_t *entry, void *user_ctx)
{
    uint32_t *count = user_ctx;

    (void)entry;
    if (count && *count < UINT32_MAX) (*count)++;
    return ESP_OK;
}

static void collect_core(status_snapshot_t *snapshot)
{
    claw_core_handle_t core = app_claw_get_core();
    claw_cap_list_t tools;

    if (core) {
        snapshot->core_available = claw_core_get_diagnostics(core, &snapshot->core) == ESP_OK;
    }
    snapshot->skill_count_available =
        claw_skill_foreach_catalog_entry(count_skill, &snapshot->skill_count) == ESP_OK;
    tools = claw_cap_list();
    snapshot->tool_count = tools.count > UINT32_MAX ? UINT32_MAX : (uint32_t)tools.count;
    snapshot->tool_count_available = tools.items != NULL;
#if CONFIG_APP_CLAW_CAP_SCHEDULER
    {
        uint32_t enabled_count = 0;
        snapshot->scheduled_task_count_available =
            cap_scheduler_get_counts(&snapshot->scheduled_task_count, &enabled_count) == ESP_OK;
    }
#else
    snapshot->scheduled_task_count_available = false;
#endif
}

static void collect_device(status_snapshot_t *snapshot)
{
    esp_chip_info_t chip = {0};
    uint8_t cores;

    esp_chip_info(&chip);
    cores = chip.cores > STATUS_MAX_CORES ? STATUS_MAX_CORES : (uint8_t)chip.cores;
    strlcpy(snapshot->soc, chip_model_name(chip.model), sizeof(snapshot->soc));
    snapshot->cpu_cores = cores;
    snapshot->chip_revision = chip.revision;
#ifdef CONFIG_ESP_BOARD_NAME
    strlcpy(snapshot->board, CONFIG_ESP_BOARD_NAME, sizeof(snapshot->board));
#endif
    snapshot->cpu_frequency_mhz = (uint32_t)(esp_clk_cpu_freq() / 1000000);
    strlcpy(snapshot->firmware_version, http_server_ctx()->firmware_version,
            sizeof(snapshot->firmware_version));
    strlcpy(snapshot->firmware_git_version, claw_get_git_version(),
            sizeof(snapshot->firmware_git_version));
    strlcpy(snapshot->firmware_git_commit, claw_get_git_commit(),
            sizeof(snapshot->firmware_git_commit));
    snapshot->git_dirty = claw_get_git_dirty();
    build_build_id(snapshot);
    strlcpy(snapshot->idf_version, esp_get_idf_version(), sizeof(snapshot->idf_version));
    snprintf(snapshot->build_date, sizeof(snapshot->build_date), "%s %s", __DATE__, __TIME__);
    strlcpy(snapshot->reset_reason, reset_reason_name(esp_reset_reason()),
            sizeof(snapshot->reset_reason));
}

static void collect_memory(status_snapshot_t *snapshot)
{
    snapshot->internal_total =
        size_to_u32(heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    snapshot->internal_free =
        size_to_u32(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    snapshot->internal_min_free =
        size_to_u32(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    snapshot->internal_largest_free =
        size_to_u32(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    snapshot->internal_heap_available = snapshot->internal_total > 0;

    snapshot->psram_registered =
        size_to_u32(heap_caps_get_total_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    snapshot->psram_free =
        size_to_u32(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    snapshot->psram_min_free =
        size_to_u32(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    snapshot->psram_largest_free =
        size_to_u32(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    snapshot->psram_heap_available = snapshot->psram_registered > 0;

    /* Physical PSRAM capacity comes from the chip, not from the heap allocator.
     * With XIP, the page-aligned instruction/rodata reservations and external
     * BSS reduce the heap region. ESP-IDF may return a rodata alignment gap as
     * a separate pool. The layout changes with each build, so report measured
     * heap values above instead of assuming a fixed amount remains from the
     * physical chip capacity. See docs/development/ram-psram-accounting.md. */
#if CONFIG_SPIRAM
    {
        size_t physical_size = esp_psram_get_size();
        snapshot->psram_physical_available = physical_size > 0;
        snapshot->psram_physical = size_to_u32(physical_size);
    }
#endif
}

static void collect_time(status_snapshot_t *snapshot)
{
    time_t now = time(NULL);

    snapshot->system_time_valid = (int64_t)now >= STATUS_MIN_VALID_UNIX_SECONDS;
    snapshot->system_time_unix = snapshot->system_time_valid ? (int64_t)now : 0;
    snapshot->ntp_enabled = esp_sntp_enabled();

    /* sntp_get_sync_status() is the only status source and it consumes the
     * COMPLETED flag, so the observation is latched here. No notification callback
     * is registered: cap_system owns the single global SNTP hook. */
    if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
        s_ntp_sync_latched = true;
        if (snapshot->system_time_valid) s_ntp_last_sync_unix = snapshot->system_time_unix;
    }
    snapshot->ntp_synced = s_ntp_sync_latched;
    snapshot->ntp_last_sync_available = s_ntp_last_sync_unix >= STATUS_MIN_VALID_UNIX_SECONDS;
    snapshot->ntp_last_sync_unix = snapshot->ntp_last_sync_available ? s_ntp_last_sync_unix : 0;
    snapshot->time_source = !snapshot->system_time_valid ? STATUS_TIME_SOURCE_INVALID :
                            s_ntp_sync_latched ? STATUS_TIME_SOURCE_SNTP :
                            STATUS_TIME_SOURCE_RTC;
}

/* Verify the image rather than treating an app header as proof of validity. */
static bool probe_image_size(const esp_partition_t *partition, uint32_t *out_bytes)
{
    *out_bytes = 0;
    if (!partition || partition->type != ESP_PARTITION_TYPE_APP) return false;
    esp_partition_pos_t position = {
        .offset = partition->address,
        .size = partition->size,
    };
    esp_image_metadata_t metadata;
    memset(&metadata, 0, sizeof(metadata));
    if (esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &position, &metadata) != ESP_OK ||
        metadata.image_len == 0 || metadata.image_len > partition->size) {
        return false;
    }
    *out_bytes = metadata.image_len;
    return true;
}

/* The descriptor is a fixed 32-byte field, not necessarily NUL-terminated.
 * Keep version strings safe for the JSON report even for an unusual image. */
static void copy_image_version(char out[STATUS_IMAGE_VERSION_LEN], const esp_app_desc_t *desc)
{
    out[0] = '\0';
    if (!desc) return;
    size_t len = strnlen(desc->version, sizeof(desc->version));
    if (len >= STATUS_IMAGE_VERSION_LEN) len = STATUS_IMAGE_VERSION_LEN - 1;
    for (size_t i = 0; i < len; ++i) {
        unsigned char ch = (unsigned char)desc->version[i];
        out[i] = ch >= 0x20 && ch <= 0x7e ? (char)ch : '?';
    }
    out[len] = '\0';
}

/* Preserve the existing once-per-boot check of the running image. */
static void collect_running_image(status_snapshot_t *snapshot, const esp_partition_t *running)
{
    if (!s_image_probe_done && running && running->type == ESP_PARTITION_TYPE_APP) {
        s_image_probe_done = true;
        s_image_size_available = probe_image_size(running, &s_image_size_bytes);
        copy_image_version(s_image_version, esp_app_get_description());
        if (!s_image_size_available) {
            ESP_LOGW(TAG, "Could not read the running firmware image size");
        }
    }
    snapshot->firmware_image_checked = s_image_probe_done;
    snapshot->firmware_image_available = s_image_size_available;
    snapshot->firmware_image_bytes = s_image_size_bytes;
    strlcpy(snapshot->firmware_image_version, s_image_version,
            sizeof(snapshot->firmware_image_version));
}

/* Discover the alternate slot once, and verify it after startup while idle.
 * A failed probe is "not verified", not proof that the slot is erased or that
 * rollback is impossible. A future boot refreshes this cached observation. */
static void collect_alternate_ota(status_snapshot_t *snapshot, const esp_partition_t *running)
{
    if (!s_alternate_selected && running) {
        s_alternate_selected = true;
        const esp_partition_t *alternate = esp_ota_get_next_update_partition(running);
        if (alternate && alternate->type == ESP_PARTITION_TYPE_APP &&
            alternate->address != running->address) {
            s_alternate_partition = alternate;
            strlcpy(s_alternate_ota.label, alternate->label, sizeof(s_alternate_ota.label));
        }
    }

    bool agent_busy = snapshot->core_available &&
                      (snapshot->core.phase != CLAW_CORE_AGENT_LOOP_PHASE_IDLE ||
                       snapshot->core.queue_depth != 0);
    bool llm_busy = (snapshot->llm_production_available &&
                     snapshot->llm_production.last_status == CLAW_LLM_REQUEST_RUNNING) ||
                    (snapshot->llm_diagnostic_available &&
                     snapshot->llm_diagnostic.last_status == CLAW_LLM_REQUEST_RUNNING);
    if (s_alternate_partition && !s_alternate_ota.checked && !agent_busy && !llm_busy &&
        snapshot->captured_uptime_ms >= STATUS_ALT_IMAGE_DELAY_MS) {
        s_alternate_ota.checked = true;
        s_alternate_ota.verified = probe_image_size(s_alternate_partition,
                                                   &s_alternate_ota.image_bytes);
        if (s_alternate_ota.verified) {
            esp_app_desc_t *desc = heap_caps_malloc_prefer(sizeof(*desc), 2,
                                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                                           MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            if (desc) {
                if (esp_ota_get_partition_description(s_alternate_partition, desc) == ESP_OK) {
                    copy_image_version(s_alternate_ota.version, desc);
                }
                free(desc);
            }
        }
    }
    snapshot->alternate_ota = s_alternate_ota;
}

/* NVS counts entries (including entries consumed by blobs and namespaces),
 * not bytes or keys. Available entries exclude the reserved NVS space. */
static void collect_nvs_usage(status_snapshot_t *snapshot)
{
    uint64_t now = snapshot->captured_uptime_ms;
    if (!s_nvs_sampled || now - s_nvs_sample_ms >= STATUS_NVS_SAMPLE_INTERVAL_MS) {
        s_nvs_sampled = true;
        s_nvs_sample_ms = now;
        memset(&s_nvs_usage, 0, sizeof(s_nvs_usage));
        nvs_stats_t stats = {0};
        if (nvs_get_stats(NULL, &stats) == ESP_OK && stats.total_entries > 0 &&
            stats.used_entries <= stats.total_entries &&
            stats.available_entries <= stats.total_entries - stats.used_entries) {
            s_nvs_usage.valid = true;
            s_nvs_usage.used_entries = size_to_u32(stats.used_entries);
            s_nvs_usage.available_entries = size_to_u32(stats.available_entries);
            s_nvs_usage.total_entries = size_to_u32(stats.total_entries);
        }
    }
    snapshot->nvs = s_nvs_usage;
}

static void collect_flash(status_snapshot_t *snapshot)
{
    uint32_t physical_flash_size = 0;
    const esp_partition_t *running = esp_ota_get_running_partition();

    snapshot->flash_size_available = esp_flash_get_size(NULL, &physical_flash_size) == ESP_OK;
    snapshot->flash_size = physical_flash_size;
    if (running) {
        snapshot->app_partition_available = true;
        snapshot->app_partition_size = running->size;
        strlcpy(snapshot->app_partition_label, running->label,
                sizeof(snapshot->app_partition_label));
    }
    collect_running_image(snapshot, running);
    collect_alternate_ota(snapshot, running);
    collect_nvs_usage(snapshot);
}

static void collect_storage(status_snapshot_t *snapshot)
{
    http_server_ctx_t *ctx = http_server_ctx();
    uint64_t total = 0;
    uint64_t free_bytes = 0;

    if (ctx->services.get_storage_info &&
        ctx->services.get_storage_info(&total, &free_bytes) == ESP_OK && free_bytes <= total) {
        snapshot->storage_available = true;
        snapshot->storage_total = total;
        snapshot->storage_free = free_bytes;
    }
    collect_file_sizes(snapshot);
}

static void collect_system_volume(status_snapshot_t *snapshot)
{
    uint64_t total = 0;
    uint64_t free_bytes = 0;

    if (esp_vfs_fat_info(STATUS_SYSTEM_MOUNT_POINT, &total, &free_bytes) == ESP_OK &&
        free_bytes <= total) {
        snapshot->system_volume_available = true;
        snapshot->system_volume_total = total;
        snapshot->system_volume_free = free_bytes;
    }
}

static void collect_partitions(status_snapshot_t *snapshot)
{
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY,
                                                     ESP_PARTITION_SUBTYPE_ANY,
                                                     NULL);

    for (; it && snapshot->partition_count < STATUS_PARTITION_MAX; it = esp_partition_next(it)) {
        const esp_partition_t *partition = esp_partition_get(it);
        status_partition_t *entry = &snapshot->partitions[snapshot->partition_count++];

        memset(entry, 0, sizeof(*entry));
        strlcpy(entry->label, partition->label, sizeof(entry->label));
        entry->size = partition->size;
        entry->type = partition->type;
        entry->subtype = partition->subtype;

        if (partition->type == ESP_PARTITION_TYPE_APP && snapshot->app_partition_available &&
            snapshot->firmware_image_available &&
            strcmp(partition->label, snapshot->app_partition_label) == 0) {
            entry->used_available = entry->size >= snapshot->firmware_image_bytes;
            entry->used = entry->used_available ? snapshot->firmware_image_bytes : 0;
        } else if (partition->type == ESP_PARTITION_TYPE_APP &&
                   snapshot->alternate_ota.verified &&
                   strcmp(partition->label, snapshot->alternate_ota.label) == 0) {
            entry->used_available = snapshot->alternate_ota.image_bytes <= entry->size;
            entry->used = entry->used_available ? snapshot->alternate_ota.image_bytes : 0;
        } else if (strcmp(partition->label, "system") == 0) {
            if (snapshot->system_volume_available) {
                uint64_t used = snapshot->system_volume_total - snapshot->system_volume_free;
                if (used <= entry->size) {
                    entry->used_available = true;
                    entry->used = (uint32_t)used;
                }
            }
        } else if (strcmp(snapshot->storage_path, STATUS_STORAGE_MOUNT_POINT) == 0 &&
                   strcmp(partition->label, "storage") == 0 && snapshot->storage_available) {
            uint64_t used = snapshot->storage_total - snapshot->storage_free;
            if (used <= entry->size) {
                entry->used_available = true;
                entry->used = (uint32_t)used;
            }
        }
    }
    if (it) esp_partition_iterator_release(it);
}

/* This uses the existing sampled state, not a separate polling task. Short
 * phases between samples may be missed; the indicator is advisory only. */
static app_indicator_phase_t indicator_phase(const status_snapshot_t *snapshot)
{
    if (!snapshot->core_available) return APP_INDICATOR_BOOT;
    if (snapshot->wifi_available && !snapshot->wifi.wifi_connected) return APP_INDICATOR_OFFLINE;
    switch (snapshot->core.phase) {
    case CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_LLM_HTTP:
    case CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP:
        return APP_INDICATOR_LLM;
    case CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL:
        return APP_INDICATOR_TOOL;
    case CLAW_CORE_AGENT_LOOP_PHASE_IDLE:
        if ((snapshot->llm_production_available &&
             snapshot->llm_production.last_status == CLAW_LLM_REQUEST_RUNNING) ||
            (snapshot->llm_diagnostic_available &&
             snapshot->llm_diagnostic.last_status == CLAW_LLM_REQUEST_RUNNING)) {
            return APP_INDICATOR_LLM;
        }
        if (snapshot->core.queue_depth) return APP_INDICATOR_CONTEXT;
        return snapshot->core.last_run_failed ? APP_INDICATOR_ERROR : APP_INDICATOR_IDLE;
    default:
        return APP_INDICATOR_CONTEXT;
    }
}

static void collect_indicator(status_snapshot_t *snapshot, const app_config_t *config)
{
    http_server_ctx_t *ctx = http_server_ctx();
    if (ctx->services.update_indicator) {
        /* An unreadable optional key leaves the safe Off default in config but
         * is not an applied setting: pass NULL so a known live driver is kept. */
        const char *settings =
            snapshot->config_available && config && config->led_indicator_available
                ? config->led_indicator
                : NULL;
        ctx->services.update_indicator(settings, indicator_phase(snapshot),
                                       snapshot->captured_uptime_ms, &snapshot->indicator);
    }
}

static void collect_snapshot(status_snapshot_t *snapshot)
{
    http_server_ctx_t *ctx = http_server_ctx();

    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->captured_uptime_ms = http_server_status_uptime_ms();
    snapshot->uptime_seconds = snapshot->captured_uptime_ms / 1000U;
    strlcpy(snapshot->storage_path, ctx->storage_base_path, sizeof(snapshot->storage_path));

    snapshot->wifi_available = ctx->services.get_wifi_status &&
                               ctx->services.get_wifi_status(&snapshot->wifi) == ESP_OK;
    collect_config(snapshot, s_config);
    collect_llm(snapshot, s_config);
    collect_core(snapshot);
    collect_device(snapshot);
    collect_indicator(snapshot, s_config);
    collect_memory(snapshot);
    collect_time(snapshot);
#if SOC_TEMP_SENSOR_SUPPORTED
    collect_temperature(snapshot);
#endif
    collect_flash(snapshot);
    collect_storage(snapshot);
    collect_system_volume(snapshot);
    collect_partitions(snapshot);
    collect_cpu_load(snapshot);
    snapshot->sampled = true;
    clear_config(s_config);
}

static void status_collector_task(void *arg)
{
    (void)arg;
    for (;;) {
        status_snapshot_t *next = heap_caps_malloc_prefer(sizeof(*next),
                                                          2,
                                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                                          MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (next) {
            collect_snapshot(next);
            if (s_snapshot_lock &&
                xSemaphoreTake(s_snapshot_lock, pdMS_TO_TICKS(STATUS_LOCK_TIMEOUT_MS)) == pdTRUE) {
                s_snapshot = *next;
                xSemaphoreGive(s_snapshot_lock);
            }
            free(next);
        }
        vTaskDelay(pdMS_TO_TICKS(STATUS_SAMPLE_INTERVAL_MS));
    }
}

bool http_server_status_snapshot_get(status_snapshot_t *out_snapshot)
{
    bool sampled = false;

    if (!out_snapshot || !s_snapshot_lock) return false;
    if (xSemaphoreTake(s_snapshot_lock, pdMS_TO_TICKS(STATUS_LOCK_TIMEOUT_MS)) != pdTRUE) {
        return false;
    }
    sampled = s_snapshot.sampled;
    if (sampled) *out_snapshot = s_snapshot;
    xSemaphoreGive(s_snapshot_lock);
    return sampled;
}

esp_err_t http_server_status_collector_start(void)
{
    if (!s_snapshot_lock) s_snapshot_lock = xSemaphoreCreateMutex();
    if (!s_snapshot_lock) return ESP_ERR_NO_MEM;
    if (!s_task_stats_lock) s_task_stats_lock = xSemaphoreCreateMutex();
    if (!s_task_stats_lock) return ESP_ERR_NO_MEM;
    if (!s_task_list_lock) s_task_list_lock = xSemaphoreCreateMutex();
    if (!s_task_list_lock) return ESP_ERR_NO_MEM;

    if (!s_config) {
        s_config = heap_caps_calloc(1, sizeof(*s_config), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_config) {
            s_config = heap_caps_calloc(1, sizeof(*s_config), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        }
        if (!s_config) ESP_LOGW(TAG, "Status snapshot runs without a configuration buffer");
    }
    if (!s_collector_task) {
        BaseType_t created = xTaskCreate(status_collector_task,
                                         "status_collect",
                                         STATUS_TASK_STACK_SIZE,
                                         NULL,
                                         STATUS_TASK_PRIORITY,
                                         &s_collector_task);
        if (created != pdPASS) return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
