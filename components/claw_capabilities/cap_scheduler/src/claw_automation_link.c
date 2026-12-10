/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Pure AUTO-02 linkage policy and mutation ordering. See the header.
 */
#include "claw_automation_link.h"

#include <string.h>

static const char *const LINK_STATE_NAMES[] = {
    [CLAW_AUTOMATION_LINK_OK] = "ok",
    [CLAW_AUTOMATION_LINK_MISSING] = "missing",
    [CLAW_AUTOMATION_LINK_ORPHAN] = "orphan",
    [CLAW_AUTOMATION_LINK_SCHEDULE_MISMATCH] = "schedule_mismatch",
    [CLAW_AUTOMATION_LINK_REVISION_MISMATCH] = "revision_mismatch",
    [CLAW_AUTOMATION_LINK_RUNTIME_MISMATCH] = "runtime_mismatch",
    [CLAW_AUTOMATION_LINK_UNPROVEN] = "unproven",
    [CLAW_AUTOMATION_LINK_UNREADABLE] = "unreadable",
};

claw_automation_link_state_t claw_automation_link_classify(
    bool definition_present,
    const claw_automation_link_def_view_t *definition,
    const claw_automation_link_sched_view_t *scheduler)
{
    if (!scheduler) {
        return CLAW_AUTOMATION_LINK_UNREADABLE;
    }
    if (!definition_present) {
        return scheduler->present ? CLAW_AUTOMATION_LINK_ORPHAN :
               CLAW_AUTOMATION_LINK_OK;
    }
    if (!definition) {
        return CLAW_AUTOMATION_LINK_UNREADABLE;
    }
    if (!scheduler->present) {
        return CLAW_AUTOMATION_LINK_MISSING;
    }
    if (!scheduler->readable) {
        return CLAW_AUTOMATION_LINK_UNREADABLE;
    }
    /* Compare what both records actually say before trusting a revision mark:
     * a legacy entry without a marker must still match its definition. */
    if (!scheduler->definition_matches) {
        return CLAW_AUTOMATION_LINK_SCHEDULE_MISMATCH;
    }
    if (scheduler->item_enabled != (definition->enabled && !definition->paused)) {
        return CLAW_AUTOMATION_LINK_SCHEDULE_MISMATCH;
    }
    if (scheduler->managed_revision == 0) {
        /* Pre-AUTO-02 entries have no managed revision. They are readable and
         * field-compatible, but linkage is not proven until reconciliation
         * writes the marker; this is reported, not guessed as OK. */
        return CLAW_AUTOMATION_LINK_UNPROVEN;
    }
    if (scheduler->managed_revision != definition->revision) {
        return CLAW_AUTOMATION_LINK_REVISION_MISMATCH;
    }
    if (scheduler->status_paused != definition->paused) {
        return CLAW_AUTOMATION_LINK_RUNTIME_MISMATCH;
    }
    return CLAW_AUTOMATION_LINK_OK;
}

claw_automation_link_action_t claw_automation_link_action_for(
    claw_automation_link_state_t state)
{
    switch (state) {
    case CLAW_AUTOMATION_LINK_OK:
        return CLAW_AUTOMATION_LINK_ACTION_NONE;
    case CLAW_AUTOMATION_LINK_MISSING:
        return CLAW_AUTOMATION_LINK_ACTION_ADD;
    case CLAW_AUTOMATION_LINK_SCHEDULE_MISMATCH:
    case CLAW_AUTOMATION_LINK_REVISION_MISMATCH:
    case CLAW_AUTOMATION_LINK_RUNTIME_MISMATCH:
    case CLAW_AUTOMATION_LINK_UNPROVEN:
        return CLAW_AUTOMATION_LINK_ACTION_SYNC;
    case CLAW_AUTOMATION_LINK_ORPHAN:
    case CLAW_AUTOMATION_LINK_UNREADABLE:
    default:
        return CLAW_AUTOMATION_LINK_ACTION_REPORT;
    }
}

bool claw_automation_link_dispatch_allowed(claw_automation_link_state_t state)
{
    /* UNPROVEN keeps pre-AUTO-02 automations working until the startup scan
     * writes their managed revision. Everything else must be proven. */
    return state == CLAW_AUTOMATION_LINK_OK ||
           state == CLAW_AUTOMATION_LINK_UNPROVEN;
}

bool claw_automation_link_reportable(claw_automation_link_state_t state)
{
    return state == CLAW_AUTOMATION_LINK_ORPHAN ||
           state == CLAW_AUTOMATION_LINK_UNREADABLE ||
           state == CLAW_AUTOMATION_LINK_SCHEDULE_MISMATCH ||
           state == CLAW_AUTOMATION_LINK_REVISION_MISMATCH ||
           state == CLAW_AUTOMATION_LINK_RUNTIME_MISMATCH ||
           state == CLAW_AUTOMATION_LINK_UNPROVEN;
}

const char *claw_automation_link_state_name(claw_automation_link_state_t state)
{
    switch (state) {
    case CLAW_AUTOMATION_LINK_OK:
    case CLAW_AUTOMATION_LINK_MISSING:
    case CLAW_AUTOMATION_LINK_ORPHAN:
    case CLAW_AUTOMATION_LINK_SCHEDULE_MISMATCH:
    case CLAW_AUTOMATION_LINK_REVISION_MISMATCH:
    case CLAW_AUTOMATION_LINK_RUNTIME_MISMATCH:
    case CLAW_AUTOMATION_LINK_UNPROVEN:
    case CLAW_AUTOMATION_LINK_UNREADABLE:
        return LINK_STATE_NAMES[state];
    default:
        return "invalid";
    }
}

