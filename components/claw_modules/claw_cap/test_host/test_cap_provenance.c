/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host tests for the AUTO-03 delegated Lua provenance model.
 *
 * The production pure translation units src/claw_cap_provenance.c and
 * src/claw_cap_policy.c are compiled directly. The tests cover the exact
 * decisions used by the capability bridge and the copy/fail-closed handoff
 * used by the synchronous and asynchronous Lua job lifecycle.
 */
#include "claw_cap_provenance.h"

#include <stdio.h>
#include <string.h>

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,             \
                    #condition);                                                \
            return 1;                                                           \
        }                                                                       \
    } while (0)

static claw_cap_provenance_t capture(claw_cap_provenance_caller_t caller,
                                     const char *channel,
                                     const char *session_id,
                                     const char *chat_id,
                                     const char *source_cap,
                                     bool asynchronous)
{
    claw_cap_provenance_t provenance;

    claw_cap_provenance_capture(&provenance,
                                caller,
                                channel,
                                session_id,
                                chat_id,
                                source_cap,
                                asynchronous);
    return provenance;
}

static int expect_decision(const claw_cap_provenance_t *provenance,
                           const char *capability_id,
                           claw_cap_bridge_decision_t expected)
{
    claw_cap_bridge_decision_t actual =
        claw_cap_provenance_bridge_authorize(provenance, capability_id);

    if (actual != expected) {
        fprintf(stderr,
                "FAIL bridge id='%s': expected %s, got %s\n",
                capability_id ? capability_id : "(null)",
                claw_cap_bridge_decision_name(expected),
                claw_cap_bridge_decision_name(actual));
        return 1;
    }
    return 0;
}

/* Direct tool, confirmation, file, scheduler, memory, messaging and nested
 * script capabilities. Ordinary agent-launched Lua must not reach any of them. */
static const char *const EFFECTFUL_IDS[] = {
    "automation_create", "automation_update", "automation_delete",
    "automation_run_now", "automation_cancel", "automation_confirm",
    "automation_dispatch", "automation_draft",
    "write_file", "delete_file", "copy_file", "move_file",
    "scheduler_add", "scheduler_update", "scheduler_enable",
    "scheduler_disable", "scheduler_remove", "scheduler_pause",
    "scheduler_resume", "scheduler_trigger_now", "scheduler_reload",
    "memory_store", "memory_update", "memory_forget",
    "add_router_rule", "update_router_rule", "delete_router_rule",
    "reload_router_rules",
    "http_request", "tg_send_message", "tg_send_file", "local_send_message",
    "spawn_agent", "run_cli_command", "restart_device",
    "lua_run_script", "lua_run_script_async", "lua_stop_async_job",
};

static const char *const READ_ONLY_IDS[] = {
    "web_search", "memory_list", "get_system_info", "get_current_time",
    "inspect_image", "read_file", "list_dir", "memory_recall",
    "list_skill", "list_router_rules", "get_router_rule", "scheduler_list",
    "scheduler_get", "automation_list", "automation_get", "automation_history",
    "automation_preview", "list_agents", "inspect_agent",
    "lua_list_async_jobs", "lua_get_async_job", "lua_tail_async_job",
};

