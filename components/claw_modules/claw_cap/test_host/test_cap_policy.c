/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host tests for the pure AUTO-03 capability policy. The production
 * translation unit (src/claw_cap_policy.c) is compiled directly; no ESP-IDF,
 * FreeRTOS, cJSON or registry headers are required.
 */
#include "claw_cap_policy.h"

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

typedef struct {
    const char *name;
    claw_cap_autonomous_request_t request;
    claw_cap_auth_decision_t expected;
} auth_case_t;

/* Every case is a loaded definition unless it explicitly overrides the state;
 * this keeps the effect/allowlist assertions about the capability itself. */
#define REQUEST(id_, group_, tools_)                                            \
    {                                                                           \
        .autonomous = true, .identity_known = true,                             \
        .capability_id = (id_), .group_id = (group_),                           \
        .definition = CLAW_CAP_DEFINITION_LOADED,                               \
        .tools_csv = (tools_),                                                  \
    }

static const auth_case_t AUTH_CASES[] = {
    /* ---- allowed read-only: default set ---- */
    {
        .name = "default web_search allowed",
        .request = REQUEST("web_search", "cap_web_search", NULL),
        .expected = CLAW_CAP_AUTH_ALLOWED,
    },
    {
        .name = "default memory_list allowed",
        .request = REQUEST("memory_list", "claw_memory", NULL),
        .expected = CLAW_CAP_AUTH_ALLOWED,
    },
    {
        .name = "default get_system_info allowed",
        .request = REQUEST("get_system_info", "cap_system", NULL),
        .expected = CLAW_CAP_AUTH_ALLOWED,
    },
    {
        .name = "default get_current_time allowed",
        .request = REQUEST("get_current_time", "cap_system", NULL),
        .expected = CLAW_CAP_AUTH_ALLOWED,
    },
    {
        .name = "default legacy time_now label allowed",
        .request = REQUEST("time_now", "cap_system", NULL),
        .expected = CLAW_CAP_AUTH_ALLOWED,
    },
    {
        .name = "default inspect_image allowed",
        .request = REQUEST("inspect_image", "cap_llm_inspect", NULL),
        .expected = CLAW_CAP_AUTH_ALLOWED,
    },

    /* ---- allowed read-only: explicit list only ---- */
    {
        .name = "read_file allowed when explicitly listed",
        .request = REQUEST("read_file", "cap_files", "read_file"),
        .expected = CLAW_CAP_AUTH_ALLOWED,
    },
    {
        .name = "list_dir allowed in a multi-entry explicit list",
        .request = REQUEST("list_dir", "cap_files",
                           "web_search, list_dir, memory_recall"),
        .expected = CLAW_CAP_AUTH_ALLOWED,
    },
    {
        .name = "explicit list tolerates surrounding spaces",
        .request = REQUEST("read_file", "cap_files", "  read_file  "),
        .expected = CLAW_CAP_AUTH_ALLOWED,
    },
    {
        .name = "read-only automation_list allowed when explicit",
        .request = REQUEST("automation_list", "cap_automation",
                           "automation_list"),
        .expected = CLAW_CAP_AUTH_ALLOWED,
    },
    {
        .name = "explicit scheduler_list allowed when explicit",
        .request = REQUEST("scheduler_list", "cap_scheduler", "scheduler_list"),
        .expected = CLAW_CAP_AUTH_ALLOWED,
    },

    /* ---- read-only but not listed ---- */
    {
        .name = "read_file denied without a default or explicit entry",
        .request = REQUEST("read_file", "cap_files", NULL),
        .expected = CLAW_CAP_AUTH_DENIED_NOT_LISTED,
    },
    {
        .name = "requested default tool absent from exclusive list denied",
        .request = REQUEST("web_search", "cap_web_search", "read_file"),
        .expected = CLAW_CAP_AUTH_DENIED_NOT_LISTED,
    },

    /* ---- file mutation: explicit list cannot enable it ---- */
    {
        .name = "write_file denied by default",
        .request = REQUEST("write_file", "cap_files", NULL),
        .expected = CLAW_CAP_AUTH_DENIED_FILE_MUTATION,
    },
    {
        .name = "write_file denied when explicitly listed",
        .request = REQUEST("write_file", "cap_files", "write_file"),
        .expected = CLAW_CAP_AUTH_DENIED_FILE_MUTATION,
    },
    {
        .name = "delete_file denied when explicitly listed",
        .request = REQUEST("delete_file", "cap_files", "delete_file"),
        .expected = CLAW_CAP_AUTH_DENIED_FILE_MUTATION,
    },
    {
        .name = "copy_file denied when explicitly listed",
        .request = REQUEST("copy_file", "cap_files", "copy_file"),
        .expected = CLAW_CAP_AUTH_DENIED_FILE_MUTATION,
    },
    {
        .name = "move_file denied when explicitly listed",
        .request = REQUEST("move_file", "cap_files", "move_file"),
        .expected = CLAW_CAP_AUTH_DENIED_FILE_MUTATION,
    },
    {
        .name = "one forbidden entry invalidates an otherwise safe list",
        .request = REQUEST("web_search", "cap_web_search",
                           "web_search, delete_file"),
        .expected = CLAW_CAP_AUTH_DENIED_FILE_MUTATION,
    },

    /* ---- scheduler / memory mutation ---- */
    {
        .name = "scheduler_add denied when explicitly listed",
        .request = REQUEST("scheduler_add", "cap_scheduler", "scheduler_add"),
        .expected = CLAW_CAP_AUTH_DENIED_SCHEDULER_ADMIN,
    },
    {
        .name = "scheduler_trigger_now denied by default",
        .request = REQUEST("scheduler_trigger_now", "cap_scheduler", NULL),
        .expected = CLAW_CAP_AUTH_DENIED_SCHEDULER_ADMIN,
    },
    {
        .name = "memory_store denied when explicitly listed",
        .request = REQUEST("memory_store", "claw_memory", "memory_store"),
        .expected = CLAW_CAP_AUTH_DENIED_MEMORY_MUTATION,
    },
    {
        .name = "memory_forget denied by default",
        .request = REQUEST("memory_forget", "claw_memory", NULL),
        .expected = CLAW_CAP_AUTH_DENIED_MEMORY_MUTATION,
    },

    /* ---- automation creation/confirmation/control ---- */
    {
        .name = "automation_create denied when explicitly listed",
        .request = REQUEST("automation_create", "cap_automation",
                           "automation_create"),
        .expected = CLAW_CAP_AUTH_DENIED_AUTOMATION_CONTROL,
    },
    {
        .name = "automation_confirm denied when explicitly listed",
        .request = REQUEST("automation_confirm", "cap_automation",
                           "automation_confirm"),
        .expected = CLAW_CAP_AUTH_DENIED_AUTOMATION_CONTROL,
    },
    {
        .name = "automation_draft denied when explicitly listed",
        .request = REQUEST("automation_draft", "cap_automation",
                           "automation_draft"),
        .expected = CLAW_CAP_AUTH_DENIED_AUTOMATION_CONTROL,
    },
    {
        .name = "automation_run_now denied by default",
        .request = REQUEST("automation_run_now", "cap_automation", NULL),
        .expected = CLAW_CAP_AUTH_DENIED_AUTOMATION_CONTROL,
    },

    /* ---- other effects ---- */
    {
        .name = "http_request denied when explicitly listed",
        .request = REQUEST("http_request", "cap_http_request", "http_request"),
        .expected = CLAW_CAP_AUTH_DENIED_SIDE_EFFECT,
    },
    {
        .name = "lua_run_script denied when explicitly listed",
        .request = REQUEST("lua_run_script", "cap_lua", "lua_run_script"),
        .expected = CLAW_CAP_AUTH_DENIED_SIDE_EFFECT,
    },
    {
        .name = "restart_device denied by default",
        .request = REQUEST("restart_device", "cap_system", NULL),
        .expected = CLAW_CAP_AUTH_DENIED_SIDE_EFFECT,
    },

    /* ---- unknown / malformed requests ---- */
    {
        .name = "unknown capability id denied",
        .request = REQUEST("write_files", "cap_files", "write_files"),
        .expected = CLAW_CAP_AUTH_DENIED_UNKNOWN_CAPABILITY,
    },
    {
        .name = "empty explicit token denied",
        .request = REQUEST("web_search", "cap_web_search",
                           "web_search,,memory_list"),
        .expected = CLAW_CAP_AUTH_DENIED_INVALID_REQUEST,
    },
    {
        .name = "missing capability id denied",
        .request = REQUEST(NULL, "cap_files", NULL),
        .expected = CLAW_CAP_AUTH_DENIED_INVALID_REQUEST,
    },

    /* ---- group visibility / registry drift ---- */
    {
        .name = "wrong group denied even for a read-only id",
        .request = REQUEST("web_search", "cap_files", NULL),
        .expected = CLAW_CAP_AUTH_DENIED_GROUP_MISMATCH,
    },
    {
        .name = "NULL group denied",
        .request = REQUEST("read_file", NULL, "read_file"),
        .expected = CLAW_CAP_AUTH_DENIED_GROUP_MISMATCH,
    },
    {
        .name = "empty group denied",
        .request = REQUEST("read_file", "", "read_file"),
        .expected = CLAW_CAP_AUTH_DENIED_GROUP_MISMATCH,
    },

    /* ---- identity / definition load ---- */
    {
        .name = "unknown automation identity denied before any allowlist",
        .request = {
            .autonomous = true, .identity_known = false,
            .capability_id = "web_search", .group_id = "cap_web_search",
            .definition = CLAW_CAP_DEFINITION_LOADED,
        },
        .expected = CLAW_CAP_AUTH_DENIED_IDENTITY_UNKNOWN,
    },
    {
        .name = "missing definition denied even for a default-safe id",
        .request = {
            .autonomous = true, .identity_known = true,
            .capability_id = "web_search", .group_id = "cap_web_search",
            .definition = CLAW_CAP_DEFINITION_MISSING,
        },
        .expected = CLAW_CAP_AUTH_DENIED_DEFINITION_MISSING,
    },
    {
        .name = "parse failure denied instead of falling back to defaults",
        .request = {
            .autonomous = true, .identity_known = true,
            .capability_id = "web_search", .group_id = "cap_web_search",
            .definition = CLAW_CAP_DEFINITION_INVALID,
        },
        .expected = CLAW_CAP_AUTH_DENIED_DEFINITION_INVALID,
    },

    /* ---- trusted/owner/admin/legacy callers are unchanged ---- */
    {
        .name = "non-autonomous file mutation stays trusted",
        .request = {
            .autonomous = false, .identity_known = false,
            .capability_id = "write_file", .group_id = "cap_files",
            .definition = CLAW_CAP_DEFINITION_LOADED,
        },
        .expected = CLAW_CAP_AUTH_TRUSTED,
    },
    {
        .name = "non-autonomous automation_confirm stays trusted",
        .request = {
            .autonomous = false, .identity_known = true,
            .capability_id = "automation_confirm",
            .group_id = "cap_automation",
            .definition = CLAW_CAP_DEFINITION_LOADED,
        },
        .expected = CLAW_CAP_AUTH_TRUSTED,
    },
    {
        .name = "non-autonomous unknown id stays trusted",
        .request = {
            .autonomous = false,
            .capability_id = "does_not_exist", .group_id = NULL,
        },
        .expected = CLAW_CAP_AUTH_TRUSTED,
    },
};

