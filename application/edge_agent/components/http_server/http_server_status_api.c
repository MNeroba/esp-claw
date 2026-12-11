/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_status_priv.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "llm/claw_llm_profile.h"
#if CONFIG_APP_CLAW_CAP_MEMORY
#include "claw_memory.h"
#endif
#include "http_server_runtime_diag.h"

/* Version of the /api/status JSON contract. Keep in sync with
 * docs/development/status-api-schema.md. */
#define STATUS_SCHEMA_VERSION 2

#define STATUS_WIFI_24GHZ_MAX_CHANNEL 14
#define STATUS_BAND_24GHZ "2.4 GHz"
#define STATUS_BAND_5GHZ "5 GHz"
#define STATUS_WIFI_RSSI_UNKNOWN INT32_MIN
/* Signal quality approximation: 0 % at -100 dBm, 100 % at -50 dBm. */
#define STATUS_WIFI_RSSI_FLOOR_DBM (-100)
#define STATUS_WIFI_QUALITY_PER_DBM 2
/* Number of malloc preferences passed to heap_caps_malloc_prefer(). */
#define STATUS_ALLOC_PREFER_COUNT 2
/* Profile sample scope labels, matching the claw_llm_scope_t values. */
#define STATUS_PROFILE_SCOPE_PRODUCTION "production"
#define STATUS_PROFILE_SCOPE_DIAGNOSTIC "diagnostic"

typedef enum {
    SERVICE_STATE_RUNNING = 0,
    SERVICE_STATE_IDLE,
    SERVICE_STATE_DISABLED,
    SERVICE_STATE_ERROR,
    SERVICE_STATE_UNAVAILABLE,
} service_state_t;

static void json_add_u64(cJSON *object, const char *key, uint64_t value, bool available)
{
    if (available) cJSON_AddNumberToObject(object, key, (double)value);
    else cJSON_AddNullToObject(object, key);
}

static void json_add_i64(cJSON *object, const char *key, int64_t value, bool available)
{
    if (available) cJSON_AddNumberToObject(object, key, (double)value);
    else cJSON_AddNullToObject(object, key);
}

static void json_add_double(cJSON *object, const char *key, double value, bool available)
{
    if (available) cJSON_AddNumberToObject(object, key, value);
    else cJSON_AddNullToObject(object, key);
}

static void json_add_string_or_null(cJSON *object, const char *key, const char *value)
{
    if (value && value[0]) cJSON_AddStringToObject(object, key, value);
    else cJSON_AddNullToObject(object, key);
}

static void json_add_bool_or_null(cJSON *object, const char *key, bool value, bool available)
{
    if (available) cJSON_AddBoolToObject(object, key, value);
    else cJSON_AddNullToObject(object, key);
}

static const char *usage_status(uint32_t permille)
{
    if (permille >= STATUS_USAGE_CRITICAL_PERMILLE) return "critical";
    if (permille >= STATUS_USAGE_WARNING_PERMILLE) return "warning";
    return "ok";
}

/* Adds "<key>" as a one-decimal percent and, when requested, "<status_key>" with the
 * ok/warning/critical classification of the same value. Both are null when total is 0. */
static void json_add_usage(cJSON *object,
                           const char *key,
                           const char *status_key,
                           uint64_t used,
                           uint64_t total)
{
    uint32_t permille = 0;

    if (!http_server_status_percent_permille(used, total, &permille)) {
        cJSON_AddNullToObject(object, key);
        if (status_key) cJSON_AddNullToObject(object, status_key);
        return;
    }
    cJSON_AddNumberToObject(object, key, (double)permille / 10.0);
    if (status_key) cJSON_AddStringToObject(object, status_key, usage_status(permille));
}

/* Fragmenting percent = round((free - largest) / free * 1000) / 10. HEURISTIC:
 * it estimates how much of the free heap is unreachable as one block; it is not a
 * measurement of allocator metadata. */
static bool calculate_fragmentation(uint64_t free_bytes,
                                    uint64_t largest_free_block,
                                    uint32_t *out_permille)
{
    if (!out_permille || free_bytes == 0 || largest_free_block > free_bytes) return false;
    return http_server_status_percent_permille(free_bytes - largest_free_block,
                                               free_bytes,
                                               out_permille);
}

static const char *time_source_name(status_time_source_t source)
{
    switch (source) {
    case STATUS_TIME_SOURCE_SNTP: return "sntp";
    case STATUS_TIME_SOURCE_RTC: return "rtc";
    default: return "invalid";
    }
}

/* synced|waiting|disabled; "unavailable" would be used if SNTP were not compiled in.
 * A valid system clock with NTP disabled is not an error: the clock stays "synced"
 * after the one-shot SNTP sync service of cap_system has stopped. */
static const char *ntp_status_name(const status_snapshot_t *snapshot)
{
    if (snapshot->ntp_synced) return "synced";
    if (!snapshot->ntp_enabled) return "disabled";
    return "waiting";
}

static const char *partition_kind_name(uint8_t type, uint8_t subtype)
{
    if (type == ESP_PARTITION_TYPE_APP) return "app";
    if (type == ESP_PARTITION_TYPE_DATA &&
        (subtype == ESP_PARTITION_SUBTYPE_DATA_FAT ||
         subtype == ESP_PARTITION_SUBTYPE_DATA_SPIFFS ||
         subtype == ESP_PARTITION_SUBTYPE_DATA_LITTLEFS)) {
        return "filesystem";
    }
    return "data";
}

static service_state_t llm_service_state(const status_snapshot_t *snapshot, bool configured)
{
    if (!snapshot->config_available || !snapshot->llm_production_available) {
        return SERVICE_STATE_ERROR;
    }
    if (!configured) return SERVICE_STATE_DISABLED;
    switch (snapshot->llm_production.last_status) {
    case CLAW_LLM_REQUEST_RUNNING: return SERVICE_STATE_RUNNING;
    case CLAW_LLM_REQUEST_ERROR:
    case CLAW_LLM_REQUEST_TIMEOUT: return SERVICE_STATE_ERROR;
    default: return SERVICE_STATE_IDLE;
    }
}

/* ------------------------------------------------------------------------- */
/* Snapshot metadata and legacy root fields                                   */
/* ------------------------------------------------------------------------- */

static cJSON *build_snapshot_metadata(const status_snapshot_t *snapshot)
{
    cJSON *metadata = cJSON_CreateObject();
    uint64_t now_ms = http_server_status_uptime_ms();
    uint64_t age_ms;
    uint64_t stale_after_ms;

    if (!metadata) return NULL;
    age_ms = now_ms >= snapshot->captured_uptime_ms ?
             now_ms - snapshot->captured_uptime_ms : 0;
    stale_after_ms = (uint64_t)STATUS_SAMPLE_INTERVAL_MS * STATUS_SAMPLE_STALE_FACTOR;
    json_add_u64(metadata, "captured_uptime_ms", snapshot->captured_uptime_ms, snapshot->sampled);
    json_add_i64(metadata, "captured_unix_seconds", snapshot->system_time_unix,
                 snapshot->system_time_valid);
    json_add_u64(metadata, "age_ms", age_ms, snapshot->sampled);
    cJSON_AddBoolToObject(metadata, "stale", age_ms > stale_after_ms);
    cJSON_AddNumberToObject(metadata, "sample_interval_ms", STATUS_SAMPLE_INTERVAL_MS);
    return metadata;
}

static void add_legacy_root_fields(cJSON *root, const status_snapshot_t *snapshot)
{
    bool wifi_connected = snapshot->wifi_available && snapshot->wifi.wifi_connected;
    bool ap_active = snapshot->wifi_available && snapshot->wifi.ap_active;

    cJSON_AddBoolToObject(root, "wifi_connected", wifi_connected);
    json_add_string_or_null(root, "ip", wifi_connected ? snapshot->wifi.ip : NULL);
    cJSON_AddBoolToObject(root, "ap_active", ap_active);
    json_add_string_or_null(root, "ap_ssid", ap_active ? snapshot->wifi.ap_ssid : NULL);
    json_add_string_or_null(root, "ap_ip", ap_active ? snapshot->wifi.ap_ip : NULL);
    json_add_string_or_null(root, "wifi_mode",
                            snapshot->wifi_available ? snapshot->wifi.wifi_mode : NULL);
    json_add_string_or_null(root, "storage_base_path", snapshot->storage_path);
    json_add_u64(root, "updated_uptime_ms", snapshot->captured_uptime_ms, snapshot->sampled);
    json_add_i64(root, "updated_unix_seconds", snapshot->system_time_unix,
                 snapshot->system_time_valid);
}

/* ------------------------------------------------------------------------- */
/* device                                                                    */
/* ------------------------------------------------------------------------- */

static cJSON *build_device_time(const status_snapshot_t *snapshot)
{
    cJSON *time_object = cJSON_CreateObject();
    cJSON *ntp = cJSON_CreateObject();

    if (!time_object || !ntp) {
        cJSON_Delete(time_object);
        cJSON_Delete(ntp);
        return NULL;
    }
    json_add_i64(time_object, "system_unix_seconds", snapshot->system_time_unix,
                 snapshot->system_time_valid);
    cJSON_AddBoolToObject(time_object, "valid", snapshot->system_time_valid);
    cJSON_AddStringToObject(time_object, "source", time_source_name(snapshot->time_source));
    cJSON_AddBoolToObject(ntp, "enabled", snapshot->ntp_enabled);
    cJSON_AddStringToObject(ntp, "status", ntp_status_name(snapshot));
    json_add_i64(ntp, "last_sync_unix_seconds", snapshot->ntp_last_sync_unix,
                 snapshot->ntp_last_sync_available);
    cJSON_AddItemToObject(time_object, "ntp", ntp);
    return time_object;
}