static int test_capture_mapping(void)
{
    claw_cap_provenance_t provenance = {0};

    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_SYSTEM,
                         "telegram", "sess-1", "chat-1", "claw_core", false);
    CHECK(provenance.magic == CLAW_CAP_PROVENANCE_MAGIC);
    CHECK(provenance.token != 0);
    CHECK(provenance.origin == CLAW_CAP_PROVENANCE_TRUSTED_SYSTEM);
    CHECK(claw_cap_provenance_effective_caller(&provenance) ==
          CLAW_CAP_PROVENANCE_CALLER_SYSTEM);
    CHECK(claw_cap_provenance_is_trusted(&provenance));
    CHECK(strcmp(provenance.channel, "telegram") == 0);
    CHECK(strcmp(provenance.session_id, "sess-1") == 0);

    /* A SYSTEM context on the autonomous channel is downgraded: it must not
     * carry system bypass into a delegated script. */
    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_SYSTEM,
                         "automation", "auto_42", "chat-1", "claw_automation",
                         true);
    CHECK(provenance.origin == CLAW_CAP_PROVENANCE_DELEGATED_AUTONOMOUS);
    CHECK(provenance.asynchronous);
    CHECK(!claw_cap_provenance_is_trusted(&provenance));
    CHECK(claw_cap_provenance_effective_caller(&provenance) ==
          CLAW_CAP_PROVENANCE_CALLER_AGENT);

    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_CONSOLE,
                         NULL, NULL, NULL, NULL, false);
    CHECK(provenance.origin == CLAW_CAP_PROVENANCE_TRUSTED_CONSOLE);
    CHECK(claw_cap_provenance_is_trusted(&provenance));

    /* Router rules are user-configurable: even a SYSTEM/console router
     * dispatch is delegated, never trusted host authority. */
    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_SYSTEM,
                         "telegram", "sess-router", "chat-router",
                         CLAW_CAP_PROVENANCE_SOURCE_EVENT_ROUTER, false);
    CHECK(provenance.origin == CLAW_CAP_PROVENANCE_DELEGATED_ROUTER);
    CHECK(claw_cap_provenance_effective_caller(&provenance) ==
          CLAW_CAP_PROVENANCE_CALLER_AGENT);
    CHECK(!claw_cap_provenance_is_trusted(&provenance));

    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_CONSOLE,
                         "telegram", "sess-router", "chat-router",
                         CLAW_CAP_PROVENANCE_SOURCE_EVENT_ROUTER, false);
    CHECK(provenance.origin == CLAW_CAP_PROVENANCE_DELEGATED_ROUTER);
    CHECK(!claw_cap_provenance_is_trusted(&provenance));

    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_AGENT,
                         "web", "sess-2", "chat-2", "claw_core", false);
    CHECK(provenance.origin == CLAW_CAP_PROVENANCE_DELEGATED_AGENT);
    CHECK(claw_cap_provenance_effective_caller(&provenance) ==
          CLAW_CAP_PROVENANCE_CALLER_AGENT);
    CHECK(!claw_cap_provenance_is_trusted(&provenance));

    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_SUB_AGENT,
                         "telegram", "sess-3", "chat-3", "claw_core", true);
    CHECK(provenance.origin == CLAW_CAP_PROVENANCE_DELEGATED_SUB_AGENT);
    CHECK(claw_cap_provenance_effective_caller(&provenance) ==
          CLAW_CAP_PROVENANCE_CALLER_SUB_AGENT);

    provenance = capture((claw_cap_provenance_caller_t)99,
                         "telegram", "sess", "chat", "source", false);
    CHECK(provenance.origin == CLAW_CAP_PROVENANCE_NONE);
    CHECK(!claw_cap_provenance_is_valid(&provenance));

    return 0;
}

static int test_missing_provenance_fails_closed(void)
{
    claw_cap_provenance_t zeroed = {0};
    claw_cap_provenance_t corrupted;
    claw_cap_provenance_t provenance;

    CHECK(expect_decision(NULL, "web_search",
                          CLAW_CAP_BRIDGE_DENY_MISSING_PROVENANCE) == 0);
    CHECK(expect_decision(&zeroed, "web_search",
                          CLAW_CAP_BRIDGE_DENY_MISSING_PROVENANCE) == 0);
    CHECK(expect_decision(&zeroed, "automation_confirm",
                          CLAW_CAP_BRIDGE_DENY_MISSING_PROVENANCE) == 0);

    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_AGENT,
                         "telegram", "sess", "chat", "claw_core", false);

    corrupted = provenance;
    corrupted.magic = 0;
    CHECK(expect_decision(&corrupted, "read_file",
                          CLAW_CAP_BRIDGE_DENY_MISSING_PROVENANCE) == 0);

    corrupted = provenance;
    corrupted.token = 0;
    CHECK(expect_decision(&corrupted, "read_file",
                          CLAW_CAP_BRIDGE_DENY_MISSING_PROVENANCE) == 0);

    corrupted = provenance;
    corrupted.caller = CLAW_CAP_PROVENANCE_CALLER_SYSTEM;
    CHECK(expect_decision(&corrupted, "read_file",
                          CLAW_CAP_BRIDGE_DENY_MISSING_PROVENANCE) == 0);

    corrupted = provenance;
    memset(corrupted.channel, 'x', sizeof(corrupted.channel));
    CHECK(expect_decision(&corrupted, "read_file",
                          CLAW_CAP_BRIDGE_DENY_MISSING_PROVENANCE) == 0);

    /* A trusted token cannot claim the autonomous channel. */
    claw_cap_provenance_init(&corrupted,
                             CLAW_CAP_PROVENANCE_TRUSTED_SYSTEM,
                             false,
                             "automation",
                             "auto_1",
                             "chat",
                             "source");
    CHECK(!claw_cap_provenance_is_valid(&corrupted));
    CHECK(expect_decision(&corrupted, "read_file",
                          CLAW_CAP_BRIDGE_DENY_MISSING_PROVENANCE) == 0);

    claw_cap_provenance_init(&corrupted,
                             CLAW_CAP_PROVENANCE_NONE,
                             false, NULL, NULL, NULL, NULL);
    CHECK(expect_decision(&corrupted, "read_file",
                          CLAW_CAP_BRIDGE_DENY_MISSING_PROVENANCE) == 0);

    return 0;
}

