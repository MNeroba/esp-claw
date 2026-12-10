/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Deterministic host tests for the AUTO-02 definition <-> scheduler link
 * policy and coordinated mutation ordering. The production translation unit
 * (src/claw_automation_link.c) is compiled as-is with stub ESP-IDF types.
 */
#include "claw_automation_link.h"

#include <stdio.h>
#include <string.h>

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,             \
                    #condition);                                                \
            return 1;                                                           \
        }                                                                       \
    } while (0)

static claw_automation_def_t make_def(const char *id, uint32_t revision,
                                      bool enabled, bool paused)
{
    claw_automation_def_t def = {0};

    snprintf(def.id, sizeof(def.id), "%s", id);
    snprintf(def.name, sizeof(def.name), "name-%s", id);
    def.revision = revision;
    def.enabled = enabled;
    def.paused = paused;
    return def;
}

static claw_automation_link_def_view_t def_view(bool enabled, bool paused,
                                                uint32_t revision)
{
    claw_automation_link_def_view_t view = {
        .revision = revision,
        .enabled = enabled,
        .paused = paused,
    };

    return view;
}

static claw_automation_link_sched_view_t sched_view(bool present, bool readable,
                                                    uint32_t revision,
                                                    bool definition_matches,
                                                    bool item_enabled,
                                                    bool status_paused)
{
    claw_automation_link_sched_view_t view = {
        .present = present,
        .readable = readable,
        .managed_revision = revision,
        .definition_matches = definition_matches,
        .item_enabled = item_enabled,
        .status_paused = status_paused,
    };

    return view;
}

static int test_classify(void)
{
    claw_automation_link_def_view_t def = def_view(true, false, 3);
    claw_automation_link_sched_view_t sched = sched_view(true, true, 3, true, true, false);

    CHECK(claw_automation_link_classify(true, &def, &sched) ==
          CLAW_AUTOMATION_LINK_OK);

    /* A legacy entry with no managed revision is not silently equal. */
    sched = sched_view(true, true, 0, true, true, false);
    CHECK(claw_automation_link_classify(true, &def, &sched) ==
          CLAW_AUTOMATION_LINK_UNPROVEN);

    /* Restart after a definition update: the marker is behind. */
    sched = sched_view(true, true, 2, true, true, false);
    CHECK(claw_automation_link_classify(true, &def, &sched) ==
          CLAW_AUTOMATION_LINK_REVISION_MISMATCH);

    /* Enable/pause divergence: item or runtime status differ. */
    sched = sched_view(true, true, 3, true, false, false);
    CHECK(claw_automation_link_classify(true, &def, &sched) ==
          CLAW_AUTOMATION_LINK_SCHEDULE_MISMATCH);
    sched = sched_view(true, true, 3, true, true, true);
    CHECK(claw_automation_link_classify(true, &def, &sched) ==
          CLAW_AUTOMATION_LINK_RUNTIME_MISMATCH);
    sched = sched_view(true, true, 3, false, true, false);
    CHECK(claw_automation_link_classify(true, &def, &sched) ==
          CLAW_AUTOMATION_LINK_SCHEDULE_MISMATCH);

    /* Paused definition: item disabled and runtime status paused is OK. */
    claw_automation_link_def_view_t paused_def = def_view(true, true, 4);
    claw_automation_link_sched_view_t paused_sched =
        sched_view(true, true, 4, true, false, true);

    CHECK(claw_automation_link_classify(true, &paused_def, &paused_sched) ==
          CLAW_AUTOMATION_LINK_OK);

    /* Missing/orphan/unreadable states are distinct. */
    sched = sched_view(false, true, 0, false, false, false);
    CHECK(claw_automation_link_classify(true, &def, &sched) ==
          CLAW_AUTOMATION_LINK_MISSING);
    sched = sched_view(true, true, 0, true, true, false);
    CHECK(claw_automation_link_classify(false, NULL, &sched) ==
          CLAW_AUTOMATION_LINK_ORPHAN);
    sched = sched_view(true, false, 0, false, false, false);
    CHECK(claw_automation_link_classify(true, &def, &sched) ==
          CLAW_AUTOMATION_LINK_UNREADABLE);
    sched = sched_view(false, true, 0, false, false, false);
    CHECK(claw_automation_link_classify(false, NULL, &sched) ==
          CLAW_AUTOMATION_LINK_OK);
    CHECK(claw_automation_link_classify(true, &def, NULL) ==
          CLAW_AUTOMATION_LINK_UNREADABLE);
    return 0;
}

