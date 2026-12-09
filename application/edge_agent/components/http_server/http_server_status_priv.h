/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "claw_core.h"
#include "http_server_priv.h"
#include "llm/claw_llm_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The snapshot is refreshed by a background task; requests only copy it. */
#define STATUS_SAMPLE_INTERVAL_MS 5000
/* A snapshot is stale when it is older than this many sample intervals. */
#define STATUS_SAMPLE_STALE_FACTOR 3

#define STATUS_TASK_STACK_SIZE 8192
#define STATUS_TASK_PRIORITY 1
#define STATUS_LOCK_TIMEOUT_MS 100

/* Partitions enumerated into the JSON array. The 16 MB table has 7 entries. */
#define STATUS_PARTITION_MAX 16
#define STATUS_PARTITION_LABEL_LEN 17
#define STATUS_IMAGE_VERSION_LEN 33
#define STATUS_ALT_IMAGE_DELAY_MS 10000U
#define STATUS_NVS_SAMPLE_INTERVAL_MS 60000U

/* Bounded task diagnostics (?tasks=1). Never allocated per request. */
#define STATUS_TASK_MAX 64
#define STATUS_TASK_NAME_LEN 16
#define STATUS_TASK_AFFINITY_LEN 8
/* Detailed task collection is rate limited to this interval. */
#define STATUS_TASK_LIST_MIN_INTERVAL_MS 3000

/* Bounded background filesystem scan (memory/ and sessions/ byte counters). */
#define STATUS_FILE_SCAN_INTERVAL_MS 60000
#define STATUS_FILE_SCAN_BUDGET 512
#define STATUS_FILE_SCAN_DEPTH 4

/* Usage thresholds in tenths of a percent, shared by every used_percent/status pair. */
#define STATUS_USAGE_WARNING_PERMILLE 800U
#define STATUS_USAGE_CRITICAL_PERMILLE 920U
/* The fragmentation figure is a heuristic; warn only above half the free heap. */
#define STATUS_FRAGMENTATION_WARNING_PERMILLE 500U

/* A clock below this instant is not considered valid (2020-09-13). */
#define STATUS_MIN_VALID_UNIX_SECONDS 1600000000

#define STATUS_PROVIDER_ID_LEN 24
#define STATUS_PROVIDER_LABEL_LEN 24
#define STATUS_BUILD_ID_LEN 64
#define STATUS_ERROR_TEXT_LEN 160
#define STATUS_GIT_DIRTY_SUFFIX "-dirty"

#define STATUS_MAX_CORES CONFIG_FREERTOS_NUMBER_OF_CORES

typedef enum {
    STATUS_TIME_SOURCE_INVALID = 0,
    STATUS_TIME_SOURCE_RTC,
    STATUS_TIME_SOURCE_SNTP,
} status_time_source_t;

typedef struct {
    char label[STATUS_PARTITION_LABEL_LEN];
    uint32_t size;
    uint32_t used;
    bool used_available;
    uint8_t type;
    uint8_t subtype;
} status_partition_t;

/* A single alternate OTA slot on the dual-slot board. Its verified image
 * metadata is cached for the current boot, not scanned on every refresh. */
typedef struct {
    char label[STATUS_PARTITION_LABEL_LEN];
    char version[STATUS_IMAGE_VERSION_LEN];
    uint32_t image_bytes;
    bool checked;
    bool verified;
} status_ota_image_t;

typedef struct {
    uint32_t used_entries;
    uint32_t available_entries;
    uint32_t total_entries;
    bool valid;
} status_nvs_usage_t;

typedef struct {
    char name[STATUS_TASK_NAME_LEN];
    uint16_t priority;
    char affinity[STATUS_TASK_AFFINITY_LEN];
    uint32_t stack_high_water_mark_bytes;
    bool run_time_available;
    uint32_t run_time_permille;
} status_task_entry_t;