static cJSON *build_device(const status_snapshot_t *snapshot)
{
    cJSON *device = cJSON_CreateObject();
    cJSON *time_object = build_device_time(snapshot);

    if (!device || !time_object) {
        cJSON_Delete(device);
        cJSON_Delete(time_object);
        return NULL;
    }
    json_add_string_or_null(device, "board", snapshot->board);
    json_add_string_or_null(device, "soc", snapshot->soc);
    cJSON_AddNumberToObject(device, "chip_revision", snapshot->chip_revision);
    cJSON_AddNumberToObject(device, "cores", snapshot->cpu_cores);
    cJSON_AddNumberToObject(device, "cpu_frequency_mhz", snapshot->cpu_frequency_mhz);
    json_add_string_or_null(device, "firmware_version", snapshot->firmware_version);
    json_add_string_or_null(device, "git_version", snapshot->firmware_git_version);
    json_add_string_or_null(device, "git_commit", snapshot->firmware_git_commit);
    cJSON_AddBoolToObject(device, "git_dirty", snapshot->git_dirty);
    json_add_string_or_null(device, "build_id", snapshot->build_id);
    json_add_string_or_null(device, "build_date", snapshot->build_date);
    json_add_string_or_null(device, "idf_version", snapshot->idf_version);
    json_add_u64(device, "uptime_seconds", snapshot->uptime_seconds, snapshot->sampled);
    json_add_string_or_null(device, "reset_reason", snapshot->reset_reason);
    json_add_i64(device, "system_time_unix", snapshot->system_time_unix,
                 snapshot->system_time_valid);
    cJSON_AddStringToObject(device, "ntp_status", ntp_status_name(snapshot));
    cJSON_AddItemToObject(device, "time", time_object);
    if (snapshot->indicator.supported) {
        cJSON *indicator = cJSON_CreateObject();
        if (indicator) {
            cJSON_AddBoolToObject(indicator, "supported", true);
            cJSON_AddBoolToObject(indicator, "owned", snapshot->indicator.owned);
            cJSON_AddStringToObject(indicator, "phase", app_indicator_phase_name(snapshot->indicator.phase));
            cJSON_AddStringToObject(indicator, "result", app_indicator_result_name(snapshot->indicator.result));
            json_add_u64(indicator, "rgb", snapshot->indicator.rgb, snapshot->indicator.rgb_known);
            cJSON_AddItemToObject(device, "status_indicator", indicator);
        }
    }
    return device;
}

/* ------------------------------------------------------------------------- */
/* memory                                                                    */
/* ------------------------------------------------------------------------- */

static cJSON *build_internal_memory(const status_snapshot_t *snapshot)
{
    cJSON *internal = cJSON_CreateObject();
    uint64_t used = snapshot->internal_total > snapshot->internal_free ?
                    snapshot->internal_total - snapshot->internal_free : 0;
    uint32_t fragmentation_permille = 0;
    bool fragmentation_available;

    if (!internal) return NULL;
    json_add_u64(internal, "heap_registered_bytes", snapshot->internal_total,
                 snapshot->internal_heap_available);
    json_add_u64(internal, "total_bytes", snapshot->internal_total,
                 snapshot->internal_heap_available);
    json_add_u64(internal, "used_bytes", used, snapshot->internal_heap_available);
    json_add_u64(internal, "free_bytes", snapshot->internal_free,
                 snapshot->internal_heap_available);
    json_add_u64(internal, "minimum_free_bytes", snapshot->internal_min_free,
                 snapshot->internal_heap_available);
    json_add_u64(internal, "largest_free_block_bytes", snapshot->internal_largest_free,
                 snapshot->internal_heap_available);
    json_add_usage(internal, "used_percent", NULL, used, snapshot->internal_total);
    fragmentation_available = snapshot->internal_heap_available &&
                              calculate_fragmentation(snapshot->internal_free,
                                                      snapshot->internal_largest_free,
                                                      &fragmentation_permille);
    json_add_double(internal, "fragmentation_percent",
                    (double)fragmentation_permille / 10.0, fragmentation_available);
    cJSON_AddBoolToObject(internal, "fragmentation_estimate", true);
    cJSON_AddBoolToObject(internal, "fragmentation_warning",
                          fragmentation_available &&
                          fragmentation_permille >= STATUS_FRAGMENTATION_WARNING_PERMILLE);
    /* Internal SRAM outside the registered heap is not measurable from an app, so it
     * is null instead of a guess (see docs/development/ram-psram-accounting.md). */
    json_add_u64(internal, "outside_heap_bytes", 0, false);
    return internal;
}

static cJSON *build_psram_memory(const status_snapshot_t *snapshot)
{
    cJSON *psram = cJSON_CreateObject();
    uint64_t used = snapshot->psram_registered > snapshot->psram_free ?
                    snapshot->psram_registered - snapshot->psram_free : 0;
    uint32_t fragmentation_permille = 0;
    bool fragmentation_available;
    bool outside_available;

    if (!psram) return NULL;
    cJSON_AddBoolToObject(psram, "available", snapshot->psram_heap_available);
    /* Physical capacity comes from esp_psram_get_size(), never from heap_caps. */
    json_add_u64(psram, "physical_total_bytes", snapshot->psram_physical,
                 snapshot->psram_physical_available);
    json_add_u64(psram, "heap_registered_bytes", snapshot->psram_registered,
                 snapshot->psram_heap_available);
    json_add_u64(psram, "total_bytes", snapshot->psram_registered,
                 snapshot->psram_heap_available);
    json_add_u64(psram, "used_bytes", used, snapshot->psram_heap_available);
    json_add_u64(psram, "free_bytes", snapshot->psram_free, snapshot->psram_heap_available);
    json_add_u64(psram, "minimum_free_bytes", snapshot->psram_min_free,
                 snapshot->psram_heap_available);
    json_add_u64(psram, "largest_free_block_bytes", snapshot->psram_largest_free,
                 snapshot->psram_heap_available);
    json_add_usage(psram, "used_percent", NULL, used, snapshot->psram_registered);
    /* A difference, not a measurement: 8 MiB of physical PSRAM minus the registered
     * heap. The gap holds the application .text/.rodata mapped into PSRAM by
     * CONFIG_SPIRAM_XIP_FROM_PSRAM + CONFIG_SPIRAM_FETCH_INSTRUCTIONS +
     * CONFIG_SPIRAM_RODATA (plus .ext_ram.dummy/.ext_ram.bss alignment). */
    outside_available = snapshot->psram_physical_available && snapshot->psram_heap_available &&
                        snapshot->psram_physical >= snapshot->psram_registered;
    json_add_u64(psram, "outside_heap_bytes",
                 outside_available ? snapshot->psram_physical - snapshot->psram_registered : 0,
                 outside_available);
    fragmentation_available = snapshot->psram_heap_available &&
                              calculate_fragmentation(snapshot->psram_free,
                                                      snapshot->psram_largest_free,
                                                      &fragmentation_permille);
    json_add_double(psram, "fragmentation_percent",
                    (double)fragmentation_permille / 10.0, fragmentation_available);
    cJSON_AddBoolToObject(psram, "fragmentation_estimate", true);
    cJSON_AddBoolToObject(psram, "fragmentation_warning",
                          fragmentation_available &&
                          fragmentation_permille >= STATUS_FRAGMENTATION_WARNING_PERMILLE);
    return psram;
}

static cJSON *build_memory(const status_snapshot_t *snapshot)
{
    cJSON *memory = cJSON_CreateObject();
    cJSON *internal = build_internal_memory(snapshot);
    cJSON *psram = build_psram_memory(snapshot);

    if (!memory || !internal || !psram) {
        cJSON_Delete(memory);
        cJSON_Delete(internal);
        cJSON_Delete(psram);
        return NULL;
    }
    cJSON_AddItemToObject(memory, "internal_ram", internal);
    cJSON_AddItemToObject(memory, "psram", psram);
    return memory;
}

/* ------------------------------------------------------------------------- */
/* processor and optional task diagnostics                                   */
/* ------------------------------------------------------------------------- */

static cJSON *build_task_list(void)
{
    const status_task_entry_t *entries = NULL;
    size_t count = 0;
    cJSON *tasks = cJSON_CreateArray();

    if (!tasks) return NULL;
    if (!http_server_status_task_list_acquire(&entries, &count)) {
        /* Detail collection is unavailable right now: report "unknown", not an
         * empty list, and let the caller emit null. */
        cJSON_Delete(tasks);
        return NULL;
    }
    for (size_t i = 0; i < count; i++) {
        cJSON *item = cJSON_CreateObject();
        if (!item) continue;
        json_add_string_or_null(item, "name", entries[i].name);
        cJSON_AddNumberToObject(item, "priority", entries[i].priority);
        json_add_string_or_null(item, "affinity", entries[i].affinity);
        cJSON_AddNumberToObject(item, "stack_high_water_mark_bytes",
                                entries[i].stack_high_water_mark_bytes);
        json_add_double(item, "run_time_percent", (double)entries[i].run_time_permille / 10.0,
                        entries[i].run_time_available);
        cJSON_AddItemToArray(tasks, item);
    }
    http_server_status_task_list_release();
    return tasks;
}