static int test_actions_and_dispatch_policy(void)
{
    CHECK(claw_automation_link_action_for(CLAW_AUTOMATION_LINK_OK) ==
          CLAW_AUTOMATION_LINK_ACTION_NONE);
    CHECK(claw_automation_link_action_for(CLAW_AUTOMATION_LINK_MISSING) ==
          CLAW_AUTOMATION_LINK_ACTION_ADD);
    CHECK(claw_automation_link_action_for(CLAW_AUTOMATION_LINK_UNPROVEN) ==
          CLAW_AUTOMATION_LINK_ACTION_SYNC);
    CHECK(claw_automation_link_action_for(CLAW_AUTOMATION_LINK_REVISION_MISMATCH) ==
          CLAW_AUTOMATION_LINK_ACTION_SYNC);
    CHECK(claw_automation_link_action_for(CLAW_AUTOMATION_LINK_RUNTIME_MISMATCH) ==
          CLAW_AUTOMATION_LINK_ACTION_SYNC);
    CHECK(claw_automation_link_action_for(CLAW_AUTOMATION_LINK_ORPHAN) ==
          CLAW_AUTOMATION_LINK_ACTION_REPORT);
    CHECK(claw_automation_link_action_for(CLAW_AUTOMATION_LINK_UNREADABLE) ==
          CLAW_AUTOMATION_LINK_ACTION_REPORT);

    CHECK(claw_automation_link_dispatch_allowed(CLAW_AUTOMATION_LINK_OK));
    /* Legacy automations keep working until the startup scan links them. */
    CHECK(claw_automation_link_dispatch_allowed(CLAW_AUTOMATION_LINK_UNPROVEN));
    CHECK(!claw_automation_link_dispatch_allowed(CLAW_AUTOMATION_LINK_MISSING));
    CHECK(!claw_automation_link_dispatch_allowed(CLAW_AUTOMATION_LINK_ORPHAN));
    CHECK(!claw_automation_link_dispatch_allowed(CLAW_AUTOMATION_LINK_REVISION_MISMATCH));
    CHECK(!claw_automation_link_dispatch_allowed(CLAW_AUTOMATION_LINK_RUNTIME_MISMATCH));
    CHECK(!claw_automation_link_dispatch_allowed(CLAW_AUTOMATION_LINK_SCHEDULE_MISMATCH));
    CHECK(!claw_automation_link_dispatch_allowed(CLAW_AUTOMATION_LINK_UNREADABLE));

    CHECK(claw_automation_link_reportable(CLAW_AUTOMATION_LINK_ORPHAN));
    CHECK(claw_automation_link_reportable(CLAW_AUTOMATION_LINK_UNREADABLE));
    CHECK(!claw_automation_link_reportable(CLAW_AUTOMATION_LINK_OK));

    CHECK(claw_automation_link_dispatch_decide(
              true, true, false, false, CLAW_AUTOMATION_LINK_OK, false) ==
          CLAW_AUTOMATION_LINK_DISPATCH_QUEUE);
    CHECK(claw_automation_link_dispatch_decide(
              false, true, false, false, CLAW_AUTOMATION_LINK_OK, false) ==
          CLAW_AUTOMATION_LINK_DISPATCH_REJECT);
    CHECK(claw_automation_link_dispatch_decide(
              true, true, false, false, CLAW_AUTOMATION_LINK_REVISION_MISMATCH, false) ==
          CLAW_AUTOMATION_LINK_DISPATCH_REJECT);
    CHECK(claw_automation_link_dispatch_decide(
              true, false, false, false, CLAW_AUTOMATION_LINK_OK, false) ==
          CLAW_AUTOMATION_LINK_DISPATCH_REJECT);
    CHECK(claw_automation_link_dispatch_decide(
              true, true, true, false, CLAW_AUTOMATION_LINK_OK, false) ==
          CLAW_AUTOMATION_LINK_DISPATCH_REJECT);
    /* Duplicate-run prevention: the same automation may not be queued twice. */
    CHECK(claw_automation_link_dispatch_decide(
              true, true, false, false, CLAW_AUTOMATION_LINK_OK, true) ==
          CLAW_AUTOMATION_LINK_DISPATCH_REJECT);
    /* Manual Run Now is allowed even when paused; the queue guard still holds. */
    CHECK(claw_automation_link_dispatch_decide(
              true, true, true, true, CLAW_AUTOMATION_LINK_OK, false) ==
          CLAW_AUTOMATION_LINK_DISPATCH_QUEUE);
    CHECK(claw_automation_link_dispatch_decide(
              true, true, true, true, CLAW_AUTOMATION_LINK_OK, true) ==
          CLAW_AUTOMATION_LINK_DISPATCH_REJECT);

    CHECK(claw_automation_link_revision_matches(7, 7));
    CHECK(claw_automation_link_revision_matches(7, 0));
    CHECK(!claw_automation_link_revision_matches(7, 8));
    return 0;
}