/* All registered capability IDs must be classified; a new ID that reaches the
 * authorizer without a table entry would otherwise fail closed unexpectedly. */
static const char *const REGISTERED_IDS[] = {
    "read_file", "write_file", "delete_file", "copy_file", "move_file",
    "list_dir",
    "get_system_info", "get_current_time", "restart_device",
    "web_search", "inspect_image",
    "memory_store", "memory_recall", "memory_list", "memory_update",
    "memory_forget",
    "list_skill", "activate_skill", "publish_skill", "remove_skill",
    "publish_app", "remove_app",
    "list_router_rules", "get_router_rule", "add_router_rule",
    "update_router_rule", "delete_router_rule", "reload_router_rules",
    "scheduler_list", "scheduler_get", "scheduler_add", "scheduler_update",
    "scheduler_enable", "scheduler_disable", "scheduler_remove",
    "scheduler_pause", "scheduler_resume", "scheduler_trigger_now",
    "scheduler_reload",
    "automation_list", "automation_get", "automation_create",
    "automation_update", "automation_delete", "automation_run_now",
    "automation_cancel", "automation_history", "automation_preview",
    "automation_draft", "automation_confirm", "automation_dispatch",
    "lua_run_script", "lua_run_script_async", "lua_list_async_jobs",
    "lua_get_async_job", "lua_tail_async_job", "lua_stop_async_job",
    "lua_stop_all_async_jobs",
    "http_request", "mcp_list_tools", "mcp_call_tool", "mcp_discover",
    "tg_gateway", "tg_send_message", "tg_send_image", "tg_send_file",
    "local_gateway", "local_send_message",
    "spawn_agent", "send_agent_followup", "inspect_agent", "list_agents",
    "close_agent", "delete_agent",
    "session_command", "llm_config_command", "run_cli_command",
};