static cJSON *build_processor(const status_snapshot_t *snapshot, bool include_tasks)
{
    cJSON *processor = cJSON_CreateObject();
    cJSON *legacy_cores = cJSON_CreateArray();
    cJSON *load = cJSON_CreateObject();
    cJSON *load_cores = cJSON_CreateArray();

    if (!processor || !legacy_cores || !load || !load_cores) {
        cJSON_Delete(processor);
        cJSON_Delete(legacy_cores);
        cJSON_Delete(load);
        cJSON_Delete(load_cores);
        return NULL;
    }
    cJSON_AddNumberToObject(processor, "frequency_mhz", snapshot->cpu_frequency_mhz);
    cJSON_AddNumberToObject(processor, "task_count", snapshot->task_count);
    json_add_double(processor, "temperature_celsius", snapshot->temperature_celsius,
                    snapshot->temperature_available);

    for (uint8_t core = 0; core < snapshot->cpu_cores && core < STATUS_MAX_CORES; core++) {
        bool available = snapshot->cpu_load_core_valid[core];
        double percent = (double)snapshot->cpu_load_permille[core] / 10.0;
        if (available) cJSON_AddItemToArray(legacy_cores, cJSON_CreateNumber(percent));
        else cJSON_AddItemToArray(legacy_cores, cJSON_CreateNull());
        if (available) cJSON_AddItemToArray(load_cores, cJSON_CreateNumber(percent));
        else cJSON_AddItemToArray(load_cores, cJSON_CreateNull());
    }
    cJSON_AddItemToObject(processor, "core_load_percent", legacy_cores);
    json_add_double(processor, "load_percent",
                    (double)snapshot->cpu_load_average_permille / 10.0,
                    snapshot->cpu_load_average_available);

    cJSON_AddBoolToObject(load, "available", snapshot->cpu_load_available);
    cJSON_AddStringToObject(load, "source",
                            snapshot->cpu_load_available ? "freertos_runtime_stats" : "unavailable");
    json_add_double(load, "average_percent",
                    (double)snapshot->cpu_load_average_permille / 10.0,
                    snapshot->cpu_load_average_available);
    cJSON_AddItemToObject(load, "cores", load_cores);
    cJSON_AddItemToObject(processor, "load", load);

    if (include_tasks) {
        cJSON *tasks = build_task_list();
        if (tasks) cJSON_AddItemToObject(processor, "tasks", tasks);
        else cJSON_AddNullToObject(processor, "tasks");
    } else {
        cJSON_AddNullToObject(processor, "tasks");
    }
    return processor;
}

/* ------------------------------------------------------------------------- */
/* storage                                                                   */
/* ------------------------------------------------------------------------- */

static cJSON *build_ota_storage(const status_snapshot_t *snapshot)
{
    cJSON *ota = cJSON_CreateObject();
    bool size_available = snapshot->app_partition_available;
    bool image_available = size_available && snapshot->firmware_image_available &&
                           snapshot->firmware_image_bytes <= snapshot->app_partition_size;

    if (!ota) return NULL;
    json_add_string_or_null(ota, "label", size_available ? snapshot->app_partition_label : NULL);
    json_add_u64(ota, "size_bytes", snapshot->app_partition_size, size_available);
    json_add_u64(ota, "free_bytes",
                 image_available ? snapshot->app_partition_size - snapshot->firmware_image_bytes : 0,
                 image_available);
    if (image_available) {
        json_add_usage(ota, "used_percent", "status", snapshot->firmware_image_bytes,
                       snapshot->app_partition_size);
    } else {
        json_add_usage(ota, "used_percent", "status", 0, 0);
    }
    return ota;
}

static uint32_t partition_size_by_label(const status_snapshot_t *snapshot,
                                        const char *label,
                                        bool *out_found)
{
    if (out_found) *out_found = false;
    for (size_t i = 0; i < snapshot->partition_count; i++) {
        if (strcmp(snapshot->partitions[i].label, label) == 0) {
            if (out_found) *out_found = true;
            return snapshot->partitions[i].size;
        }
    }
    return 0;
}

static cJSON *build_system_partition(const status_snapshot_t *snapshot)
{
    cJSON *system = cJSON_CreateObject();
    bool size_found = false;
    uint32_t size = partition_size_by_label(snapshot, "system", &size_found);
    bool used_available = false;
    uint64_t used = 0;

    if (!system) return NULL;
    if (size_found && snapshot->system_volume_available) {
        uint64_t volume_used = snapshot->system_volume_total - snapshot->system_volume_free;
        if (volume_used <= size) {
            used = volume_used;
            used_available = true;
        }
    }
    cJSON_AddStringToObject(system, "label", "system");
    json_add_u64(system, "size_bytes", size, size_found);
    json_add_u64(system, "used_bytes", used, used_available);
    json_add_u64(system, "free_bytes", size >= used ? size - used : 0, used_available);
    /* A baked, read-only filesystem is not a runtime capacity warning. */
    cJSON_AddBoolToObject(system, "read_only", true);
    json_add_u64(system, "volume_total_bytes", snapshot->system_volume_total, used_available);
    json_add_u64(system, "volume_free_bytes", snapshot->system_volume_free, used_available);
    json_add_usage(system, "used_percent", NULL, used, used_available ? size : 0);
    cJSON_AddNullToObject(system, "status");
    return system;
}

static cJSON *build_filesystem(const status_snapshot_t *snapshot)
{
    cJSON *filesystem = cJSON_CreateObject();
    uint64_t used = snapshot->storage_total > snapshot->storage_free ?
                    snapshot->storage_total - snapshot->storage_free : 0;

    if (!filesystem) return NULL;
    cJSON_AddStringToObject(filesystem, "type", "FATFS");
    json_add_string_or_null(filesystem, "path", snapshot->storage_path);
    cJSON_AddBoolToObject(filesystem, "mounted", snapshot->storage_available);
    json_add_u64(filesystem, "total_bytes", snapshot->storage_total, snapshot->storage_available);
    json_add_u64(filesystem, "used_bytes", used, snapshot->storage_available);
    json_add_u64(filesystem, "free_bytes", snapshot->storage_free, snapshot->storage_available);
    json_add_usage(filesystem, "used_percent", "status", used, snapshot->storage_total);
    json_add_u64(filesystem, "agent_memory_files_bytes", snapshot->memory_files_bytes,
                 snapshot->memory_files_available);
    json_add_u64(filesystem, "conversation_history_bytes", snapshot->history_files_bytes,
                 snapshot->history_files_available);
    return filesystem;
}

/* Add entry counts without inventing NVS byte usage or counting the
 * reserved entries as available storage. The existing byte fields stay null. */
static void add_nvs_usage(cJSON *item, const status_nvs_usage_t *usage)
{
    cJSON *nvs = cJSON_CreateObject();
    if (!nvs) return;
    json_add_u64(nvs, "used_entries", usage->used_entries, usage->valid);
    json_add_u64(nvs, "available_entries", usage->available_entries, usage->valid);
    json_add_u64(nvs, "total_entries", usage->total_entries, usage->valid);
    json_add_usage(nvs, "used_percent", NULL, usage->used_entries,
                   usage->valid ? usage->total_entries : 0);
    cJSON_AddItemToObject(item, "nvs", nvs);
}

