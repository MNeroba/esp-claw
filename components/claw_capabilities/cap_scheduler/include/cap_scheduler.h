/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "claw_automation_acceptance.h"
#include "claw_event_publisher.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CAP_SCHEDULER_ID_LEN 64
#define CAP_SCHEDULER_EXPR_LEN 64
#define CAP_SCHEDULER_EVENT_TYPE_LEN 32
#define CAP_SCHEDULER_EVENT_KEY_LEN 96
#define CAP_SCHEDULER_CHANNEL_LEN 16
#define CAP_SCHEDULER_CHAT_ID_LEN 96
#define CAP_SCHEDULER_CONTENT_TYPE_LEN 24
#define CAP_SCHEDULER_SESSION_POLICY_LEN 24
#define CAP_SCHEDULER_TEXT_LEN 256
#define CAP_SCHEDULER_PAYLOAD_LEN 512

typedef enum {
    CAP_SCHEDULER_ITEM_ONCE = 0,
    CAP_SCHEDULER_ITEM_INTERVAL = 1,
    CAP_SCHEDULER_ITEM_CRON = 2,
} cap_scheduler_item_kind_t;

typedef enum {
    CAP_SCHEDULER_STATUS_SCHEDULED = 0,
    CAP_SCHEDULER_STATUS_PAUSED = 1,
    CAP_SCHEDULER_STATUS_RUNNING = 2,
    CAP_SCHEDULER_STATUS_COMPLETED = 3,
    CAP_SCHEDULER_STATUS_ERROR = 4,
    CAP_SCHEDULER_STATUS_DISABLED = 5,
} cap_scheduler_status_t;

typedef struct {
    char id[CAP_SCHEDULER_ID_LEN];
    bool enabled;
    cap_scheduler_item_kind_t kind;
    int64_t start_at_ms;
    int64_t end_at_ms;
    int64_t interval_ms;
    char cron_expr[CAP_SCHEDULER_EXPR_LEN];
    char event_type[CAP_SCHEDULER_EVENT_TYPE_LEN];
    char event_key[CAP_SCHEDULER_EVENT_KEY_LEN];
    char source_channel[CAP_SCHEDULER_CHANNEL_LEN];
    char chat_id[CAP_SCHEDULER_CHAT_ID_LEN];
    char content_type[CAP_SCHEDULER_CONTENT_TYPE_LEN];
    char session_policy[CAP_SCHEDULER_SESSION_POLICY_LEN];
    char text[CAP_SCHEDULER_TEXT_LEN];
    char payload_json[CAP_SCHEDULER_PAYLOAD_LEN];
    int max_runs;
    /**
     * Revision of the owning Automation definition this managed entry was
     * synced from. 0 means a legacy/unjournaled entry and must not be treated
     * as a proven match. Ordinary (non-automation) schedules keep 0.
     */
    uint32_t managed_revision;
} cap_scheduler_item_t;

typedef struct {
    cap_scheduler_item_t item;
    cap_scheduler_status_t status;
    int64_t next_fire_ms;
    int64_t last_fire_ms;
    int64_t last_success_ms;
    int run_count;
    int missed_count;
    esp_err_t last_error_code;
} cap_scheduler_snapshot_t;

/**
 * Durable acceptance record of the latest occurrence of one schedule.
 * `state` is the AUTO-01 contract: OWNED means the scheduler wrote this record
 * before publishing; PUBLISHED means only the event-router handoff succeeded;
 * DISPATCHED means the Automation Manager persisted its queued execution;
 * REJECTED/UNCERTAIN are reported, never retried automatically.
 */
typedef struct {
    uint32_t seq;
    int64_t planned_time_ms;
    char event_id[CLAW_AUTOMATION_ACCEPT_EVENT_ID_LEN];
    claw_automation_accept_state_t state;
    esp_err_t error_code;
} cap_scheduler_acceptance_t;