typedef struct {
    const char *id;
    bool expected;
} bridge_case_t;

static const bridge_case_t BRIDGE_CASES[] = {
    {"automation_create", true},
    {"automation_update", true},
    {"automation_delete", true},
    {"automation_run_now", true},
    {"automation_cancel", true},
    {"automation_confirm", true},
    {"automation_dispatch", true},
    {"automation_draft", true},
    {"write_file", true},
    {"delete_file", true},
    {"copy_file", true},
    {"move_file", true},
    {"unknown_capability", true},
    /* Preserved delegated paths; the residual gap is documented. */
    {"scheduler_add", false},
    {"add_router_rule", false},
    {"tg_send_message", false},
    {"http_request", false},
    {"memory_store", false},
    {"web_search", false},
    {"read_file", false},
    {"automation_list", false},
};

static int test_authorization_table(void)
{
    size_t i;

    for (i = 0; i < ARRAY_SIZE(AUTH_CASES); i++) {
        const auth_case_t *test = &AUTH_CASES[i];
        claw_cap_auth_decision_t actual =
            claw_cap_policy_authorize_autonomous(&test->request);

        if (actual != test->expected) {
            fprintf(stderr, "FAIL auth case '%s': expected %s, got %s\n",
                    test->name, claw_cap_auth_decision_name(test->expected),
                    claw_cap_auth_decision_name(actual));
            return 1;
        }
    }
    return 0;
}