static cJSON *build_partitions(const status_snapshot_t *snapshot)
{
    cJSON *partitions = cJSON_CreateArray();

    if (!partitions) return NULL;
    for (size_t i = 0; i < snapshot->partition_count; i++) {
        const status_partition_t *source = &snapshot->partitions[i];
        cJSON *item = cJSON_CreateObject();
        if (!item) continue;
        json_add_string_or_null(item, "label", source->label);
        cJSON_AddNumberToObject(item, "type", source->type);
        cJSON_AddNumberToObject(item, "subtype", source->subtype);
        cJSON_AddNumberToObject(item, "size_bytes", source->size);
        json_add_u64(item, "used_bytes", source->used, source->used_available);
        /* Derived, but only from a known used size: unknown stays unknown. */
        json_add_u64(item, "free_bytes",
                     source->size > source->used ? source->size - source->used : 0,
                     source->used_available);
        bool is_system = source->type == ESP_PARTITION_TYPE_DATA &&
                         strcmp(source->label, "system") == 0;
        json_add_usage(item, "used_percent", is_system ? NULL : "status",
                       source->used, source->used_available ? source->size : 0);
        if (is_system) {
            cJSON_AddNullToObject(item, "status");
            cJSON_AddBoolToObject(item, "read_only", true);
            json_add_u64(item, "volume_total_bytes", snapshot->system_volume_total,
                         source->used_available && snapshot->system_volume_available);
            json_add_u64(item, "volume_free_bytes", snapshot->system_volume_free,
                         source->used_available && snapshot->system_volume_available);
        } else if (source->type == ESP_PARTITION_TYPE_DATA &&
                   strcmp(source->label, "storage") == 0 &&
                   source->used_available && snapshot->storage_available) {
            json_add_u64(item, "volume_total_bytes", snapshot->storage_total, true);
            json_add_u64(item, "volume_free_bytes", snapshot->storage_free, true);
        }
        if (source->type == ESP_PARTITION_TYPE_APP) {
            bool active = snapshot->app_partition_available &&
                          strcmp(source->label, snapshot->app_partition_label) == 0;
            bool alternate = snapshot->alternate_ota.label[0] &&
                             strcmp(source->label, snapshot->alternate_ota.label) == 0;
            bool checked = active ? snapshot->firmware_image_checked :
                           alternate && snapshot->alternate_ota.checked;
            bool verified = active ? snapshot->firmware_image_available :
                            alternate && snapshot->alternate_ota.verified;
            json_add_bool_or_null(item, "active", active, snapshot->app_partition_available);
            json_add_bool_or_null(item, "image_verified", verified, checked);
            json_add_string_or_null(item, "image_version",
                                    active ? snapshot->firmware_image_version :
                                    alternate ? snapshot->alternate_ota.version : NULL);
        } else if (source->type == ESP_PARTITION_TYPE_DATA) {
            if (source->subtype == ESP_PARTITION_SUBTYPE_DATA_NVS &&
                strcmp(source->label, "nvs") == 0) {
                add_nvs_usage(item, &snapshot->nvs);
            } else if (source->subtype == ESP_PARTITION_SUBTYPE_DATA_OTA ||
                       source->subtype == ESP_PARTITION_SUBTYPE_DATA_PHY) {
                cJSON_AddBoolToObject(item, "reserved", true);
            }
        }
        cJSON_AddStringToObject(item, "kind", partition_kind_name(source->type, source->subtype));
        cJSON_AddItemToArray(partitions, item);
    }
    return partitions;
}

static cJSON *build_storage(const status_snapshot_t *snapshot)
{
    cJSON *storage = cJSON_CreateObject();
    cJSON *ota = build_ota_storage(snapshot);
    cJSON *system = build_system_partition(snapshot);
    cJSON *filesystem = build_filesystem(snapshot);
    cJSON *partitions = build_partitions(snapshot);

    if (!storage || !ota || !system || !filesystem || !partitions) {
        cJSON_Delete(storage);
        cJSON_Delete(ota);
        cJSON_Delete(system);
        cJSON_Delete(filesystem);
        cJSON_Delete(partitions);
        return NULL;
    }
    json_add_u64(storage, "flash_total_bytes", snapshot->flash_size,
                 snapshot->flash_size_available);
    json_add_u64(storage, "app_partition_bytes", snapshot->app_partition_size,
                 snapshot->app_partition_available);
    json_add_string_or_null(storage, "app_partition_label",
                            snapshot->app_partition_available ? snapshot->app_partition_label : NULL);
    json_add_u64(storage, "firmware_image_bytes", snapshot->firmware_image_bytes,
                 snapshot->firmware_image_available);
    cJSON_AddItemToObject(storage, "ota", ota);
    cJSON_AddItemToObject(storage, "system_partition", system);
    cJSON_AddItemToObject(storage, "filesystem", filesystem);
    cJSON_AddItemToObject(storage, "partitions", partitions);
    return storage;
}

/* ------------------------------------------------------------------------- */
/* network                                                                   */
/* ------------------------------------------------------------------------- */

static const char *resolve_band(const status_snapshot_t *snapshot)
{
    if (!snapshot->wifi_available) return NULL;
    if (snapshot->wifi.wifi_band[0]) return snapshot->wifi.wifi_band;
    if (snapshot->wifi.channel < 0) return NULL;
    return snapshot->wifi.channel <= STATUS_WIFI_24GHZ_MAX_CHANNEL ?
           STATUS_BAND_24GHZ : STATUS_BAND_5GHZ;
}

static cJSON *build_network(const status_snapshot_t *snapshot)
{
    cJSON *network = cJSON_CreateObject();
    cJSON *internet = cJSON_CreateObject();
    bool connected = snapshot->wifi_available && snapshot->wifi.wifi_connected;
    bool ap_active = snapshot->wifi_available && snapshot->wifi.ap_active;

    if (!network || !internet) {
        cJSON_Delete(network);
        cJSON_Delete(internet);
        return NULL;
    }
    cJSON_AddBoolToObject(network, "wifi_connected", connected);
    json_add_string_or_null(network, "ssid", connected ? snapshot->wifi.sta_ssid : NULL);
    json_add_string_or_null(network, "ip", connected ? snapshot->wifi.ip : NULL);
    json_add_string_or_null(network, "mac", snapshot->wifi_available ? snapshot->wifi.sta_mac : NULL);
    json_add_string_or_null(network, "gateway",
                            snapshot->wifi_available ? snapshot->wifi.gateway : NULL);
    json_add_string_or_null(network, "dns", snapshot->wifi_available ? snapshot->wifi.dns : NULL);
    json_add_string_or_null(network, "netmask",
                            snapshot->wifi_available ? snapshot->wifi.netmask : NULL);
    if (snapshot->wifi_available && snapshot->wifi.rssi_dbm != STATUS_WIFI_RSSI_UNKNOWN) {
        int32_t quality = (snapshot->wifi.rssi_dbm - STATUS_WIFI_RSSI_FLOOR_DBM) *
                          STATUS_WIFI_QUALITY_PER_DBM;
        if (quality < 0) quality = 0;
        if (quality > 100) quality = 100;
        cJSON_AddNumberToObject(network, "rssi_dbm", snapshot->wifi.rssi_dbm);
        cJSON_AddNumberToObject(network, "signal_quality_percent", quality);
    } else {
        cJSON_AddNullToObject(network, "rssi_dbm");
        cJSON_AddNullToObject(network, "signal_quality_percent");
    }
    if (snapshot->wifi_available && snapshot->wifi.channel >= 0) {
        cJSON_AddNumberToObject(network, "channel", snapshot->wifi.channel);
    } else {
        cJSON_AddNullToObject(network, "channel");
    }
    json_add_string_or_null(network, "band", resolve_band(snapshot));
    json_add_string_or_null(network, "standard",
                            snapshot->wifi_available ? snapshot->wifi.wifi_standard : NULL);
    json_add_u64(network, "reconnect_count", snapshot->wifi.reconnect_count,
                 snapshot->wifi_available);

    /* /api/status never probes the internet. No other subsystem stores a result
     * today, so the honest value is "not_checked" with no timestamp. */
    cJSON_AddStringToObject(internet, "status", "not_checked");
    cJSON_AddNullToObject(internet, "checked_unix_seconds");
    cJSON_AddNullToObject(network, "internet_connected");
    cJSON_AddItemToObject(network, "internet", internet);
    cJSON_AddBoolToObject(network, "ap_active", ap_active);
    if (ap_active) {
        json_add_string_or_null(network, "ap_ssid", snapshot->wifi.ap_ssid);
        json_add_string_or_null(network, "ap_ip", snapshot->wifi.ap_ip);
    }
    return network;
}

/* ------------------------------------------------------------------------- */
/* llm                                                                       */
/* ------------------------------------------------------------------------- */

static void add_llm_statistics(cJSON *statistics,
                               const char *key,
                               const claw_llm_runtime_diagnostics_t *diagnostics,
                               bool available)
{
    cJSON *block;

    if (!available) {
        cJSON_AddNullToObject(statistics, key);
        return;
    }
    block = cJSON_CreateObject();
    if (!block) {
        cJSON_AddNullToObject(statistics, key);
        return;
    }
    json_add_u64(block, "success_count", diagnostics->success_count, true);
    json_add_u64(block, "failure_count", diagnostics->failure_count, true);
    json_add_u64(block, "input_tokens_total", diagnostics->input_tokens_total, true);
    json_add_u64(block, "output_tokens_total", diagnostics->output_tokens_total, true);
    json_add_u64(block, "reasoning_tokens_total", diagnostics->reasoning_tokens_total, true);
    json_add_u64(block, "cached_input_tokens_total", diagnostics->cached_input_tokens_total,
                 diagnostics->cached_input_available);
    json_add_u64(block, "all_tokens_total", diagnostics->all_tokens_total, true);
    json_add_u64(block, "average_duration_ms", diagnostics->average_duration_ms,
                 diagnostics->success_count > 0);
    json_add_double(block, "total_cost_usd", diagnostics->total_cost_usd,
                    diagnostics->total_cost_available);
    cJSON_AddItemToObject(statistics, key, block);
}

