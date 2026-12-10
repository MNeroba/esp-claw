/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Deny-by-default capability policy for autonomous executions and the Lua
 * capability bridge. Pure C on purpose: host tests compile this file directly.
 */
#include "claw_cap_policy.h"

#include <string.h>

#define CLAW_CAP_GROUP_AGENT_MGR     "cap_agent_mgr"
#define CLAW_CAP_GROUP_APP_MANAGE    "cap_app_manage"
#define CLAW_CAP_GROUP_CLI           "cap_cli"
#define CLAW_CAP_GROUP_FILES         "cap_files"
#define CLAW_CAP_GROUP_HTTP_REQUEST  "cap_http_request"
#define CLAW_CAP_GROUP_IM_LOCAL      "cap_im_local"
#define CLAW_CAP_GROUP_IM_TG         "cap_im_tg"
#define CLAW_CAP_GROUP_LLM_CONFIG    "cap_llm_config"
#define CLAW_CAP_GROUP_LLM_INSPECT   "cap_llm_inspect"
#define CLAW_CAP_GROUP_LUA           "cap_lua"
#define CLAW_CAP_GROUP_MCP           "cap_mcp_client"
#define CLAW_CAP_GROUP_MEMORY        "claw_memory"
#define CLAW_CAP_GROUP_ROUTER        "cap_router_mgr"
#define CLAW_CAP_GROUP_SCHEDULER     "cap_scheduler"
#define CLAW_CAP_GROUP_AUTOMATION    "cap_automation"
#define CLAW_CAP_GROUP_SESSION       "cap_session_mgr"
#define CLAW_CAP_GROUP_SKILL         "cap_skill"
#define CLAW_CAP_GROUP_SKILL_MANAGE  "cap_skill_manage"
#define CLAW_CAP_GROUP_SYSTEM        "cap_system"
#define CLAW_CAP_GROUP_WEB_SEARCH    "cap_web_search"

#define CLAW_CAP_READ_ONLY(id_, group_) \
    { .id = (id_), .group_id = (group_), .effect = CLAW_CAP_EFFECT_READ_ONLY }
#define CLAW_CAP_DEFAULT_READ_ONLY(id_, group_) \
    { .id = (id_), .group_id = (group_), .effect = CLAW_CAP_EFFECT_READ_ONLY, \
      .default_safe = true }
#define CLAW_CAP_EFFECTFUL(id_, group_, effect_) \
    { .id = (id_), .group_id = (group_), .effect = (effect_) }

/*
 * IMMUTABLE POLICY TABLE.
 *
 * Every registered capability ID appears exactly once. An ID that is absent is
 * denied for autonomous runs (deny-by-default); there is no prefix matching.
 * The historical default read-only set is preserved exactly, plus the real
 * `get_current_time` ID behind the old `time_now` placeholder.
 */