static int test_null_request(void)
{
    CHECK(claw_cap_policy_authorize_autonomous(NULL) ==
          CLAW_CAP_AUTH_DENIED_INVALID_REQUEST);
    CHECK(!claw_cap_policy_is_allowed(CLAW_CAP_AUTH_TRUSTED));
    CHECK(!claw_cap_policy_is_allowed(CLAW_CAP_AUTH_DENIED_FILE_MUTATION));
    CHECK(claw_cap_policy_is_allowed(CLAW_CAP_AUTH_ALLOWED));
    return 0;
}

static int test_policy_table_is_complete_and_grouped(void)
{
    size_t i;

    for (i = 0; i < ARRAY_SIZE(REGISTERED_IDS); i++) {
        const claw_cap_policy_entry_t *entry =
            claw_cap_policy_lookup(REGISTERED_IDS[i]);

        if (!entry) {
            fprintf(stderr, "FAIL registered id '%s' is absent from policy\n",
                    REGISTERED_IDS[i]);
            return 1;
        }
        CHECK(entry->group_id && entry->group_id[0]);
        CHECK(strcmp(entry->id, REGISTERED_IDS[i]) == 0);
        CHECK(entry->effect >= CLAW_CAP_EFFECT_READ_ONLY &&
              entry->effect <= CLAW_CAP_EFFECT_SIDE_EFFECT);
    }
    CHECK(claw_cap_policy_lookup(NULL) == NULL);
    CHECK(claw_cap_policy_lookup("") == NULL);
    CHECK(claw_cap_policy_lookup("write_fil") == NULL);
    return 0;
}

static int test_default_read_only_set(void)
{
    static const char *const expected[] = {
        "web_search", "memory_list", "get_system_info", "get_current_time",
        "time_now", "inspect_image",
    };
    size_t i;

    for (i = 0; i < ARRAY_SIZE(expected); i++) {
        CHECK(claw_cap_policy_default_read_only(expected[i]));
    }
    CHECK(!claw_cap_policy_default_read_only("read_file"));
    CHECK(!claw_cap_policy_default_read_only("list_dir"));
    CHECK(!claw_cap_policy_default_read_only("automation_list"));
    CHECK(!claw_cap_policy_default_read_only("scheduler_list"));
    CHECK(!claw_cap_policy_default_read_only("write_file"));
    CHECK(!claw_cap_policy_default_read_only("unknown_capability"));
    CHECK(!claw_cap_policy_default_read_only(NULL));
    return 0;
}