static cJSON *build_llm_capabilities(const status_snapshot_t *snapshot)
{
    cJSON *capabilities = cJSON_CreateObject();
    cJSON *configured = cJSON_CreateObject();
    cJSON *verified = cJSON_CreateObject();

    if (!capabilities || !configured || !verified) {
        cJSON_Delete(capabilities);
        cJSON_Delete(configured);
        cJSON_Delete(verified);
        return NULL;
    }
    json_add_bool_or_null(configured, "tools", snapshot->llm_supports_tools,
                          snapshot->config_available);
    json_add_bool_or_null(configured, "vision", snapshot->llm_supports_vision,
                          snapshot->config_available);
    {
        /* A verification only applies to the model/provider it was measured
         * against; anything else is unknown, never a stale "verified". */
        http_server_llm_verified_t record;
        bool have_record = http_server_llm_verified_get(&record);
        bool matches = have_record && snapshot->config_available &&
                       record.model[0] && snapshot->llm_model[0] &&
                       strcmp(record.model, snapshot->llm_model) == 0 &&
                       strcmp(record.provider_identity, snapshot->provider_identity) == 0;

        json_add_bool_or_null(verified, "tools", record.tools_passed,
                              matches && record.tools_tested);
        json_add_bool_or_null(verified, "vision", record.vision_passed,
                              matches && record.vision_tested);
        cJSON_AddItemToObject(capabilities, "configured", configured);
        cJSON_AddItemToObject(capabilities, "verified", verified);
        json_add_u64(capabilities, "verified_at_unix_seconds",
                     (uint64_t)record.verified_at_unix_seconds,
                     matches && record.verified_at_unix_seconds > 0);
        json_add_string_or_null(capabilities, "verified_model", matches ? record.model : NULL);
        json_add_string_or_null(capabilities, "verified_provider_identity",
                                matches ? record.provider_identity : NULL);
    }
    return capabilities;
}

static cJSON *build_llm_last_request(const claw_llm_runtime_diagnostics_t *diagnostics,
                                     bool available,
                                     const char *status_name)
{
    cJSON *last_request = cJSON_CreateObject();
    bool has_request = available && diagnostics->has_request;

    if (!last_request) return NULL;
    cJSON_AddStringToObject(last_request, "status", status_name);
    json_add_string_or_null(last_request, "finish_reason",
                            diagnostics->last_finish_reason[0] ?
                            diagnostics->last_finish_reason : NULL);
    cJSON_AddBoolToObject(last_request, "incomplete",
                          available && diagnostics->last_incomplete);
    json_add_u64(last_request, "duration_ms", diagnostics->last_duration_ms, has_request);
    json_add_u64(last_request, "psram_free_before_bytes",
                 diagnostics->last_psram_free_before_bytes, has_request);
    json_add_u64(last_request, "psram_free_after_bytes",
                 diagnostics->last_psram_free_bytes, has_request);
    json_add_u64(last_request, "psram_largest_free_block_bytes",
                 diagnostics->last_psram_largest_free_block_bytes, has_request);
    return last_request;
}

static cJSON *build_llm_tokens(const claw_llm_runtime_diagnostics_t *diagnostics, bool available)
{
    cJSON *tokens = cJSON_CreateObject();
    bool last_tokens = available && diagnostics->last_tokens_available;

    if (!tokens) return NULL;
    json_add_u64(tokens, "input_total", diagnostics->input_tokens_total, available);
    json_add_u64(tokens, "output_total", diagnostics->output_tokens_total, available);
    json_add_u64(tokens, "reasoning_total", diagnostics->reasoning_tokens_total, available);
    json_add_u64(tokens, "cached_input_total", diagnostics->cached_input_tokens_total,
                 available && diagnostics->cached_input_available);
    json_add_u64(tokens, "total", diagnostics->all_tokens_total, available);
    json_add_u64(tokens, "last_input", diagnostics->last_prompt_tokens, last_tokens);
    json_add_u64(tokens, "last_output", diagnostics->last_completion_tokens, last_tokens);
    json_add_u64(tokens, "last_reasoning", diagnostics->last_reasoning_tokens, last_tokens);
    json_add_u64(tokens, "last_cached_input", diagnostics->last_cached_input_tokens,
                 last_tokens && diagnostics->cached_input_available);
    return tokens;
}

static cJSON *build_llm_cost(const claw_llm_runtime_diagnostics_t *diagnostics, bool available)
{
    cJSON *cost = cJSON_CreateObject();
    bool last_cost = available && diagnostics->last_cost_available && diagnostics->has_request;

    if (!cost) return NULL;
    cJSON_AddBoolToObject(cost, "available", last_cost);
    json_add_double(cost, "last_usd", diagnostics->last_cost_usd, last_cost);
    json_add_double(cost, "total_usd", diagnostics->total_cost_usd,
                    available && diagnostics->total_cost_available);
    return cost;
}

static cJSON *build_llm(const status_snapshot_t *snapshot)
{
    const claw_llm_runtime_diagnostics_t *diagnostics = &snapshot->llm_production;
    bool available = snapshot->config_available && snapshot->llm_production_available;
    const char *status_name = available ?
                              claw_llm_request_status_name(diagnostics->last_status) :
                              "unavailable";
    cJSON *llm = cJSON_CreateObject();
    cJSON *capabilities = build_llm_capabilities(snapshot);
    cJSON *last_request = build_llm_last_request(diagnostics, available, status_name);
    cJSON *tokens = build_llm_tokens(diagnostics, available);
    cJSON *cost = build_llm_cost(diagnostics, available);
    cJSON *statistics = cJSON_CreateObject();

    if (!llm || !capabilities || !last_request || !tokens || !cost || !statistics) {
        cJSON_Delete(llm);
        cJSON_Delete(capabilities);
        cJSON_Delete(last_request);
        cJSON_Delete(tokens);
        cJSON_Delete(cost);
        cJSON_Delete(statistics);
        return NULL;
    }
    /* "provider" and "provider_identity" are the resolved identity, never the
     * endpoint mechanism ("static" is not a provider name). */
    json_add_string_or_null(llm, "provider",
                            snapshot->config_available ? snapshot->provider_label : NULL);
    cJSON_AddStringToObject(llm, "provider_identity", snapshot->provider_identity);
    json_add_string_or_null(llm, "endpoint_provider",
                            snapshot->config_available ? snapshot->endpoint_provider : NULL);
    json_add_string_or_null(llm, "model", snapshot->config_available ? snapshot->llm_model : NULL);
    json_add_string_or_null(llm, "backend_type",
                            snapshot->config_available ? snapshot->llm_backend : NULL);
    cJSON_AddBoolToObject(llm, "supports_tools",
                          snapshot->config_available && snapshot->llm_supports_tools);
    cJSON_AddBoolToObject(llm, "supports_vision",
                          snapshot->config_available && snapshot->llm_supports_vision);
    cJSON_AddItemToObject(llm, "capabilities", capabilities);
    cJSON_AddStringToObject(llm, "last_request_status", status_name);
    cJSON_AddItemToObject(llm, "last_request", last_request);
    json_add_i64(llm, "last_success_unix_seconds", diagnostics->last_success_unix_seconds,
                 available && diagnostics->last_success_unix_seconds > 0);
    json_add_u64(llm, "last_duration_ms", diagnostics->last_duration_ms,
                 available && diagnostics->has_request);
    json_add_u64(llm, "average_duration_ms", diagnostics->average_duration_ms,
                 available && diagnostics->success_count > 0);
    json_add_u64(llm, "success_count", diagnostics->success_count, available);
    json_add_u64(llm, "failure_count", diagnostics->failure_count, available);
    json_add_u64(llm, "incomplete_count", diagnostics->incomplete_count, available);
    json_add_u64(llm, "cancelled_count", diagnostics->cancelled_count, available);
    json_add_u64(llm, "timeout_count", diagnostics->timeout_count, available);
    json_add_string_or_null(llm, "last_error", snapshot->llm_last_error);
    cJSON_AddItemToObject(llm, "tokens", tokens);
    cJSON_AddItemToObject(llm, "cost", cost);
    /* Production and diagnostic requests are counted separately. */
    add_llm_statistics(statistics, "production", &snapshot->llm_production,
                       available);
    add_llm_statistics(statistics, "diagnostics", &snapshot->llm_diagnostic,
                       snapshot->config_available && snapshot->llm_diagnostic_available);
    cJSON_AddItemToObject(llm, "statistics", statistics);
    return llm;
}

/* ------------------------------------------------------------------------- */
/* agent                                                                     */
/* ------------------------------------------------------------------------- */

static const char *agent_phase_name(const status_snapshot_t *snapshot)
{
    if (!snapshot->core_available) return "unavailable";
    switch (snapshot->core.phase) {
    case CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_BUILD_ITERATION_CONTEXT:
    case CLAW_CORE_AGENT_LOOP_PHASE_BUILDING_ITERATION_CONTEXT:
        return "preparing_context";
    case CLAW_CORE_AGENT_LOOP_PHASE_BEFORE_LLM_HTTP:
    case CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP:
        return "waiting_llm";
    case CLAW_CORE_AGENT_LOOP_PHASE_AFTER_LLM_BEFORE_TOOL:
        return "processing_result";
    case CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL:
        return "executing_tool";
    case CLAW_CORE_AGENT_LOOP_PHASE_FINALIZING:
        return "generating_response";
    case CLAW_CORE_AGENT_LOOP_PHASE_IDLE:
    default:
        return "idle";
    }
}

static const char *agent_state_name(const status_snapshot_t *snapshot)
{
    if (!snapshot->core_available) return "Unavailable";
    if (snapshot->core.last_run_failed &&
        snapshot->core.phase == CLAW_CORE_AGENT_LOOP_PHASE_IDLE) {
        return "Error";
    }
    switch (snapshot->core.phase) {
    case CLAW_CORE_AGENT_LOOP_PHASE_IDLE: return "Idle";
    case CLAW_CORE_AGENT_LOOP_PHASE_IN_LLM_HTTP: return "Waiting for LLM";
    case CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL: return "Executing Tool";
    default: return "Processing";
    }
}