static int test_agent_direct_confirm_file_scheduler_denied(void)
{
    static const claw_cap_provenance_origin_t origins[] = {
        CLAW_CAP_PROVENANCE_DELEGATED_AGENT,
        CLAW_CAP_PROVENANCE_DELEGATED_SUB_AGENT,
        CLAW_CAP_PROVENANCE_DELEGATED_AUTONOMOUS,
        CLAW_CAP_PROVENANCE_DELEGATED_ROUTER,
        CLAW_CAP_PROVENANCE_DELEGATED_EXTERNAL,
    };
    size_t origin_index;
    size_t id_index;

    for (origin_index = 0; origin_index < ARRAY_SIZE(origins); origin_index++) {
        claw_cap_provenance_t provenance;

        claw_cap_provenance_init(&provenance,
                                 origins[origin_index],
                                 false,
                                 "telegram", "sess-1", "chat-1", "claw_core");
        CHECK(claw_cap_provenance_is_valid(&provenance));
        CHECK(!claw_cap_provenance_is_trusted(&provenance));

        for (id_index = 0; id_index < ARRAY_SIZE(EFFECTFUL_IDS); id_index++) {
            CHECK(expect_decision(&provenance, EFFECTFUL_IDS[id_index],
                                  CLAW_CAP_BRIDGE_DENY_EFFECT) == 0);
        }
        for (id_index = 0; id_index < ARRAY_SIZE(READ_ONLY_IDS); id_index++) {
            CHECK(expect_decision(&provenance, READ_ONLY_IDS[id_index],
                                  CLAW_CAP_BRIDGE_ALLOW) == 0);
        }
        CHECK(expect_decision(&provenance, "does_not_exist",
                              CLAW_CAP_BRIDGE_DENY_UNKNOWN_CAPABILITY) == 0);
        CHECK(expect_decision(&provenance, NULL,
                              CLAW_CAP_BRIDGE_DENY_UNKNOWN_CAPABILITY) == 0);
    }

    return 0;
}

static int test_trusted_script_preservation(void)
{
    const claw_cap_provenance_caller_t callers[] = {
        CLAW_CAP_PROVENANCE_CALLER_SYSTEM,
        CLAW_CAP_PROVENANCE_CALLER_CONSOLE,
    };
    size_t caller_index;
    size_t id_index;

    for (caller_index = 0; caller_index < ARRAY_SIZE(callers); caller_index++) {
        claw_cap_provenance_t provenance =
            capture(callers[caller_index], "telegram", "sess-1", "chat-1",
                    "system_ui", false);

        CHECK(claw_cap_provenance_is_valid(&provenance));
        CHECK(claw_cap_provenance_is_trusted(&provenance));

        for (id_index = 0; id_index < ARRAY_SIZE(EFFECTFUL_IDS); id_index++) {
            CHECK(expect_decision(&provenance, EFFECTFUL_IDS[id_index],
                                  CLAW_CAP_BRIDGE_ALLOW) == 0);
        }
        for (id_index = 0; id_index < ARRAY_SIZE(READ_ONLY_IDS); id_index++) {
            CHECK(expect_decision(&provenance, READ_ONLY_IDS[id_index],
                                  CLAW_CAP_BRIDGE_ALLOW) == 0);
        }
        CHECK(expect_decision(&provenance, "does_not_exist",
                              CLAW_CAP_BRIDGE_DENY_UNKNOWN_CAPABILITY) == 0);
    }

    return 0;
}