/* ---- fake mutation port ------------------------------------------------ */

typedef struct {
    claw_automation_def_t current;
    char instruction[64];
    bool sched_present;
    bool def_present;
    bool journal;
    esp_err_t begin_err;
    esp_err_t save_err;
    esp_err_t sync_err;
    esp_err_t remove_err;
    esp_err_t commit_err;
    esp_err_t delete_err;
    int save_calls;
    int fail_save_call;
    char log[256];
} fake_port_t;

static void append_log(fake_port_t *fake, const char *step)
{
    size_t used = strlen(fake->log);

    snprintf(fake->log + used, sizeof(fake->log) - used, "%s%s",
             used ? "," : "", step);
}

static esp_err_t fake_begin(void *ctx, const claw_automation_def_t *def,
                            const char *instruction)
{
    fake_port_t *fake = ctx;

    append_log(fake, "begin");
    if (fake->begin_err != ESP_OK) {
        return fake->begin_err;
    }
    fake->journal = true;
    (void)def;
    (void)instruction;
    return ESP_OK;
}

static esp_err_t fake_save(void *ctx, const claw_automation_def_t *def,
                           const char *instruction)
{
    fake_port_t *fake = ctx;
    int call = fake->save_calls++;

    append_log(fake, "save");
    if (call == fake->fail_save_call) {
        return fake->save_err != ESP_OK ? fake->save_err : ESP_FAIL;
    }
    if (fake->save_err != ESP_OK) {
        return fake->save_err;
    }
    fake->current = *def;
    snprintf(fake->instruction, sizeof(fake->instruction), "%s",
             instruction ? instruction : "");
    fake->def_present = true;
    return ESP_OK;
}

static esp_err_t fake_sync(void *ctx, const claw_automation_def_t *def)
{
    fake_port_t *fake = ctx;

    append_log(fake, "sync");
    (void)def;
    return fake->sync_err;
}

static esp_err_t fake_remove(void *ctx, const char *id)
{
    fake_port_t *fake = ctx;

    append_log(fake, "remove");
    (void)id;
    if (fake->remove_err != ESP_OK) {
        return fake->remove_err;
    }
    fake->sched_present = false;
    return ESP_OK;
}

static esp_err_t fake_commit(void *ctx, const char *id)
{
    fake_port_t *fake = ctx;

    append_log(fake, "commit");
    (void)id;
    if (fake->commit_err != ESP_OK) {
        return fake->commit_err;
    }
    fake->journal = false;
    return ESP_OK;
}

static esp_err_t fake_delete(void *ctx, const char *id)
{
    fake_port_t *fake = ctx;

    append_log(fake, "delete");
    (void)id;
    if (fake->delete_err != ESP_OK) {
        return fake->delete_err;
    }
    memset(&fake->current, 0, sizeof(fake->current));
    fake->instruction[0] = '\0';
    fake->def_present = false;
    return ESP_OK;
}

static const claw_automation_mutation_ops_t FAKE_OPS = {
    .begin_txn = fake_begin,
    .commit_txn = fake_commit,
    .save_def = fake_save,
    .delete_def = fake_delete,
    .sync_scheduler = fake_sync,
    .remove_scheduler = fake_remove,
};

static void fake_init(fake_port_t *fake, const char *id, uint32_t revision,
                      bool enabled, bool paused)
{
    memset(fake, 0, sizeof(*fake));
    fake->current = make_def(id, revision, enabled, paused);
    fake->sched_present = true;
    fake->def_present = true;
    fake->fail_save_call = -1;
}