#if CONFIG_APP_CLAW_CAP_MEMORY
/* Long-term memory health is an in-memory snapshot: no I/O, no allocation
 * beyond the JSON object. It reports whether records and the derived
 * index/MEMORY.md pair are proven consistent, not whether memory is enabled. */
static cJSON *build_memory_health(void)
{
    claw_memory_health_t health;
    cJSON *object = cJSON_CreateObject();

    if (!object) return NULL;
    if (claw_memory_get_health(&health) != ESP_OK) {
        cJSON_AddStringToObject(object, "state", "unknown");
        cJSON_AddNullToObject(object, "last_error");
        cJSON_AddNullToObject(object, "failure_count");
        cJSON_AddNullToObject(object, "detail");
        return object;
    }
    cJSON_AddStringToObject(object, "state",
                            health.state == CLAW_MEMORY_HEALTH_OK ? "ok" : "degraded");
    cJSON_AddStringToObject(object, "last_error", esp_err_to_name(health.last_error));
    cJSON_AddNumberToObject(object, "failure_count", (double)health.failure_count);
    if (health.detail[0]) cJSON_AddStringToObject(object, "detail", health.detail);
    else cJSON_AddNullToObject(object, "detail");
    return object;
}
#endif

static cJSON *build_agent(const status_snapshot_t *snapshot)
{
    cJSON *agent = cJSON_CreateObject();
    uint64_t processed_messages;

    if (!agent) return NULL;
    cJSON_AddStringToObject(agent, "state", agent_state_name(snapshot));
    cJSON_AddStringToObject(agent, "phase", agent_phase_name(snapshot));
    if (snapshot->core.active_session_id[0]) {
        cJSON_AddStringToObject(agent, "active_session_id", snapshot->core.active_session_id);
    } else {
        cJSON_AddNullToObject(agent, "active_session_id");
    }
    if (snapshot->core.phase == CLAW_CORE_AGENT_LOOP_PHASE_RUNNING_TOOL &&
            snapshot->core.current_tool[0]) {
        cJSON_AddStringToObject(agent, "current_tool", snapshot->core.current_tool);
    } else {
        cJSON_AddNullToObject(agent, "current_tool");
    }
    cJSON_AddStringToObject(agent, "model", snapshot->core.model);
    cJSON_AddBoolToObject(agent, "supports_vision", snapshot->core.supports_vision);
    json_add_u64(agent, "active_iterations", snapshot->core.active_iterations,
                 snapshot->core_available);
    json_add_u64(agent, "active_tool_calls", snapshot->core.active_tool_calls,
                 snapshot->core_available);
    json_add_u64(agent, "active_sessions", snapshot->core.active_sessions,
                 snapshot->core_available);
    processed_messages = snapshot->core.successful_runs;
    if (UINT64_MAX - processed_messages < snapshot->core.failed_runs) processed_messages = UINT64_MAX;
    else processed_messages += snapshot->core.failed_runs;
    json_add_u64(agent, "messages_processed", processed_messages, snapshot->core_available);
    json_add_u64(agent, "tool_calls", snapshot->core.tool_calls, snapshot->core_available);
    json_add_u64(agent, "successful_operations", snapshot->core.successful_runs,
                 snapshot->core_available);
    json_add_u64(agent, "failed_operations", snapshot->core.failed_runs,
                 snapshot->core_available);
    json_add_u64(agent, "registered_tools", snapshot->tool_count,
                 snapshot->tool_count_available);
    json_add_u64(agent, "registered_skills", snapshot->skill_count,
                 snapshot->skill_count_available);
    json_add_u64(agent, "queue_size", snapshot->core.queue_depth, snapshot->core_available);
    json_add_u64(agent, "scheduled_tasks", snapshot->scheduled_task_count,
                 snapshot->scheduled_task_count_available);
#if CONFIG_APP_CLAW_CAP_MEMORY && CONFIG_APP_CLAW_MEMORY_MODE_FULL
    cJSON_AddStringToObject(agent, "memory_status",
                            snapshot->config_available && snapshot->memory_enabled ?
                            "Idle" : "Disabled");
#else
    cJSON_AddStringToObject(agent, "memory_status", "Unavailable");
#endif
#if CONFIG_APP_CLAW_CAP_MEMORY
    {
        cJSON *health = build_memory_health();

        if (health) cJSON_AddItemToObject(agent, "memory_health", health);
    }
#endif
    return agent;
}

/* ------------------------------------------------------------------------- */
/* services                                                                  */
/* ------------------------------------------------------------------------- */

static const char *service_state_id(service_state_t state)
{
    switch (state) {
    case SERVICE_STATE_RUNNING: return "running";
    case SERVICE_STATE_IDLE: return "idle";
    case SERVICE_STATE_DISABLED: return "disabled";
    case SERVICE_STATE_ERROR: return "error";
    default: return "unavailable";
    }
}

static const char *service_state_label(service_state_t state)
{
    switch (state) {
    case SERVICE_STATE_RUNNING: return "Running";
    case SERVICE_STATE_IDLE: return "Idle";
    case SERVICE_STATE_DISABLED: return "Disabled";
    case SERVICE_STATE_ERROR: return "Error";
    default: return "Unavailable";
    }
}

static void add_service(cJSON *services,
                        const char *name,
                        const char *id,
                        bool compiled,
                        bool configured,
                        service_state_t state)
{
    cJSON *item = cJSON_CreateObject();

    if (!item) return;
    http_server_json_add_string(item, "name", name);
    http_server_json_add_string(item, "id", id);
    cJSON_AddBoolToObject(item, "compiled", compiled);
    cJSON_AddBoolToObject(item, "configured", configured);
    cJSON_AddStringToObject(item, "state", service_state_id(state));
    cJSON_AddStringToObject(item, "status", service_state_label(state));
    cJSON_AddItemToArray(services, item);
}

static service_state_t simple_service_state(bool compiled, bool configured)
{
    if (!compiled) return SERVICE_STATE_UNAVAILABLE;
    return configured ? SERVICE_STATE_IDLE : SERVICE_STATE_DISABLED;
}

static cJSON *build_services(const status_snapshot_t *snapshot)
{
    http_server_ctx_t *ctx = http_server_ctx();
    cJSON *services = cJSON_CreateArray();
    bool llm_configured = snapshot->config_available &&
                          snapshot->llm_model[0] && snapshot->llm_backend[0];
#if CONFIG_APP_CLAW_CAP_IM_TG
    bool telegram_enabled = snapshot->config_available && snapshot->telegram_enabled &&
                            snapshot->telegram_configured;
#endif
#if CONFIG_APP_CLAW_CAP_IM_LOCAL
    bool webim_configured = snapshot->config_available && snapshot->webim_enabled;
#endif
#if CONFIG_APP_CLAW_CAP_WEB_SEARCH
    bool web_search_configured = snapshot->config_available &&
                                 snapshot->web_search_configured &&
                                 http_server_status_capability_group_enabled(
                                     snapshot->enabled_cap_groups, "cap_web_search");
#endif
#if CONFIG_APP_CLAW_CAP_SCHEDULER
    bool scheduler_configured = snapshot->config_available &&
                                http_server_status_capability_group_enabled(
                                    snapshot->enabled_cap_groups, "cap_scheduler");
#endif
#if CONFIG_APP_CLAW_CAP_LUA
    bool lua_configured = snapshot->config_available &&
                          http_server_status_capability_group_enabled(
                              snapshot->enabled_cap_groups, "cap_lua");
#endif
#if CONFIG_APP_CLAW_CAP_MEMORY && CONFIG_APP_CLAW_MEMORY_MODE_FULL
    bool memory_configured = snapshot->config_available && snapshot->memory_enabled;
#endif

    if (!services) return NULL;
    /* Components without a user enable switch (web server, event router, MCP
     * server, storage) are configured whenever they are compiled in. */
    add_service(services, "Web Server", "web_server", true, true,
                ctx->server ? SERVICE_STATE_RUNNING : SERVICE_STATE_IDLE);
    add_service(services, "LLM Backend", "llm_backend", true, llm_configured,
                llm_service_state(snapshot, llm_configured));
#if CONFIG_APP_CLAW_CAP_IM_TG
    add_service(services, "Telegram", "telegram", true, telegram_enabled,
                simple_service_state(true, telegram_enabled));
#else
    /* Not part of this firmware: there is no configuration state to report. */
    add_service(services, "Telegram", "telegram", false, false, SERVICE_STATE_UNAVAILABLE);
#endif
#if CONFIG_APP_CLAW_CAP_IM_LOCAL
    add_service(services, "Web IM", "web_im", true, webim_configured,
                !webim_configured ? SERVICE_STATE_DISABLED :
                ctx->webim_server ? SERVICE_STATE_RUNNING : SERVICE_STATE_IDLE);
#else
    add_service(services, "Web IM", "web_im", false, false, SERVICE_STATE_UNAVAILABLE);
#endif
#if CONFIG_APP_CLAW_CAP_WEB_SEARCH
    add_service(services, "Web Search", "web_search", true, web_search_configured,
                simple_service_state(true, web_search_configured));
#else
    add_service(services, "Web Search", "web_search", false, false, SERVICE_STATE_UNAVAILABLE);
#endif
#if CONFIG_APP_CLAW_CAP_SCHEDULER
    add_service(services, "Scheduler", "scheduler", true, scheduler_configured,
                simple_service_state(true, scheduler_configured));
#else
    add_service(services, "Scheduler", "scheduler", false, false, SERVICE_STATE_UNAVAILABLE);
#endif
#if CONFIG_APP_CLAW_CAP_MEMORY && CONFIG_APP_CLAW_MEMORY_MODE_FULL
    add_service(services, "Memory", "memory", true, memory_configured,
                simple_service_state(true, memory_configured));
#else
    add_service(services, "Memory", "memory", false, false, SERVICE_STATE_UNAVAILABLE);
#endif
#if CONFIG_APP_CLAW_CAP_EVENT_ROUTER
    /* No user enable switch: the router is active whenever it is compiled in. */
    add_service(services, "Event Router", "event_router", true, true, SERVICE_STATE_IDLE);
#else
    add_service(services, "Event Router", "event_router", false, false,
                SERVICE_STATE_UNAVAILABLE);
#endif
#if CONFIG_APP_CLAW_CAP_MCP_SERVER
    add_service(services, "MCP", "mcp_server", true, true, SERVICE_STATE_IDLE);
#else
    add_service(services, "MCP", "mcp_server", false, false, SERVICE_STATE_UNAVAILABLE);
#endif
#if CONFIG_APP_CLAW_CAP_LUA
    add_service(services, "Lua Runtime", "lua_runtime", true, lua_configured,
                simple_service_state(true, lua_configured));
#else
    add_service(services, "Lua Runtime", "lua_runtime", false, false,
                SERVICE_STATE_UNAVAILABLE);
#endif
    add_service(services, "Storage", "storage", true, true,
                snapshot->storage_available ? SERVICE_STATE_RUNNING : SERVICE_STATE_ERROR);
    return services;
}

