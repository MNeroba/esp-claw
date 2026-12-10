/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Pure definition <-> scheduler linkage policy and mutation ordering for
 * AUTO-02.
 *
 * An Automation definition and its `auto_<id>` scheduler entry are two durable
 * records. A successful API action must leave both consistent, or leave an
 * explicit recoverable journal entry; it must never claim success while the
 * scheduler still holds the previous state. The classifier below compares the
 * definition revision, the managed-revision marker stored with the scheduler
 * entry, the schedule fields and the pause runtime status:
 *
 *   - a legacy entry without `managed_revision` is `unproven`, not silently
 *     considered equal; reconciliation writes the marker explicitly;
 *   - an unreadable side is `unreadable`; dispatch fails closed and startup
 *     only reports it;
 *   - an orphan managed entry is reported and never deleted, because the
 *     missing definition file may itself be an I/O error;
 *   - a mismatch is repaired with the scheduler update path, which preserves
 *     run/missed counters and leaves legacy entries untouched.
 *
 * The mutation executor applies the write ordering used by the Automation
 * Manager: journal -> definition -> scheduler sync/verify -> commit, with a
 * definition rollback on failure. Host tests inject a failure at every step.
 *
 * This unit is independent from ESP-IDF logging/FreeRTOS; only the public
 * definition type and esp_err_t are used.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "claw_automation.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CLAW_AUTOMATION_LINK_SCAN_MAX 64

typedef enum {
    /** Both records exist and describe the same revision/state. */
    CLAW_AUTOMATION_LINK_OK = 0,
    /** The definition exists but its managed scheduler entry is missing. */
    CLAW_AUTOMATION_LINK_MISSING,
    /** A managed scheduler entry exists without a readable definition. */
    CLAW_AUTOMATION_LINK_ORPHAN,
    /** Schedule fields or the enabled flag differ. */
    CLAW_AUTOMATION_LINK_SCHEDULE_MISMATCH,
    /** The scheduler entry was not synced from this definition revision. */
    CLAW_AUTOMATION_LINK_REVISION_MISMATCH,
    /** The paused runtime status differs from the definition. */
    CLAW_AUTOMATION_LINK_RUNTIME_MISMATCH,
    /** A legacy entry without `managed_revision`; linkage is not proven. */
    CLAW_AUTOMATION_LINK_UNPROVEN,
    /** One side could not be read; never guess the missing value. */
    CLAW_AUTOMATION_LINK_UNREADABLE,
} claw_automation_link_state_t;

typedef struct {
    uint32_t revision;
    bool enabled;
    bool paused;
} claw_automation_link_def_view_t;

typedef struct {
    /** A scheduler entry with this managed id exists. */
    bool present;
    /** The entry was readable. False is UNREADABLE, not absent. */
    bool readable;
    /** `managed_revision` stored with the entry; 0 = legacy/unproven. */
    uint32_t managed_revision;
    /** The scheduler item fields match the definition-built item. */
    bool definition_matches;
    /** The scheduler item's enabled flag. */
    bool item_enabled;
    /** The scheduler runtime status is PAUSED. */
    bool status_paused;
} claw_automation_link_sched_view_t;

typedef enum {
    CLAW_AUTOMATION_LINK_ACTION_NONE = 0,
    /** Add the missing managed entry (preserves legacy entries). */
    CLAW_AUTOMATION_LINK_ACTION_ADD,
    /** Update the entry from the definition, preserving counters. */
    CLAW_AUTOMATION_LINK_ACTION_SYNC,
    /** Report only: never delete or rewrite ambiguous user state. */
    CLAW_AUTOMATION_LINK_ACTION_REPORT,
} claw_automation_link_action_t;

claw_automation_link_state_t claw_automation_link_classify(
    bool definition_present,
    const claw_automation_link_def_view_t *definition,
    const claw_automation_link_sched_view_t *scheduler);

claw_automation_link_action_t claw_automation_link_action_for(
    claw_automation_link_state_t state);