static int test_mutation_update_success(void)
{
    fake_port_t fake;
    claw_automation_mutation_report_t report;
    claw_automation_def_t previous;
    claw_automation_def_t target;

    fake_init(&fake, "at_1", 4, true, false);
    previous = fake.current;
    target = previous;
    target.revision = 5;
    target.enabled = false;
    CHECK(claw_automation_link_mutate(&FAKE_OPS, &fake, CLAW_AUTOMATION_MUTATION_UPDATE,
                                      "at_1", &previous, "old text",
                                      &target, "new text", &report) == ESP_OK);
    CHECK(strcmp(fake.log, "begin,save,sync,commit") == 0);
    CHECK(fake.current.revision == 5);
    CHECK(!fake.current.enabled);
    CHECK(strcmp(fake.instruction, "new text") == 0);
    CHECK(!report.journal_open);
    CHECK(!report.rolled_back);
    CHECK(!report.rollback_failed);
    CHECK(!fake.journal);
    return 0;
}

static int test_mutation_update_scheduler_failure_rolls_back(void)
{
    fake_port_t fake;
    claw_automation_mutation_report_t report;
    claw_automation_def_t previous;
    claw_automation_def_t target;

    fake_init(&fake, "at_1", 4, true, false);
    fake.sync_err = ESP_ERR_TIMEOUT;
    previous = fake.current;
    target = previous;
    target.revision = 5;
    target.enabled = false;
    CHECK(claw_automation_link_mutate(&FAKE_OPS, &fake, CLAW_AUTOMATION_MUTATION_UPDATE,
                                      "at_1", &previous, "old text",
                                      &target, "new text", &report) == ESP_ERR_TIMEOUT);
    CHECK(strcmp(fake.log, "begin,save,sync,save,commit") == 0);
    /* Previous definition and instruction are restored, never the target. */
    CHECK(fake.current.revision == 4);
    CHECK(fake.current.enabled);
    CHECK(strcmp(fake.instruction, "old text") == 0);
    CHECK(report.rolled_back);
    CHECK(!report.rollback_failed);
    CHECK(!report.journal_open);
    CHECK(!fake.journal);
    return 0;
}

static int test_mutation_update_rollback_failure_keeps_journal(void)
{
    fake_port_t fake;
    claw_automation_mutation_report_t report;
    claw_automation_def_t previous;
    claw_automation_def_t target;

    fake_init(&fake, "at_1", 4, true, false);
    fake.sync_err = ESP_ERR_INVALID_STATE;
    fake.fail_save_call = 1; /* second save is the rollback */
    previous = fake.current;
    target = previous;
    target.revision = 5;
    CHECK(claw_automation_link_mutate(&FAKE_OPS, &fake, CLAW_AUTOMATION_MUTATION_UPDATE,
                                      "at_1", &previous, "old text",
                                      &target, "new text", &report) ==
          ESP_ERR_INVALID_STATE);
    CHECK(strcmp(fake.log, "begin,save,sync,save") == 0);
    CHECK(report.rollback_failed);
    CHECK(report.journal_open);
    CHECK(fake.journal); /* left for boot reconciliation, never guessed away */
    CHECK(fake.current.revision == 5); /* target definition still on disk */
    return 0;
}

static int test_mutation_enable_pause_resume(void)
{
    fake_port_t fake;
    claw_automation_mutation_report_t report;
    claw_automation_def_t previous;

    /* Enable: same journaled ordering as update. */
    fake_init(&fake, "at_2", 1, false, false);
    previous = fake.current;
    claw_automation_def_t enabled = previous;

    enabled.enabled = true;
    enabled.revision = 2;
    CHECK(claw_automation_link_mutate(&FAKE_OPS, &fake, CLAW_AUTOMATION_MUTATION_ENABLE,
                                      "at_2", &previous, "", &enabled, "",
                                      &report) == ESP_OK);
    CHECK(strcmp(fake.log, "begin,save,sync,commit") == 0);
    CHECK(fake.current.enabled);
    CHECK(fake.current.revision == 2);

    /* Pause while the scheduler runtime-state write fails: rollback to the
     * unpaused definition so the API cannot report a paused state that the
     * scheduler never received. */
    fake_init(&fake, "at_3", 2, true, false);
    fake.sync_err = ESP_FAIL;
    previous = fake.current;
    claw_automation_def_t paused = previous;

    paused.paused = true;
    paused.revision = 3;
    CHECK(claw_automation_link_mutate(&FAKE_OPS, &fake, CLAW_AUTOMATION_MUTATION_PAUSE,
                                      "at_3", &previous, "text", &paused, "text",
                                      &report) == ESP_FAIL);
    CHECK(strcmp(fake.log, "begin,save,sync,save,commit") == 0);
    CHECK(!fake.current.paused);
    CHECK(fake.current.revision == 2);
    CHECK(report.rolled_back);

    /* Resume when the scheduler stays paused: rollback to paused. */
    fake_init(&fake, "at_4", 5, true, true);
    fake.sync_err = ESP_ERR_INVALID_STATE;
    previous = fake.current;
    claw_automation_def_t resumed = previous;

    resumed.paused = false;
    resumed.enabled = true;
    resumed.revision = 6;
    CHECK(claw_automation_link_mutate(&FAKE_OPS, &fake, CLAW_AUTOMATION_MUTATION_RESUME,
                                      "at_4", &previous, "", &resumed, "",
                                      &report) == ESP_ERR_INVALID_STATE);
    CHECK(fake.current.paused);
    CHECK(fake.current.revision == 5);
    CHECK(report.rolled_back);
    return 0;
}