/* ------------------------------------------------------------------------- */
/* Request handling                                                          */
/* ------------------------------------------------------------------------- */

static bool status_query_wants_tasks(httpd_req_t *req)
{
    char value[8] = {0};

    if (http_server_query_get(req, "tasks", value, sizeof(value)) != ESP_OK) return false;
    return strcmp(value, "1") == 0;
}

/* ------------------------------------------------------------------------- */
/* profiling                                                                 */
/* ------------------------------------------------------------------------- */

/* A zero inside a profile sample means "not measured" (see the module header);
 * the JSON contract requires null for those, never 0. */
static void json_add_profile_u32(cJSON *object, const char *key, uint32_t value)
{
    json_add_u64(object, key, value, value > 0);
}

static const char *profile_scope_name(uint8_t scope)
{
    return scope == (uint8_t)CLAW_LLM_SCOPE_DIAGNOSTIC ? STATUS_PROFILE_SCOPE_DIAGNOSTIC
                                                       : STATUS_PROFILE_SCOPE_PRODUCTION;
}

static cJSON *build_profiling_sample(const claw_llm_profile_sample_t *sample)
{
    cJSON *entry = cJSON_CreateObject();
    cJSON *memory = cJSON_CreateObject();
    cJSON *sizes = cJSON_CreateObject();
    cJSON *timings = cJSON_CreateObject();

    if (!entry || !memory || !sizes || !timings) {
        goto fail;
    }

    cJSON_AddNumberToObject(entry, "seq", (double)sample->seq);
    json_add_i64(entry, "started_unix_seconds", sample->captured_unix_seconds,
                 sample->captured_unix_seconds > 0);
    /* duration_ms is repeated as timings_ms.total: it is the whole request. */
    json_add_u64(entry, "duration_ms", sample->duration_ms, sample->duration_ms > 0);
    cJSON_AddStringToObject(entry, "scope", profile_scope_name(sample->scope));

    json_add_profile_u32(memory, "internal_free_before_bytes", sample->internal_free_before_bytes);
    json_add_profile_u32(memory, "internal_free_after_bytes", sample->internal_free_after_bytes);
    json_add_profile_u32(memory, "psram_free_before_bytes", sample->psram_free_before_bytes);
    json_add_profile_u32(memory, "psram_free_after_bytes", sample->psram_free_after_bytes);
    /* Heap watermark for MALLOC_CAP_SPIRAM: a since-boot lower bound observed
     * by the allocator, not a per-request peak. */
    json_add_profile_u32(memory, "psram_min_free_during_bytes", sample->psram_min_free_bytes);
    json_add_profile_u32(memory, "psram_largest_free_block_bytes",
                         sample->psram_largest_free_block_bytes);
    cJSON_AddItemToObject(entry, "memory", memory);
    memory = NULL;

    json_add_profile_u32(sizes, "request_json_bytes", sample->request_json_bytes);
    json_add_profile_u32(sizes, "response_json_bytes", sample->response_json_bytes);
    json_add_profile_u32(sizes, "system_prompt_bytes", sample->system_prompt_bytes);
    json_add_profile_u32(sizes, "history_json_bytes", sample->history_json_bytes);
    cJSON_AddItemToObject(entry, "sizes", sizes);
    sizes = NULL;

    json_add_profile_u32(timings, "serialize_json", sample->serialize_ms);
    json_add_profile_u32(timings, "http_total", sample->http_ms);
    json_add_profile_u32(timings, "time_to_first_byte", sample->ttfb_ms);
    json_add_profile_u32(timings, "json_parse", sample->parse_ms);
    json_add_profile_u32(timings, "tool_execution", sample->tool_ms);
    json_add_profile_u32(timings, "total", sample->duration_ms);
    cJSON_AddItemToObject(entry, "timings_ms", timings);
    timings = NULL;

    json_add_profile_u32(entry, "agent_loop_iterations", sample->agent_loop_iterations);
    return entry;

fail:
    cJSON_Delete(entry);
    cJSON_Delete(memory);
    cJSON_Delete(sizes);
    cJSON_Delete(timings);
    return NULL;
}

/* Copy the ring into a local array first: the profiler critical section stays
 * short and is never held while JSON is built. This runs outside the status
 * snapshot lock (status_handler() already released it). */
static cJSON *build_profiling_object(void)
{
    claw_llm_profile_sample_t *samples;
    cJSON *object = NULL;
    cJSON *array = NULL;
    size_t count;
    size_t i;

    samples = heap_caps_malloc_prefer(sizeof(*samples) * CLAW_LLM_PROFILE_SAMPLE_MAX,
                                       STATUS_ALLOC_PREFER_COUNT,
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                       MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!samples) {
        return NULL;
    }
    count = claw_llm_profile_snapshot(samples, CLAW_LLM_PROFILE_SAMPLE_MAX);

    object = cJSON_CreateObject();
    array = cJSON_CreateArray();
    if (!object || !array) {
        goto fail;
    }
    cJSON_AddBoolToObject(object, "enabled", claw_llm_profile_is_enabled());
    cJSON_AddStringToObject(object, "method", claw_llm_profile_method());
    for (i = 0; i < count; i++) {
        cJSON *entry = build_profiling_sample(&samples[i]);

        if (!entry) {
            goto fail;
        }
        cJSON_AddItemToArray(array, entry);
    }
    cJSON_AddItemToObject(object, "samples", array);
    array = NULL;
    free(samples);
    return object;

fail:
    cJSON_Delete(array);
    cJSON_Delete(object);
    free(samples);
    return NULL;
}

static cJSON *boot_diag_json(const http_server_diag_boot_t *boot)
{
    cJSON *out = cJSON_CreateObject();
    if (!out) return NULL;
    cJSON_AddNumberToObject(out, "stage", boot->stage);
    cJSON_AddNumberToObject(out, "detail", boot->detail);
    cJSON_AddNumberToObject(out, "sequence", boot->sequence);
    cJSON_AddNumberToObject(out, "alloc_failures", boot->alloc_failures);
    cJSON_AddNumberToObject(out, "last_alloc_size", boot->last_alloc_size);
    cJSON_AddNumberToObject(out, "last_alloc_caps", boot->last_alloc_caps);
    cJSON_AddNumberToObject(out, "last_alloc_tag", boot->last_alloc_tag);
    cJSON_AddNumberToObject(out, "free_internal_bytes", boot->free_internal);
    cJSON_AddNumberToObject(out, "minimum_internal_bytes", boot->minimum_internal);
    cJSON_AddNumberToObject(out, "free_psram_bytes", boot->free_psram);
    cJSON_AddNumberToObject(out, "minimum_psram_bytes", boot->minimum_psram);
    cJSON_AddNumberToObject(out, "largest_internal_bytes", boot->largest_internal);
    cJSON_AddNumberToObject(out, "largest_psram_bytes", boot->largest_psram);
    cJSON_AddNumberToObject(out, "free_dma_bytes", boot->free_dma);
    cJSON_AddNumberToObject(out, "largest_dma_bytes", boot->largest_dma);
    cJSON_AddNumberToObject(out, "uptime_ms", boot->uptime_ms);
    cJSON_AddNumberToObject(out, "reset_reason", boot->reset_reason);
    return out;
}