static int test_trusted_script_upgrade_gate(void)
{
    claw_cap_provenance_t provenance = {0};
    claw_cap_provenance_t trusted = {0};

    /* Only a normal Agent/sub-agent launch may be upgraded by an explicit
     * firmware-owned script marker. */
    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_AGENT,
                         "telegram", "sess-1", "chat-1", "claw_core", false);
    CHECK(claw_cap_provenance_can_upgrade_script(&provenance));

    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_SUB_AGENT,
                         "telegram", "sess-1", "chat-1", "claw_core", true);
    CHECK(claw_cap_provenance_can_upgrade_script(&provenance));

    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_SYSTEM,
                         "telegram", "sess-1", "chat-1",
                         CLAW_CAP_PROVENANCE_SOURCE_EVENT_ROUTER, false);
    CHECK(!claw_cap_provenance_can_upgrade_script(&provenance));

    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_SYSTEM,
                         "automation", "auto_1", "chat-1", "claw_automation",
                         false);
    CHECK(!claw_cap_provenance_can_upgrade_script(&provenance));

    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_AGENT,
                         "automation", "auto_2", "chat-1", "claw_automation",
                         false);
    CHECK(!claw_cap_provenance_can_upgrade_script(&provenance));

    claw_cap_provenance_init_delegated_external(&provenance, false);
    CHECK(!claw_cap_provenance_can_upgrade_script(&provenance));

    claw_cap_provenance_init_trusted_system(&trusted, false);
    CHECK(!claw_cap_provenance_can_upgrade_script(&trusted));

    memset(&provenance, 0, sizeof(provenance));
    CHECK(!claw_cap_provenance_can_upgrade_script(&provenance));
    CHECK(!claw_cap_provenance_can_upgrade_script(NULL));

    /* Once upgraded, the bridge treats the marked script as trusted system
     * authority; the path marker itself is enforced by the firmware-side
     * bounded registry. */
    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_AGENT,
                         "telegram", "sess-1", "chat-1", "claw_core", false);
    uint32_t before_token = provenance.token;
    CHECK(claw_cap_provenance_can_upgrade_script(&provenance));
    claw_cap_provenance_upgrade_trusted_script(&provenance);
    CHECK(claw_cap_provenance_is_trusted(&provenance));
    CHECK(provenance.token != before_token);
    CHECK(strcmp(provenance.channel, "telegram") == 0);
    CHECK(strcmp(provenance.session_id, "sess-1") == 0);
    CHECK(strcmp(provenance.chat_id, "chat-1") == 0);
    CHECK(strcmp(provenance.source_cap, "claw_core") == 0);
    CHECK(expect_decision(&provenance, "http_request",
                          CLAW_CAP_BRIDGE_ALLOW) == 0);

    return 0;
}

static int test_async_lifecycle_copy(void)
{
    claw_cap_provenance_t captured = {0};
    claw_cap_provenance_t job = {0};
    claw_cap_provenance_t empty = {0};
    claw_cap_provenance_t trusted = {0};

    /* Agent -> async Lua job: the bounded token survives the lifecycle copy
     * and effectful bridge calls stay denied on the worker. */
    captured = capture(CLAW_CAP_PROVENANCE_CALLER_AGENT,
                       "telegram", "sess-async", "chat-async", "claw_core", true);
    CHECK(claw_cap_provenance_copy(&job, &captured));
    CHECK(job.magic == captured.magic);
    CHECK(job.token == captured.token);
    CHECK(job.asynchronous);
    CHECK(job.origin == CLAW_CAP_PROVENANCE_DELEGATED_AGENT);
    CHECK(strcmp(job.session_id, "sess-async") == 0);
    CHECK(expect_decision(&job, "automation_confirm",
                          CLAW_CAP_BRIDGE_DENY_EFFECT) == 0);
    CHECK(expect_decision(&job, "write_file",
                          CLAW_CAP_BRIDGE_DENY_EFFECT) == 0);
    CHECK(expect_decision(&job, "scheduler_add",
                          CLAW_CAP_BRIDGE_DENY_EFFECT) == 0);
    CHECK(expect_decision(&job, "web_search", CLAW_CAP_BRIDGE_ALLOW) == 0);

    /* Missing async provenance must not degrade into SYSTEM trust. */
    CHECK(!claw_cap_provenance_copy(&job, &empty));
    CHECK(job.magic == 0);
    CHECK(job.token == 0);
    CHECK(expect_decision(&job, "web_search",
                          CLAW_CAP_BRIDGE_DENY_MISSING_PROVENANCE) == 0);

    /* Trusted async host launches keep the explicitly marked authority. */
    claw_cap_provenance_init_trusted_system(&trusted, true);
    CHECK(claw_cap_provenance_copy(&job, &trusted));
    CHECK(job.asynchronous);
    CHECK(claw_cap_provenance_is_trusted(&job));
    CHECK(expect_decision(&job, "scheduler_add", CLAW_CAP_BRIDGE_ALLOW) == 0);
    CHECK(expect_decision(&job, "automation_confirm",
                          CLAW_CAP_BRIDGE_ALLOW) == 0);

    return 0;
}