bool claw_automation_link_revision_matches(uint32_t current_revision,
                                           uint32_t expected_revision)
{
    return expected_revision == 0 || current_revision == expected_revision;
}

claw_automation_link_dispatch_decision_t claw_automation_link_dispatch_decide(
    bool definition_known,
    bool enabled,
    bool paused,
    bool manual,
    claw_automation_link_state_t state,
    bool duplicate)
{
    if (!definition_known) {
        return CLAW_AUTOMATION_LINK_DISPATCH_REJECT;
    }
    if (!claw_automation_link_dispatch_allowed(state)) {
        return CLAW_AUTOMATION_LINK_DISPATCH_REJECT;
    }
    if (!manual && (!enabled || paused)) {
        return CLAW_AUTOMATION_LINK_DISPATCH_REJECT;
    }
    if (duplicate) {
        return CLAW_AUTOMATION_LINK_DISPATCH_REJECT;
    }
    return CLAW_AUTOMATION_LINK_DISPATCH_QUEUE;
}

static esp_err_t mutation_rollback(const claw_automation_mutation_ops_t *ops,
                                   void *ctx,
                                   const char *id,
                                   const claw_automation_def_t *previous,
                                   const char *previous_instruction,
                                   claw_automation_mutation_report_t *report)
{
    if (!previous) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ops->save_def(ctx, previous,
                                  previous_instruction ? previous_instruction : "");
    if (err != ESP_OK) {
        if (report) {
            report->rollback_failed = true;
            report->journal_open = true;
        }
        return err;
    }
    if (ops->commit_txn(ctx, id) != ESP_OK) {
        if (report) {
            report->journal_open = true;
        }
        return ESP_OK;
    }
    if (report) {
        report->rolled_back = true;
        report->journal_open = false;
    }
    return ESP_OK;
}

static esp_err_t mutation_rollback_create(const claw_automation_mutation_ops_t *ops,
                                          void *ctx,
                                          const char *id,
                                          claw_automation_mutation_report_t *report)
{
    esp_err_t err = ops->delete_def(ctx, id);

    if (err != ESP_OK) {
        if (report) {
            report->rollback_failed = true;
            report->journal_open = true;
        }
        return err;
    }
    if (ops->commit_txn(ctx, id) != ESP_OK) {
        if (report) {
            report->journal_open = true;
        }
        return ESP_OK;
    }
    if (report) {
        report->rolled_back = true;
        report->journal_open = false;
    }
    return ESP_OK;
}

static bool mutation_has_target(claw_automation_mutation_t mutation)
{
    return mutation == CLAW_AUTOMATION_MUTATION_CREATE ||
           mutation == CLAW_AUTOMATION_MUTATION_UPDATE ||
           mutation == CLAW_AUTOMATION_MUTATION_ENABLE ||
           mutation == CLAW_AUTOMATION_MUTATION_DISABLE ||
           mutation == CLAW_AUTOMATION_MUTATION_PAUSE ||
           mutation == CLAW_AUTOMATION_MUTATION_RESUME;
}

esp_err_t claw_automation_link_mutate(const claw_automation_mutation_ops_t *ops,
                                      void *ctx,
                                      claw_automation_mutation_t mutation,
                                      const char *id,
                                      const claw_automation_def_t *previous,
                                      const char *previous_instruction,
                                      const claw_automation_def_t *target,
                                      const char *instruction,
                                      claw_automation_mutation_report_t *out)
{
    if (out) {
        memset(out, 0, sizeof(*out));
    }
    if (!ops || !id || !id[0] || !ops->begin_txn || !ops->commit_txn ||
            !ops->save_def || !ops->delete_def || !ops->sync_scheduler ||
            !ops->remove_scheduler) {
        return ESP_ERR_INVALID_ARG;
    }

    if (mutation == CLAW_AUTOMATION_MUTATION_DELETE) {
        /* The scheduler entry goes first: a crash before the definition delete
         * leaves a re-addable definition, never a ghost schedule that survived
         * a reported-successful delete. */
        esp_err_t err = ops->remove_scheduler(ctx, id);

        if (err != ESP_OK) {
            return err;
        }
        err = ops->commit_txn(ctx, id);
        if (err != ESP_OK) {
            if (out) {
                out->journal_open = true;
            }
            return err;
        }
        return ops->delete_def(ctx, id);
    }

    if (!mutation_has_target(mutation) || !target) {
        return ESP_ERR_INVALID_ARG;
    }
    if (mutation != CLAW_AUTOMATION_MUTATION_CREATE && !previous) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ops->begin_txn(ctx, target, instruction ? instruction : "");

    if (err != ESP_OK) {
        return err;
    }
    if (out) {
        out->journal_open = true;
    }
    err = ops->save_def(ctx, target, instruction ? instruction : "");
    if (err == ESP_OK) {
        err = ops->sync_scheduler(ctx, target);
    }
    if (err != ESP_OK) {
        /* Report fields already record whether the rollback completed or left
         * the journal for boot reconciliation. The original error is the
         * actionable result for the caller. */
        if (mutation == CLAW_AUTOMATION_MUTATION_CREATE) {
            (void)mutation_rollback_create(ops, ctx, id, out);
        } else {
            (void)mutation_rollback(ops, ctx, id, previous,
                                    previous_instruction, out);
        }
        return err;
    }
    if (ops->commit_txn(ctx, id) != ESP_OK) {
        /* The verified state is consistent; the journal is replayed by boot
         * reconciliation and refreshes the same target. This is the explicit
         * recoverable-pending-transaction outcome. */
        if (out) {
            out->journal_open = true;
        }
        return ESP_OK;
    }
    if (out) {
        out->journal_open = false;
    }
    return ESP_OK;
}