typedef struct {
    bool sampled;
    uint64_t captured_uptime_ms;
    uint64_t uptime_seconds;

    bool wifi_available;
    http_server_wifi_status_t wifi;

    /* Configuration-derived values. Secrets are never stored in the snapshot. */
    bool config_available;
    char endpoint_provider[32];
    char provider_identity[STATUS_PROVIDER_ID_LEN];
    char provider_label[STATUS_PROVIDER_LABEL_LEN];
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

    bool llm_production_available;
    claw_llm_runtime_diagnostics_t llm_production;
    bool llm_diagnostic_available;
    claw_llm_runtime_diagnostics_t llm_diagnostic;
    char llm_last_error[STATUS_ERROR_TEXT_LEN];

    bool core_available;
    claw_core_diagnostics_t core;
    uint32_t skill_count;
    bool skill_count_available;
    uint32_t tool_count;
    bool tool_count_available;
    uint32_t scheduled_task_count;
    bool scheduled_task_count_available;

    uint32_t task_count;
    uint8_t cpu_cores;
    uint32_t cpu_frequency_mhz;
    bool cpu_load_available;
    bool cpu_load_core_valid[STATUS_MAX_CORES];
    uint32_t cpu_load_permille[STATUS_MAX_CORES];
    bool cpu_load_average_available;
    uint32_t cpu_load_average_permille;

    uint16_t chip_revision;
    char soc[24];
    char board[64];
    char firmware_version[32];
    char firmware_git_version[48];
    char firmware_git_commit[16];
    char build_id[STATUS_BUILD_ID_LEN];
    bool git_dirty;
    char idf_version[32];
    char build_date[32];
    char reset_reason[24];
    app_indicator_status_t indicator;

    bool system_time_valid;
    int64_t system_time_unix;
    status_time_source_t time_source;
    bool ntp_enabled;
    bool ntp_synced;
    bool ntp_last_sync_available;
    int64_t ntp_last_sync_unix;

    bool temperature_available;
    float temperature_celsius;

    bool flash_size_available;
    uint32_t flash_size;

    bool app_partition_available;
    uint32_t app_partition_size;
    char app_partition_label[STATUS_PARTITION_LABEL_LEN];
    bool firmware_image_available;
    uint32_t firmware_image_bytes;
    bool firmware_image_checked;
    char firmware_image_version[STATUS_IMAGE_VERSION_LEN];
    status_ota_image_t alternate_ota;
    status_nvs_usage_t nvs;

    status_partition_t partitions[STATUS_PARTITION_MAX];
    size_t partition_count;
    bool system_volume_available;
    uint64_t system_volume_total;
    uint64_t system_volume_free;

    bool internal_heap_available;
    uint32_t internal_total;
    uint32_t internal_free;
    uint32_t internal_min_free;
    uint32_t internal_largest_free;

    bool psram_heap_available;
    uint32_t psram_registered;
    uint32_t psram_free;
    uint32_t psram_min_free;
    uint32_t psram_largest_free;
    bool psram_physical_available;
    uint32_t psram_physical;

    bool storage_available;
    uint64_t storage_total;
    uint64_t storage_free;
    bool memory_files_available;
    uint64_t memory_files_bytes;
    bool history_files_available;
    uint64_t history_files_bytes;
    char storage_path[HTTP_SERVER_PATH_MAX];
} status_snapshot_t;

/* Profiling samples are deliberately not cached in the snapshot: they are read
 * straight from claw_llm_profile_snapshot() by the /api/status and
 * /api/diagnostics/profiling builders. The profiler owns a short critical
 * section around its ring, so callers must copy the samples outside the status
 * snapshot lock (http_server_status_api.c does that after releasing it). */

/** @brief Uptime in milliseconds from the esp_timer clock used by the snapshot. */
uint64_t http_server_status_uptime_ms(void);

/**
 * @brief Apply the single percentage rule in tenths of a percent.
 *
 * @p out_permille receives round(used / total * 1000) clamped to [0, 1000].
 * @return false when @p total is zero (the caller must emit JSON null), true otherwise.
 */
bool http_server_status_percent_permille(uint64_t used, uint64_t total, uint32_t *out_permille);

/**
 * @brief Same rule as http_server_status_percent_permille(), expressed in percent.
 *
 * @return false when @p total is zero (emit JSON null), true otherwise.
 */
bool http_server_status_percent(uint64_t used, uint64_t total, double *out_percent);

/** @brief Whether @p groups (comma separated capability group ids) contains @p wanted. */
bool http_server_status_capability_group_enabled(const char *groups, const char *wanted);

/** @brief Start the status collector lock and sampling task. Idempotent. */
esp_err_t http_server_status_collector_start(void);

/**
 * @brief Copy the last completed sample under the snapshot lock.
 *
 * @return false when no sample has been captured yet or the lock is busy.
 */
bool http_server_status_snapshot_get(status_snapshot_t *out_snapshot);

/**
 * @brief Borrow the bounded detailed task list, refreshing it when it is older than
 *        STATUS_TASK_LIST_MIN_INTERVAL_MS.
 *
 * The returned pointer points at static storage that stays valid until
 * http_server_status_task_list_release(). Returns false (and a NULL list) when the
 * cache lock cannot be taken. run_time_permille is only available after two refreshes
 * at least STATUS_TASK_LIST_MIN_INTERVAL_MS apart.
 */
bool http_server_status_task_list_acquire(const status_task_entry_t **out_entries, size_t *out_count);

/** @brief Release the task list lock taken by http_server_status_task_list_acquire(). */
void http_server_status_task_list_release(void);

#ifdef __cplusplus
}
#endif