static int test_non_overridable_call_view(void)
{
    claw_cap_provenance_t provenance;
    claw_cap_provenance_call_view_t view;

    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_AGENT,
                         "telegram", "sess-1", "chat-1", "claw_core", false);
    claw_cap_provenance_build_call_view(&provenance,
                                        "script-chat",
                                        "script-source",
                                        &view);
    CHECK(view.valid);
    CHECK(view.caller == CLAW_CAP_PROVENANCE_CALLER_AGENT);
    CHECK(view.channel && strcmp(view.channel, "telegram") == 0);
    CHECK(view.session_id && strcmp(view.session_id, "sess-1") == 0);
    CHECK(view.chat_id && strcmp(view.chat_id, "chat-1") == 0);
    CHECK(view.source_cap && strcmp(view.source_cap, "claw_core") == 0);

    /* Script-supplied destination/attribution is used only as a fallback when
     * the captured caller had none; it never changes the caller. */
    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_AGENT,
                         NULL, NULL, NULL, NULL, false);
    claw_cap_provenance_build_call_view(&provenance,
                                        "script-chat",
                                        "script-source",
                                        &view);
    CHECK(view.valid);
    CHECK(view.caller == CLAW_CAP_PROVENANCE_CALLER_AGENT);
    CHECK(view.channel == NULL);
    CHECK(view.session_id == NULL);
    CHECK(view.chat_id && strcmp(view.chat_id, "script-chat") == 0);
    CHECK(view.source_cap && strcmp(view.source_cap, "script-source") == 0);

    /* Trusted callers keep their caller even if the script supplies hints. */
    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_SYSTEM,
                         "telegram", "sess-1", "chat-1", "system_ui",
                         false);
    claw_cap_provenance_build_call_view(&provenance, "evil-chat", "evil",
                                        &view);
    CHECK(view.caller == CLAW_CAP_PROVENANCE_CALLER_SYSTEM);
    CHECK(view.chat_id && strcmp(view.chat_id, "chat-1") == 0);
    CHECK(view.source_cap && strcmp(view.source_cap, "system_ui") == 0);

    claw_cap_provenance_build_call_view(NULL, "x", "y", &view);
    CHECK(!view.valid);
    CHECK(view.caller == CLAW_CAP_PROVENANCE_CALLER_INVALID);

    return 0;
}

static int test_bounded_record(void)
{
    char channel[200];
    char session[400];
    char chat[400];
    char source[400];
    claw_cap_provenance_t provenance;
    claw_cap_provenance_t copy;

    memset(channel, 'c', sizeof(channel) - 1);
    channel[sizeof(channel) - 1] = '\0';
    memset(session, 's', sizeof(session) - 1);
    session[sizeof(session) - 1] = '\0';
    memset(chat, 'h', sizeof(chat) - 1);
    chat[sizeof(chat) - 1] = '\0';
    memset(source, 'o', sizeof(source) - 1);
    source[sizeof(source) - 1] = '\0';

    provenance = capture(CLAW_CAP_PROVENANCE_CALLER_AGENT,
                         channel, session, chat, source, false);
    CHECK(claw_cap_provenance_is_valid(&provenance));
    CHECK(strlen(provenance.channel) ==
          CLAW_CAP_PROVENANCE_CHANNEL_MAX - 1);
    CHECK(strlen(provenance.session_id) ==
          CLAW_CAP_PROVENANCE_SESSION_MAX - 1);
    CHECK(strlen(provenance.chat_id) == CLAW_CAP_PROVENANCE_CHAT_MAX - 1);
    CHECK(strlen(provenance.source_cap) ==
          CLAW_CAP_PROVENANCE_SOURCE_MAX - 1);
    CHECK(claw_cap_provenance_copy(&copy, &provenance));
    CHECK(strcmp(copy.session_id, provenance.session_id) == 0);

    return 0;
}

int main(void)
{
    CHECK(test_capture_mapping() == 0);
    CHECK(test_missing_provenance_fails_closed() == 0);
    CHECK(test_agent_direct_confirm_file_scheduler_denied() == 0);
    CHECK(test_trusted_script_preservation() == 0);
    CHECK(test_trusted_script_upgrade_gate() == 0);
    CHECK(test_async_lifecycle_copy() == 0);
    CHECK(test_non_overridable_call_view() == 0);
    CHECK(test_bounded_record() == 0);
    printf("PASS lua provenance: %zu effectful ids, %zu read-only ids\n",
           ARRAY_SIZE(EFFECTFUL_IDS), ARRAY_SIZE(READ_ONLY_IDS));
    return 0;
}