/**
 * Scheduled dispatch is allowed only for a fully linked or legacy-unproven
 * entry. A mismatch, orphan or unreadable state fails closed.
 */
bool claw_automation_link_dispatch_allowed(claw_automation_link_state_t state);

/** True when the state must be surfaced to operators (not silently repaired). */
bool claw_automation_link_reportable(claw_automation_link_state_t state);

const char *claw_automation_link_state_name(claw_automation_link_state_t state);

/** Optimistic revision check; expected 0 means "no revision supplied". */
bool claw_automation_link_revision_matches(uint32_t current_revision,
                                           uint32_t expected_revision);

typedef enum {
    CLAW_AUTOMATION_LINK_DISPATCH_REJECT = 0,
    CLAW_AUTOMATION_LINK_DISPATCH_QUEUE,
} claw_automation_link_dispatch_decision_t;

/**
 * Decide whether a scheduler event may be queued by the Automation Manager.
 * `duplicate` is the manager queue's duplicate-automation guard; it is checked
 * before the RAM reservation, which remains the authoritative race-free guard.
 */
claw_automation_link_dispatch_decision_t claw_automation_link_dispatch_decide(
    bool definition_known,
    bool enabled,
    bool paused,
    bool manual,
    claw_automation_link_state_t state,
    bool duplicate);

/* ---- coordinated mutation --------------------------------------------- */

typedef enum {
    CLAW_AUTOMATION_MUTATION_CREATE = 0,
    CLAW_AUTOMATION_MUTATION_UPDATE,
    CLAW_AUTOMATION_MUTATION_ENABLE,
    CLAW_AUTOMATION_MUTATION_DISABLE,
    CLAW_AUTOMATION_MUTATION_PAUSE,
    CLAW_AUTOMATION_MUTATION_RESUME,
    CLAW_AUTOMATION_MUTATION_DELETE,
} claw_automation_mutation_t;

typedef struct {
    void *ctx;
    /** Write the target definition/instruction into the transaction journal. */
    esp_err_t (*begin_txn)(void *ctx,
                           const claw_automation_def_t *def,
                           const char *instruction);
    /** Remove the transaction journal after a verified mutation. */
    esp_err_t (*commit_txn)(void *ctx, const char *id);
    /** Persist the definition and its separate instruction file. */
    esp_err_t (*save_def)(void *ctx,
                          const claw_automation_def_t *def,
                          const char *instruction);
    esp_err_t (*delete_def)(void *ctx, const char *id);
    /** Add/update the managed scheduler entry, pause/resume it and verify it. */
    esp_err_t (*sync_scheduler)(void *ctx, const claw_automation_def_t *def);
    esp_err_t (*remove_scheduler)(void *ctx, const char *id);
} claw_automation_mutation_ops_t;

typedef struct {
    /** A transaction journal remains and boot must reconcile it. */
    bool journal_open;
    /** The previous definition was restored after a failed mutation. */
    bool rolled_back;
    /** Rollback itself failed; state may diverge until boot reconciliation. */
    bool rollback_failed;
} claw_automation_mutation_report_t;

/**
 * Apply one definition mutation with the journal-ordering above.
 *
 * For CREATE, @p target holds the new definition and @p previous is ignored.
 * For UPDATE/ENABLE/DISABLE/PAUSE/RESUME, @p previous is the definition read
 * before the change and is restored when the scheduler sync fails. DELETE
 * removes the scheduler entry first (NOT_FOUND is treated as already removed by
 * the caller hook), then the journal, then the definition; a failure never
 * reports success.
 *
 * Returns the original (or write) error, never ESP_OK for a partial mutation.
 * @p out is optional and always initialized.
 */
esp_err_t claw_automation_link_mutate(const claw_automation_mutation_ops_t *ops,
                                      void *ctx,
                                      claw_automation_mutation_t mutation,
                                      const char *id,
                                      const claw_automation_def_t *previous,
                                      const char *previous_instruction,
                                      const claw_automation_def_t *target,
                                      const char *instruction,
                                      claw_automation_mutation_report_t *out);

#ifdef __cplusplus
}
#endif