static int test_bridge_denials(void)
{
    size_t i;

    for (i = 0; i < ARRAY_SIZE(BRIDGE_CASES); i++) {
        bool actual = claw_cap_policy_bridge_denied(BRIDGE_CASES[i].id);

        if (actual != BRIDGE_CASES[i].expected) {
            fprintf(stderr, "FAIL bridge case '%s': expected %d, got %d\n",
                    BRIDGE_CASES[i].id, BRIDGE_CASES[i].expected, actual);
            return 1;
        }
    }
    CHECK(claw_cap_policy_bridge_denied(NULL));
    CHECK(claw_cap_policy_bridge_denied(""));
    return 0;
}

typedef struct {
    const char *csv;
    claw_cap_auth_decision_t expected;
} tools_case_t;

static const tools_case_t TOOLS_CASES[] = {
    {NULL, CLAW_CAP_AUTH_ALLOWED},
    {"", CLAW_CAP_AUTH_ALLOWED},
    {"web_search, read_file", CLAW_CAP_AUTH_ALLOWED},
    {"  read_file  ", CLAW_CAP_AUTH_ALLOWED},
    {"write_file", CLAW_CAP_AUTH_DENIED_FILE_MUTATION},
    {"web_search, delete_file", CLAW_CAP_AUTH_DENIED_FILE_MUTATION},
    {"scheduler_add", CLAW_CAP_AUTH_DENIED_SCHEDULER_ADMIN},
    {"memory_forget", CLAW_CAP_AUTH_DENIED_MEMORY_MUTATION},
    {"automation_confirm", CLAW_CAP_AUTH_DENIED_AUTOMATION_CONTROL},
    {"http_request", CLAW_CAP_AUTH_DENIED_SIDE_EFFECT},
    {"unknown_capability", CLAW_CAP_AUTH_DENIED_UNKNOWN_CAPABILITY},
    {"web_search,,read_file", CLAW_CAP_AUTH_DENIED_INVALID_REQUEST},
    {"   ", CLAW_CAP_AUTH_DENIED_INVALID_REQUEST},
};

static int test_definition_tools_validation(void)
{
    size_t i;

    for (i = 0; i < ARRAY_SIZE(TOOLS_CASES); i++) {
        claw_cap_auth_decision_t actual =
            claw_cap_policy_validate_tools(TOOLS_CASES[i].csv);

        if (actual != TOOLS_CASES[i].expected) {
            fprintf(stderr, "FAIL tools case '%s': expected %s, got %s\n",
                    TOOLS_CASES[i].csv ? TOOLS_CASES[i].csv : "(null)",
                    claw_cap_auth_decision_name(TOOLS_CASES[i].expected),
                    claw_cap_auth_decision_name(actual));
            return 1;
        }
    }
    return 0;
}

int main(void)
{
    CHECK(test_authorization_table() == 0);
    CHECK(test_definition_tools_validation() == 0);
    CHECK(test_null_request() == 0);
    CHECK(test_policy_table_is_complete_and_grouped() == 0);
    CHECK(test_default_read_only_set() == 0);
    CHECK(test_bridge_denials() == 0);
    CHECK(strcmp(claw_cap_auth_decision_name(CLAW_CAP_AUTH_ALLOWED),
                 "allowed") == 0);
    CHECK(strcmp(claw_cap_auth_decision_name(CLAW_CAP_AUTH_TRUSTED),
                 "trusted") == 0);
    CHECK(strcmp(claw_cap_auth_decision_name(
                     CLAW_CAP_AUTH_DENIED_FILE_MUTATION),
                 "denied_file_mutation") == 0);
    CHECK(strcmp(claw_cap_effect_name(CLAW_CAP_EFFECT_AUTOMATION_CONTROL),
                 "automation_control") == 0);
    printf("PASS cap policy: %zu auth cases, %zu tools cases, %zu registered ids, %zu bridge cases\n",
           ARRAY_SIZE(AUTH_CASES), ARRAY_SIZE(TOOLS_CASES),
           ARRAY_SIZE(REGISTERED_IDS), ARRAY_SIZE(BRIDGE_CASES));
    return 0;
}