static int test_mutation_delete(void)
{
    fake_port_t fake;
    claw_automation_mutation_report_t report;

    /* Scheduler entry first, then journal, then definition. */
    fake_init(&fake, "at_5", 1, true, false);
    CHECK(claw_automation_link_mutate(&FAKE_OPS, &fake, CLAW_AUTOMATION_MUTATION_DELETE,
                                      "at_5", NULL, NULL, NULL, NULL,
                                      &report) == ESP_OK);
    CHECK(strcmp(fake.log, "remove,commit,delete") == 0);
    CHECK(!fake.sched_present);
    CHECK(!fake.def_present);
    CHECK(fake.current.id[0] == '\0');

    /* A failed scheduler remove must not delete the definition. */
    fake_init(&fake, "at_6", 1, true, false);
    fake.remove_err = ESP_FAIL;
    CHECK(claw_automation_link_mutate(&FAKE_OPS, &fake, CLAW_AUTOMATION_MUTATION_DELETE,
                                      "at_6", NULL, NULL, NULL, NULL,
                                      &report) == ESP_FAIL);
    CHECK(strcmp(fake.log, "remove") == 0);
    CHECK(fake.sched_present);
    CHECK(fake.def_present);
    CHECK(strcmp(fake.current.id, "at_6") == 0);

    /* A failed journal commit leaves the definition for a retry. */
    fake_init(&fake, "at_7", 1, true, false);
    fake.commit_err = ESP_FAIL;
    CHECK(claw_automation_link_mutate(&FAKE_OPS, &fake, CLAW_AUTOMATION_MUTATION_DELETE,
                                      "at_7", NULL, NULL, NULL, NULL,
                                      &report) == ESP_FAIL);
    CHECK(strcmp(fake.log, "remove,commit") == 0);
    CHECK(!fake.sched_present);
    CHECK(fake.def_present);
    CHECK(report.journal_open);

    /* A failed definition delete is reported, never converted to success. */
    fake_init(&fake, "at_8", 1, true, false);
    fake.delete_err = ESP_FAIL;
    CHECK(claw_automation_link_mutate(&FAKE_OPS, &fake, CLAW_AUTOMATION_MUTATION_DELETE,
                                      "at_8", NULL, NULL, NULL, NULL,
                                      &report) == ESP_FAIL);
    CHECK(strcmp(fake.log, "remove,commit,delete") == 0);
    CHECK(!fake.sched_present);
    CHECK(fake.def_present);
    return 0;
}