typedef claw_event_publish_fn cap_scheduler_publish_fn;

typedef struct {
    const char *schedules_path;
    const char *recovery_schedules_path;
    uint32_t tick_ms;
    uint32_t max_items;
    uint32_t task_stack_size;
    UBaseType_t task_priority;
    BaseType_t task_core;
    claw_event_publish_fn publish_event;
    bool persist_after_fire;
} cap_scheduler_config_t;

esp_err_t cap_scheduler_register_group(void);
esp_err_t cap_scheduler_init(const cap_scheduler_config_t *config);
esp_err_t cap_scheduler_start(void);
esp_err_t cap_scheduler_stop(void);
esp_err_t cap_scheduler_reload(void);
esp_err_t cap_scheduler_add(const cap_scheduler_item_t *item);
esp_err_t cap_scheduler_update(const cap_scheduler_item_t *item);
esp_err_t cap_scheduler_remove(const char *id);
esp_err_t cap_scheduler_enable(const char *id, bool enabled);
esp_err_t cap_scheduler_pause(const char *id);
esp_err_t cap_scheduler_resume(const char *id);
esp_err_t cap_scheduler_trigger_now(const char *id);
esp_err_t cap_scheduler_get_snapshot(const char *id, cap_scheduler_snapshot_t *out);
esp_err_t cap_scheduler_list_json(char *buf, size_t size);
/** Read the number of registered schedules without allocating or rendering JSON. */
esp_err_t cap_scheduler_get_counts(uint32_t *out_total, uint32_t *out_enabled);
/**
 * @brief Read real slot usage.
 *
 * @param out_used     Occupied scheduler slots (managed + legacy entries).
 * @param out_max      Configured slot capacity.
 * @param out_managed  Occupied slots owned by the Automation Manager (`auto_*`).
 */
esp_err_t cap_scheduler_get_capacity(uint32_t *out_used,
                                     uint32_t *out_max,
                                     uint32_t *out_managed);
esp_err_t cap_scheduler_get_state_json(const char *id, char *buf, size_t size);
/**
 * @brief Read the durable acceptance record of the latest occurrence.
 *
 * `NONE` means no proof exists (legacy entry or never fired). Do not interpret
 * a scheduler success as execution: only `PUBLISHED`/`DISPATCHED` satisfy the
 * acknowledgment contract, and `DISPATCHED` is still not delivery.
 */
esp_err_t cap_scheduler_get_acceptance(const char *id, cap_scheduler_acceptance_t *out);
/**
 * @brief Report the Automation Manager's durable-queue outcome for an event.
 *
 * Matched by the scheduler-generated event id (`sch-...`). `result` is the
 * manager's durable queue result; `ESP_OK` marks the occurrence DISPATCHED,
 * any other value marks it REJECTED. Returns ESP_ERR_NOT_FOUND when the event
 * does not belong to a current acceptance record; nothing is guessed.
 */
esp_err_t cap_scheduler_note_dispatch(const char *event_id, esp_err_t result);
/** Visit managed (`auto_*`) scheduler entries without rendering JSON. */
typedef esp_err_t (*cap_scheduler_managed_visit_fn)(const cap_scheduler_snapshot_t *snapshot,
                                                    void *ctx);
esp_err_t cap_scheduler_for_each_managed(cap_scheduler_managed_visit_fn visit, void *ctx);
/**
 * @brief Compute the next @p count fire times for an item without storing it.
 *
 * Uses the same cron/interval/once logic as the runtime scheduler and the
 * device's local time (TZ), so DST transitions follow the configured zone.
 */
esp_err_t cap_scheduler_preview_next(const cap_scheduler_item_t *item,
                                     int64_t anchor_ms,
                                     size_t count,
                                     int64_t *out_ms,
                                     size_t *out_count);
esp_err_t cap_scheduler_handle_time_sync(void);

#ifdef __cplusplus
}
#endif