static cJSON *build_runtime_diag(void)
{
    http_server_runtime_diag_t diag;
    http_server_runtime_diag_snapshot(&diag);
    cJSON *out = cJSON_CreateObject();
    if (!out) return NULL;
    cJSON_AddNumberToObject(out, "boot_sequence", diag.boot_sequence);
    cJSON *current = boot_diag_json(&diag.current);
    cJSON *previous = boot_diag_json(&diag.previous);
    if (!current || !previous) {
        cJSON_Delete(current);
        cJSON_Delete(previous);
        cJSON_Delete(out);
        return NULL;
    }
    cJSON_AddItemToObject(out, "current", current);
    cJSON_AddItemToObject(out, "previous", previous);
    return out;
}

static esp_err_t build_status_json(cJSON *root,
                                   const status_snapshot_t *snapshot,
                                   bool include_tasks)
{
    cJSON *metadata = build_snapshot_metadata(snapshot);
    cJSON *report = cJSON_CreateObject();
    cJSON *device = build_device(snapshot);
    cJSON *memory = build_memory(snapshot);
    cJSON *processor = build_processor(snapshot, include_tasks);
    cJSON *storage = build_storage(snapshot);
    cJSON *network = build_network(snapshot);
    cJSON *llm = build_llm(snapshot);
    cJSON *agent = build_agent(snapshot);
    cJSON *services = build_services(snapshot);
    cJSON *runtime_diag = build_runtime_diag();
    esp_err_t err = ESP_ERR_NO_MEM;

    if (!metadata || !report || !device || !memory || !processor || !storage ||
        !network || !llm || !agent || !services || !runtime_diag) {
        goto cleanup;
    }
    cJSON_AddNumberToObject(root, "schema_version", STATUS_SCHEMA_VERSION);
    http_server_json_add_string(root, "boot_id", http_server_ctx()->boot_id);
    cJSON_AddItemToObject(root, "snapshot", metadata);
    metadata = NULL;
    cJSON_AddBoolToObject(report, "redacted", false);
    cJSON_AddItemToObject(root, "report", report);
    report = NULL;
    add_legacy_root_fields(root, snapshot);
    cJSON_AddItemToObject(root, "device", device);
    device = NULL;
    cJSON_AddItemToObject(root, "memory", memory);
    memory = NULL;
    cJSON_AddItemToObject(root, "processor", processor);
    processor = NULL;
    cJSON_AddItemToObject(root, "storage", storage);
    storage = NULL;
    cJSON_AddItemToObject(root, "network", network);
    network = NULL;
    cJSON_AddItemToObject(root, "llm", llm);
    llm = NULL;
    cJSON_AddItemToObject(root, "agent", agent);
    agent = NULL;
    cJSON_AddItemToObject(root, "services", services);
    services = NULL;
    cJSON_AddItemToObject(root, "runtime_diag", runtime_diag);
    runtime_diag = NULL;
    /* Profiling is null while the mode is disabled; when enabled the object is
     * built from the profile ring outside the status snapshot lock. */
    if (claw_llm_profile_is_enabled()) {
        cJSON *profiling = build_profiling_object();

        if (!profiling) {
            goto cleanup;
        }
        cJSON_AddItemToObject(root, "profiling", profiling);
    } else {
        cJSON_AddNullToObject(root, "profiling");
    }
    err = ESP_OK;

cleanup:
    cJSON_Delete(runtime_diag);
    cJSON_Delete(metadata);
    cJSON_Delete(report);
    cJSON_Delete(device);
    cJSON_Delete(memory);
    cJSON_Delete(processor);
    cJSON_Delete(storage);
    cJSON_Delete(network);
    cJSON_Delete(llm);
    cJSON_Delete(agent);
    cJSON_Delete(services);
    return err;
}

static esp_err_t send_service_unavailable(httpd_req_t *req, const char *message)
{
    httpd_resp_set_status(req, "503 Service Unavailable");
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, message);
}

static esp_err_t status_handler(httpd_req_t *req)
{
    status_snapshot_t *snapshot;
    cJSON *root;
    esp_err_t err;

    if (!http_server_auth_require(req)) return ESP_OK;

    snapshot = heap_caps_malloc_prefer(sizeof(*snapshot),
                                       STATUS_ALLOC_PREFER_COUNT,
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                       MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!snapshot) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    if (!http_server_status_snapshot_get(snapshot)) {
        free(snapshot);
        return send_service_unavailable(req, "Status snapshot is initializing");
    }

    root = cJSON_CreateObject();
    if (!root) {
        free(snapshot);
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    err = build_status_json(root, snapshot, status_query_wants_tasks(req));
    free(snapshot);
    if (err != ESP_OK) {
        cJSON_Delete(root);
        httpd_resp_send_500(req);
        return err;
    }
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


/* ------------------------------------------------------------------------- */
/* Profiling diagnostics API                                                 */
/* ------------------------------------------------------------------------- */

/* GET returns the same object /api/status embeds, or JSON null while the mode
 * is disabled (the contract value for "profiling" in that state). */
static esp_err_t profiling_get_handler(httpd_req_t *req)
{
    cJSON *root;

    if (!http_server_auth_require(req)) return ESP_OK;

    root = claw_llm_profile_is_enabled() ? build_profiling_object() : cJSON_CreateNull();
    if (!root) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    return http_server_send_json_response(req, root);
}

/* POST {"enabled": true|false} toggles recording. The mode never disables
 * itself and is not persisted, so it lasts until the next reboot. Disabling
 * drops the retained samples (claw_llm_profile_set_enabled does that). */
static esp_err_t profiling_post_handler(httpd_req_t *req)
{
    cJSON *root = NULL;
    cJSON *enabled_item;
    bool enabled;

    if (!http_server_auth_require(req)) return ESP_OK;
    if (http_server_parse_json_body(req, &root) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON request");
    }
    enabled_item = cJSON_GetObjectItemCaseSensitive(root, "enabled");
    if (!cJSON_IsBool(enabled_item)) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                   "Body must be {\"enabled\": true|false}");
    }
    enabled = cJSON_IsTrue(enabled_item);
    cJSON_Delete(root);
    claw_llm_profile_set_enabled(enabled);

    root = cJSON_CreateObject();
    if (!root) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddBoolToObject(root, "enabled", claw_llm_profile_is_enabled());
    return http_server_send_json_response(req, root);
}

/* DELETE drops the retained samples; the enabled flag is unchanged. */
static esp_err_t profiling_delete_handler(httpd_req_t *req)
{
    cJSON *root;

    if (!http_server_auth_require(req)) return ESP_OK;

    claw_llm_profile_reset();
    root = cJSON_CreateObject();
    if (!root) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddBoolToObject(root, "ok", true);
    return http_server_send_json_response(req, root);
}


/* Authenticated, side-effect-free allocator hook test. A request far larger
 * than Internal RAM must be rejected without touching user data or tasks. */
static esp_err_t oom_test_handler(httpd_req_t *req)
{
    if (!http_server_auth_require(req)) return ESP_OK;
    http_server_runtime_diag_t before, after;
    http_server_runtime_diag_snapshot(&before);
    size_t requested = 64U * 1024U * 1024U;
    void *probe = heap_caps_malloc(requested, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    bool allocated = probe != NULL;
    free(probe);
    http_server_runtime_diag_snapshot(&after);

    cJSON *root = cJSON_CreateObject();
    if (!root) return httpd_resp_send_500(req);
    cJSON_AddNumberToObject(root, "requested_bytes", requested);
    cJSON_AddBoolToObject(root, "allocated", allocated);
    cJSON_AddNumberToObject(root, "failures_before", before.current.alloc_failures);
    cJSON_AddNumberToObject(root, "failures_after", after.current.alloc_failures);
    cJSON_AddNumberToObject(root, "last_size", after.current.last_alloc_size);
    cJSON_AddNumberToObject(root, "last_caps", after.current.last_alloc_caps);
    cJSON_AddNumberToObject(root, "largest_internal", after.current.largest_internal);
    cJSON_AddNumberToObject(root, "free_dma", after.current.free_dma);
    return http_server_send_json_response(req, root);
}

esp_err_t http_server_register_status_routes(httpd_handle_t server)
{
    const httpd_uri_t handlers[] = {
        { .uri = "/api/status", .method = HTTP_GET, .handler = status_handler },
        { .uri = "/api/restart", .method = HTTP_POST, .handler = restart_handler },
        { .uri = "/api/diagnostics/profiling", .method = HTTP_GET, .handler = profiling_get_handler },
        { .uri = "/api/diagnostics/profiling", .method = HTTP_POST, .handler = profiling_post_handler },
        { .uri = "/api/diagnostics/profiling", .method = HTTP_DELETE, .handler = profiling_delete_handler },
        { .uri = "/api/diagnostics/oom-test", .method = HTTP_POST, .handler = oom_test_handler },
    };

    for (size_t i = 0; i < sizeof(handlers) / sizeof(handlers[0]); i++) {
        esp_err_t err = httpd_register_uri_handler(server, &handlers[i]);
        if (err != ESP_OK) return err;
    }
    return http_server_status_collector_start();
}