static int test_mutation_create(void)
{
    fake_port_t fake;
    claw_automation_mutation_report_t report;
    claw_automation_def_t target = make_def("at_9", 1, true, false);

    fake_init(&fake, "ignored", 0, false, false);
    fake.sched_present = false;
    fake.def_present = false;
    memset(&fake.current, 0, sizeof(fake.current));
    CHECK(claw_automation_link_mutate(&FAKE_OPS, &fake, CLAW_AUTOMATION_MUTATION_CREATE,
                                      "at_9", NULL, NULL, &target, "hello",
                                      &report) == ESP_OK);
    CHECK(strcmp(fake.log, "begin,save,sync,commit") == 0);
    CHECK(fake.def_present);
    CHECK(fake.current.revision == 1);
    CHECK(strcmp(fake.instruction, "hello") == 0);

    /* Definition write failure: remove the partial definition and journal. */
    fake_init(&fake, "ignored2", 0, false, false);
    fake.sched_present = false;
    fake.def_present = false;
    fake.save_err = ESP_FAIL;
    CHECK(claw_automation_link_mutate(&FAKE_OPS, &fake, CLAW_AUTOMATION_MUTATION_CREATE,
                                      "at_10", NULL, NULL, &target, "hello",
                                      &report) == ESP_FAIL);
    CHECK(strcmp(fake.log, "begin,save,delete,commit") == 0);
    CHECK(!fake.def_present);
    CHECK(report.rolled_back);

    /* Scheduler sync failure: rollback the new definition. */
    fake_init(&fake, "ignored3", 0, false, false);
    fake.sched_present = false;
    fake.def_present = false;
    fake.sync_err = ESP_FAIL;
    CHECK(claw_automation_link_mutate(&FAKE_OPS, &fake, CLAW_AUTOMATION_MUTATION_CREATE,
                                      "at_11", NULL, NULL, &target, "hello",
                                      &report) == ESP_FAIL);
    CHECK(strcmp(fake.log, "begin,save,sync,delete,commit") == 0);
    CHECK(!fake.def_present);
    CHECK(report.rolled_back);
    return 0;
}

static int test_mutation_commit_failure_is_recoverable(void)
{
    fake_port_t fake;
    claw_automation_mutation_report_t report;
    claw_automation_def_t previous;
    claw_automation_def_t target;

    fake_init(&fake, "at_12", 2, true, false);
    fake.commit_err = ESP_FAIL;
    previous = fake.current;
    target = previous;
    target.revision = 3;
    CHECK(claw_automation_link_mutate(&FAKE_OPS, &fake, CLAW_AUTOMATION_MUTATION_UPDATE,
                                      "at_12", &previous, "", &target, "",
                                      &report) == ESP_OK);
    CHECK(strcmp(fake.log, "begin,save,sync,commit") == 0);
    CHECK(fake.current.revision == 3);
    CHECK(report.journal_open); /* explicit recoverable pending transaction */
    CHECK(fake.journal);
    return 0;
}

static int test_mutation_invalid_arguments(void)
{
    fake_port_t fake;
    claw_automation_mutation_report_t report;
    claw_automation_def_t target = make_def("at_13", 1, true, false);

    fake_init(&fake, "at_13", 1, true, false);
    CHECK(claw_automation_link_mutate(NULL, NULL, CLAW_AUTOMATION_MUTATION_DELETE,
                                      "at_13", NULL, NULL, NULL, NULL, &report) ==
          ESP_ERR_INVALID_ARG);
    CHECK(claw_automation_link_mutate(&FAKE_OPS, NULL, CLAW_AUTOMATION_MUTATION_DELETE,
                                      "", NULL, NULL, NULL, NULL, &report) ==
          ESP_ERR_INVALID_ARG);
    CHECK(claw_automation_link_mutate(&FAKE_OPS, &fake, CLAW_AUTOMATION_MUTATION_UPDATE,
                                      "at_13", NULL, NULL, &target, NULL, &report) ==
          ESP_ERR_INVALID_ARG);
    CHECK(claw_automation_link_mutate(&FAKE_OPS, &fake, CLAW_AUTOMATION_MUTATION_UPDATE,
                                      "at_13", &target, NULL, NULL, NULL, &report) ==
          ESP_ERR_INVALID_ARG);
    return 0;
}

int main(void)
{
    if (test_classify() != 0) return 1;
    if (test_actions_and_dispatch_policy() != 0) return 1;
    if (test_mutation_update_success() != 0) return 1;
    if (test_mutation_update_scheduler_failure_rolls_back() != 0) return 1;
    if (test_mutation_update_rollback_failure_keeps_journal() != 0) return 1;
    if (test_mutation_enable_pause_resume() != 0) return 1;
    if (test_mutation_delete() != 0) return 1;
    if (test_mutation_create() != 0) return 1;
    if (test_mutation_commit_failure_is_recoverable() != 0) return 1;
    if (test_mutation_invalid_arguments() != 0) return 1;
    printf("AUTO-02 link and mutation host tests: PASS\n");
    return 0;
}