static const claw_cap_policy_entry_t s_policy_table[] = {
    /* ---- default read-only: allowed with or without an explicit list ---- */
    CLAW_CAP_DEFAULT_READ_ONLY("web_search", CLAW_CAP_GROUP_WEB_SEARCH),
    CLAW_CAP_DEFAULT_READ_ONLY("memory_list", CLAW_CAP_GROUP_MEMORY),
    CLAW_CAP_DEFAULT_READ_ONLY("get_system_info", CLAW_CAP_GROUP_SYSTEM),
    CLAW_CAP_DEFAULT_READ_ONLY("get_current_time", CLAW_CAP_GROUP_SYSTEM),
    /* Historical default label; no descriptor currently registers this ID. */
    CLAW_CAP_DEFAULT_READ_ONLY("time_now", CLAW_CAP_GROUP_SYSTEM),
    CLAW_CAP_DEFAULT_READ_ONLY("inspect_image", CLAW_CAP_GROUP_LLM_INSPECT),

    /* ---- explicit-list read-only: never enabled by default ---- */
    CLAW_CAP_READ_ONLY("read_file", CLAW_CAP_GROUP_FILES),
    CLAW_CAP_READ_ONLY("list_dir", CLAW_CAP_GROUP_FILES),
    CLAW_CAP_READ_ONLY("memory_recall", CLAW_CAP_GROUP_MEMORY),
    CLAW_CAP_READ_ONLY("list_skill", CLAW_CAP_GROUP_SKILL),
    CLAW_CAP_READ_ONLY("list_router_rules", CLAW_CAP_GROUP_ROUTER),
    CLAW_CAP_READ_ONLY("get_router_rule", CLAW_CAP_GROUP_ROUTER),
    CLAW_CAP_READ_ONLY("scheduler_list", CLAW_CAP_GROUP_SCHEDULER),
    CLAW_CAP_READ_ONLY("scheduler_get", CLAW_CAP_GROUP_SCHEDULER),
    CLAW_CAP_READ_ONLY("automation_list", CLAW_CAP_GROUP_AUTOMATION),
    CLAW_CAP_READ_ONLY("automation_get", CLAW_CAP_GROUP_AUTOMATION),
    CLAW_CAP_READ_ONLY("automation_history", CLAW_CAP_GROUP_AUTOMATION),
    CLAW_CAP_READ_ONLY("automation_preview", CLAW_CAP_GROUP_AUTOMATION),
    CLAW_CAP_READ_ONLY("list_agents", CLAW_CAP_GROUP_AGENT_MGR),
    CLAW_CAP_READ_ONLY("inspect_agent", CLAW_CAP_GROUP_AGENT_MGR),
    CLAW_CAP_READ_ONLY("lua_list_async_jobs", CLAW_CAP_GROUP_LUA),
    CLAW_CAP_READ_ONLY("lua_get_async_job", CLAW_CAP_GROUP_LUA),
    CLAW_CAP_READ_ONLY("lua_tail_async_job", CLAW_CAP_GROUP_LUA),

    /* ---- file mutation: never allowed for autonomous runs ---- */
    CLAW_CAP_EFFECTFUL("write_file", CLAW_CAP_GROUP_FILES,
                       CLAW_CAP_EFFECT_FILE_MUTATION),
    CLAW_CAP_EFFECTFUL("delete_file", CLAW_CAP_GROUP_FILES,
                       CLAW_CAP_EFFECT_FILE_MUTATION),
    CLAW_CAP_EFFECTFUL("copy_file", CLAW_CAP_GROUP_FILES,
                       CLAW_CAP_EFFECT_FILE_MUTATION),
    CLAW_CAP_EFFECTFUL("move_file", CLAW_CAP_GROUP_FILES,
                       CLAW_CAP_EFFECT_FILE_MUTATION),

    /* ---- scheduler administration: never allowed for autonomous runs ---- */
    CLAW_CAP_EFFECTFUL("scheduler_add", CLAW_CAP_GROUP_SCHEDULER,
                       CLAW_CAP_EFFECT_SCHEDULER_ADMIN),
    CLAW_CAP_EFFECTFUL("scheduler_update", CLAW_CAP_GROUP_SCHEDULER,
                       CLAW_CAP_EFFECT_SCHEDULER_ADMIN),
    CLAW_CAP_EFFECTFUL("scheduler_enable", CLAW_CAP_GROUP_SCHEDULER,
                       CLAW_CAP_EFFECT_SCHEDULER_ADMIN),
    CLAW_CAP_EFFECTFUL("scheduler_disable", CLAW_CAP_GROUP_SCHEDULER,
                       CLAW_CAP_EFFECT_SCHEDULER_ADMIN),
    CLAW_CAP_EFFECTFUL("scheduler_remove", CLAW_CAP_GROUP_SCHEDULER,
                       CLAW_CAP_EFFECT_SCHEDULER_ADMIN),
    CLAW_CAP_EFFECTFUL("scheduler_pause", CLAW_CAP_GROUP_SCHEDULER,
                       CLAW_CAP_EFFECT_SCHEDULER_ADMIN),
    CLAW_CAP_EFFECTFUL("scheduler_resume", CLAW_CAP_GROUP_SCHEDULER,
                       CLAW_CAP_EFFECT_SCHEDULER_ADMIN),
    CLAW_CAP_EFFECTFUL("scheduler_trigger_now", CLAW_CAP_GROUP_SCHEDULER,
                       CLAW_CAP_EFFECT_SCHEDULER_ADMIN),
    CLAW_CAP_EFFECTFUL("scheduler_reload", CLAW_CAP_GROUP_SCHEDULER,
                       CLAW_CAP_EFFECT_SCHEDULER_ADMIN),

    /* ---- memory mutation: never allowed for autonomous runs ---- */
    CLAW_CAP_EFFECTFUL("memory_store", CLAW_CAP_GROUP_MEMORY,
                       CLAW_CAP_EFFECT_MEMORY_MUTATION),
    CLAW_CAP_EFFECTFUL("memory_update", CLAW_CAP_GROUP_MEMORY,
                       CLAW_CAP_EFFECT_MEMORY_MUTATION),
    CLAW_CAP_EFFECTFUL("memory_forget", CLAW_CAP_GROUP_MEMORY,
                       CLAW_CAP_EFFECT_MEMORY_MUTATION),

    /* ---- automation creation/control/confirmation ---- */
    CLAW_CAP_EFFECTFUL("automation_create", CLAW_CAP_GROUP_AUTOMATION,
                       CLAW_CAP_EFFECT_AUTOMATION_CONTROL),
    CLAW_CAP_EFFECTFUL("automation_update", CLAW_CAP_GROUP_AUTOMATION,
                       CLAW_CAP_EFFECT_AUTOMATION_CONTROL),
    CLAW_CAP_EFFECTFUL("automation_delete", CLAW_CAP_GROUP_AUTOMATION,
                       CLAW_CAP_EFFECT_AUTOMATION_CONTROL),
    CLAW_CAP_EFFECTFUL("automation_run_now", CLAW_CAP_GROUP_AUTOMATION,
                       CLAW_CAP_EFFECT_AUTOMATION_CONTROL),
    CLAW_CAP_EFFECTFUL("automation_cancel", CLAW_CAP_GROUP_AUTOMATION,
                       CLAW_CAP_EFFECT_AUTOMATION_CONTROL),
    CLAW_CAP_EFFECTFUL("automation_confirm", CLAW_CAP_GROUP_AUTOMATION,
                       CLAW_CAP_EFFECT_AUTOMATION_CONTROL),
    CLAW_CAP_EFFECTFUL("automation_dispatch", CLAW_CAP_GROUP_AUTOMATION,
                       CLAW_CAP_EFFECT_AUTOMATION_CONTROL),
    CLAW_CAP_EFFECTFUL("automation_draft", CLAW_CAP_GROUP_AUTOMATION,
                       CLAW_CAP_EFFECT_AUTOMATION_CONTROL),

    /* ---- remaining effectful/administrative capabilities ---- */
    CLAW_CAP_EFFECTFUL("restart_device", CLAW_CAP_GROUP_SYSTEM,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("run_cli_command", CLAW_CAP_GROUP_CLI,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("http_request", CLAW_CAP_GROUP_HTTP_REQUEST,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("mcp_list_tools", CLAW_CAP_GROUP_MCP,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("mcp_call_tool", CLAW_CAP_GROUP_MCP,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("mcp_discover", CLAW_CAP_GROUP_MCP,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("tg_gateway", CLAW_CAP_GROUP_IM_TG,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("tg_send_message", CLAW_CAP_GROUP_IM_TG,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("tg_send_image", CLAW_CAP_GROUP_IM_TG,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("tg_send_file", CLAW_CAP_GROUP_IM_TG,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("local_gateway", CLAW_CAP_GROUP_IM_LOCAL,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("local_send_message", CLAW_CAP_GROUP_IM_LOCAL,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("spawn_agent", CLAW_CAP_GROUP_AGENT_MGR,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("send_agent_followup", CLAW_CAP_GROUP_AGENT_MGR,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("close_agent", CLAW_CAP_GROUP_AGENT_MGR,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("delete_agent", CLAW_CAP_GROUP_AGENT_MGR,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("publish_app", CLAW_CAP_GROUP_APP_MANAGE,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("remove_app", CLAW_CAP_GROUP_APP_MANAGE,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("activate_skill", CLAW_CAP_GROUP_SKILL,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("publish_skill", CLAW_CAP_GROUP_SKILL_MANAGE,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("remove_skill", CLAW_CAP_GROUP_SKILL_MANAGE,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("add_router_rule", CLAW_CAP_GROUP_ROUTER,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("update_router_rule", CLAW_CAP_GROUP_ROUTER,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("delete_router_rule", CLAW_CAP_GROUP_ROUTER,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("reload_router_rules", CLAW_CAP_GROUP_ROUTER,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("session_command", CLAW_CAP_GROUP_SESSION,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("llm_config_command", CLAW_CAP_GROUP_LLM_CONFIG,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("lua_run_script", CLAW_CAP_GROUP_LUA,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("lua_run_script_async", CLAW_CAP_GROUP_LUA,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("lua_stop_async_job", CLAW_CAP_GROUP_LUA,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
    CLAW_CAP_EFFECTFUL("lua_stop_all_async_jobs", CLAW_CAP_GROUP_LUA,
                       CLAW_CAP_EFFECT_SIDE_EFFECT),
};

#define POLICY_TABLE_SIZE (sizeof(s_policy_table) / sizeof(s_policy_table[0]))

static const claw_cap_policy_entry_t *policy_lookup_n(const char *id,
                                                      size_t len)
{
    size_t i;

    if (!id || len == 0) {
        return NULL;
    }
    for (i = 0; i < POLICY_TABLE_SIZE; i++) {
        if (strlen(s_policy_table[i].id) == len &&
                strncmp(s_policy_table[i].id, id, len) == 0) {
            return &s_policy_table[i];
        }
    }
    return NULL;
}

const claw_cap_policy_entry_t *claw_cap_policy_lookup(const char *capability_id)
{
    size_t i;

    if (!capability_id || !capability_id[0]) {
        return NULL;
    }
    for (i = 0; i < POLICY_TABLE_SIZE; i++) {
        if (strcmp(s_policy_table[i].id, capability_id) == 0) {
            return &s_policy_table[i];
        }
    }
    return NULL;
}

static bool policy_group_matches(const claw_cap_policy_entry_t *entry,
                                 const char *group_id)
{
    return entry && entry->group_id && group_id &&
           strcmp(entry->group_id, group_id) == 0;
}

static claw_cap_auth_decision_t decision_for_effect(
    const claw_cap_policy_entry_t *entry)
{
    if (!entry) {
        return CLAW_CAP_AUTH_DENIED_UNKNOWN_CAPABILITY;
    }
    switch (entry->effect) {
    case CLAW_CAP_EFFECT_FILE_MUTATION:
        return CLAW_CAP_AUTH_DENIED_FILE_MUTATION;
    case CLAW_CAP_EFFECT_SCHEDULER_ADMIN:
        return CLAW_CAP_AUTH_DENIED_SCHEDULER_ADMIN;
    case CLAW_CAP_EFFECT_MEMORY_MUTATION:
        return CLAW_CAP_AUTH_DENIED_MEMORY_MUTATION;
    case CLAW_CAP_EFFECT_AUTOMATION_CONTROL:
        return CLAW_CAP_AUTH_DENIED_AUTOMATION_CONTROL;
    case CLAW_CAP_EFFECT_SIDE_EFFECT:
        return CLAW_CAP_AUTH_DENIED_SIDE_EFFECT;
    case CLAW_CAP_EFFECT_READ_ONLY:
    default:
        return CLAW_CAP_AUTH_ALLOWED;
    }
}

static claw_cap_auth_decision_t validate_tool_tokens(const char *tools_csv,
                                                     const char *match_id,
                                                     bool *out_listed)
{
    const char *cursor = tools_csv;
    bool listed = false;

    if (out_listed) {
        *out_listed = false;
    }
    if (!tools_csv || !tools_csv[0]) {
        return CLAW_CAP_AUTH_ALLOWED;
    }
    while (*cursor) {
        const char *comma = strchr(cursor, ',');
        size_t len = comma ? (size_t)(comma - cursor) : strlen(cursor);

        while (len > 0 && (cursor[0] == ' ' || cursor[0] == '\t')) {
            cursor++;
            len--;
        }
        while (len > 0 &&
                (cursor[len - 1] == ' ' || cursor[len - 1] == '\t')) {
            len--;
        }
        if (len == 0) {
            return CLAW_CAP_AUTH_DENIED_INVALID_REQUEST;
        }
        const claw_cap_policy_entry_t *tool = policy_lookup_n(cursor, len);

        if (!tool) {
            return CLAW_CAP_AUTH_DENIED_UNKNOWN_CAPABILITY;
        }
        if (tool->effect != CLAW_CAP_EFFECT_READ_ONLY) {
            return decision_for_effect(tool);
        }
        if (match_id && strlen(match_id) == len &&
                strncmp(match_id, cursor, len) == 0) {
            listed = true;
        }
        if (!comma) {
            break;
        }
        cursor = comma + 1;
    }
    if (out_listed) {
        *out_listed = listed;
    }
    return CLAW_CAP_AUTH_ALLOWED;
}

claw_cap_auth_decision_t claw_cap_policy_authorize_autonomous(
    const claw_cap_autonomous_request_t *request)
{
    const claw_cap_policy_entry_t *capability;

    if (!request) {
        return CLAW_CAP_AUTH_DENIED_INVALID_REQUEST;
    }
    if (!request->autonomous) {
        /* Owner/admin, console, Web, event-router and other trusted callers
         * keep their existing authorization and visibility rules. */
        return CLAW_CAP_AUTH_TRUSTED;
    }
    if (!request->identity_known) {
        return CLAW_CAP_AUTH_DENIED_IDENTITY_UNKNOWN;
    }
    if (!request->capability_id || !request->capability_id[0]) {
        return CLAW_CAP_AUTH_DENIED_INVALID_REQUEST;
    }
    if (request->definition == CLAW_CAP_DEFINITION_MISSING) {
        return CLAW_CAP_AUTH_DENIED_DEFINITION_MISSING;
    }
    if (request->definition != CLAW_CAP_DEFINITION_LOADED) {
        return CLAW_CAP_AUTH_DENIED_DEFINITION_INVALID;
    }

    capability = claw_cap_policy_lookup(request->capability_id);
    if (!capability) {
        return CLAW_CAP_AUTH_DENIED_UNKNOWN_CAPABILITY;
    }
    if (!policy_group_matches(capability, request->group_id)) {
        return CLAW_CAP_AUTH_DENIED_GROUP_MISMATCH;
    }
    if (request->tools_csv && request->tools_csv[0]) {
        bool listed = false;
        claw_cap_auth_decision_t decision =
            validate_tool_tokens(request->tools_csv, capability->id, &listed);

        if (decision != CLAW_CAP_AUTH_ALLOWED) {
            return decision;
        }
        return listed ? CLAW_CAP_AUTH_ALLOWED : CLAW_CAP_AUTH_DENIED_NOT_LISTED;
    }
    if (capability->effect != CLAW_CAP_EFFECT_READ_ONLY) {
        return decision_for_effect(capability);
    }
    if (!capability->default_safe) {
        return CLAW_CAP_AUTH_DENIED_NOT_LISTED;
    }
    return CLAW_CAP_AUTH_ALLOWED;
}

claw_cap_auth_decision_t claw_cap_policy_validate_tools(const char *tools_csv)
{
    return validate_tool_tokens(tools_csv, NULL, NULL);
}

bool claw_cap_policy_is_allowed(claw_cap_auth_decision_t decision)
{
    return decision == CLAW_CAP_AUTH_ALLOWED;
}

bool claw_cap_policy_default_read_only(const char *capability_id)
{
    const claw_cap_policy_entry_t *entry = claw_cap_policy_lookup(capability_id);

    return entry && entry->effect == CLAW_CAP_EFFECT_READ_ONLY &&
           entry->default_safe;
}

bool claw_cap_policy_bridge_denied(const char *capability_id)
{
    const claw_cap_policy_entry_t *entry = claw_cap_policy_lookup(capability_id);

    if (!entry) {
        /* Unknown IDs fail closed through a context-free delegation path. */
        return true;
    }
    return entry->effect == CLAW_CAP_EFFECT_FILE_MUTATION ||
           entry->effect == CLAW_CAP_EFFECT_AUTOMATION_CONTROL;
}

const char *claw_cap_effect_name(claw_cap_effect_t effect)
{
    switch (effect) {
    case CLAW_CAP_EFFECT_READ_ONLY:
        return "read_only";
    case CLAW_CAP_EFFECT_FILE_MUTATION:
        return "file_mutation";
    case CLAW_CAP_EFFECT_SCHEDULER_ADMIN:
        return "scheduler_admin";
    case CLAW_CAP_EFFECT_MEMORY_MUTATION:
        return "memory_mutation";
    case CLAW_CAP_EFFECT_AUTOMATION_CONTROL:
        return "automation_control";
    case CLAW_CAP_EFFECT_SIDE_EFFECT:
        return "side_effect";
    default:
        return "unknown";
    }
}

const char *claw_cap_auth_decision_name(claw_cap_auth_decision_t decision)
{
    switch (decision) {
    case CLAW_CAP_AUTH_TRUSTED:
        return "trusted";
    case CLAW_CAP_AUTH_ALLOWED:
        return "allowed";
    case CLAW_CAP_AUTH_DENIED_INVALID_REQUEST:
        return "denied_invalid_request";
    case CLAW_CAP_AUTH_DENIED_IDENTITY_UNKNOWN:
        return "denied_identity_unknown";
    case CLAW_CAP_AUTH_DENIED_UNKNOWN_CAPABILITY:
        return "denied_unknown_capability";
    case CLAW_CAP_AUTH_DENIED_FILE_MUTATION:
        return "denied_file_mutation";
    case CLAW_CAP_AUTH_DENIED_SCHEDULER_ADMIN:
        return "denied_scheduler_admin";
    case CLAW_CAP_AUTH_DENIED_MEMORY_MUTATION:
        return "denied_memory_mutation";
    case CLAW_CAP_AUTH_DENIED_AUTOMATION_CONTROL:
        return "denied_automation_control";
    case CLAW_CAP_AUTH_DENIED_SIDE_EFFECT:
        return "denied_side_effect";
    case CLAW_CAP_AUTH_DENIED_GROUP_MISMATCH:
        return "denied_group_mismatch";
    case CLAW_CAP_AUTH_DENIED_NOT_LISTED:
        return "denied_not_listed";
    case CLAW_CAP_AUTH_DENIED_DEFINITION_MISSING:
        return "denied_definition_missing";
    case CLAW_CAP_AUTH_DENIED_DEFINITION_INVALID:
        return "denied_definition_invalid";
    default:
        return "denied_invalid_decision";
    }
}
