/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Deny-by-default capability policy for autonomous (automation) executions and
 * for the context-free Lua capability bridge.
 *
 * The table is the single source of truth for capability side effects. It is
 * deliberately free of ESP-IDF, FreeRTOS and cJSON dependencies so the exact
 * production policy can be compiled and exercised by host tests.
 *
 * Authorization order:
 *   1. Callers that are not on the autonomous automation channel keep the
 *      existing LLM visibility/flags/authorizer behavior (trusted/legacy).
 *   2. An autonomous caller must have a known automation identity, a loadable
 *      and parseable definition, an exact capability ID from the read-only
 *      allowlist, and the registry group that the table records for that ID.
 *   3. An explicit per-task tool list is exclusive and is validated in full:
 *      one unknown or effectful entry invalidates the run instead of silently
 *      dropping that entry.
 *
 * Group visibility itself remains enforced by the capability registry before
 * this policy is consulted; the group check here makes the policy independent
 * from caller-supplied group names and catches table/registry drift.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Side-effect class of a registered capability ID. */
typedef enum {
    /** No device state is changed by the capability. */
    CLAW_CAP_EFFECT_READ_ONLY = 0,
    /** Creates, overwrites, copies, moves or deletes a file. */
    CLAW_CAP_EFFECT_FILE_MUTATION,
    /** Adds/updates/removes/triggers/reloads scheduler entries. */
    CLAW_CAP_EFFECT_SCHEDULER_ADMIN,
    /** Stores, updates or forgets persistent memory. */
    CLAW_CAP_EFFECT_MEMORY_MUTATION,
    /** Creates/updates/deletes/runs/cancels/confirms automations or drafts. */
    CLAW_CAP_EFFECT_AUTOMATION_CONTROL,
    /** Any other externally visible or administrative effect. */
    CLAW_CAP_EFFECT_SIDE_EFFECT,
} claw_cap_effect_t;

/** One exact capability ID and the policy assigned to it. */
typedef struct {
    /** Exact registered capability ID (never a prefix). */
    const char *id;
    /** Registered capability group that owns the ID. */
    const char *group_id;
    claw_cap_effect_t effect;
    /**
     * Member of the historical default read-only set used when an automation
     * has no explicit tool list. Explicit lists may also name other
     * CLAW_CAP_EFFECT_READ_ONLY entries.
     */
    bool default_safe;
} claw_cap_policy_entry_t;

/** Definition availability supplied by the automation store adapter. */
typedef enum {
    /** The definition file was read and parsed. */
    CLAW_CAP_DEFINITION_LOADED = 0,
    /** The definition file is missing or unreadable. */
    CLAW_CAP_DEFINITION_MISSING,
    /** The definition exists but its JSON/tools are malformed. */
    CLAW_CAP_DEFINITION_INVALID,
} claw_cap_definition_state_t;

/** Inputs to the autonomous capability policy. */
typedef struct {
    /** True only for a caller on the autonomous `automation` channel. */
    bool autonomous;
    /** True only when the session yielded a valid `auto_<automation-id>`. */
    bool identity_known;
    /** Descriptor ID requested by the model or delegation. */
    const char *capability_id;
    /** Group reported by the capability registry for that descriptor. */
    const char *group_id;
    /** Definition load/parse state for the automation identity. */
    claw_cap_definition_state_t definition;
    /**
     * `claw_automation_def_t.tools_csv` when the definition has an explicit
     * list, otherwise NULL or "". Entries are comma-separated exact IDs.
     */
    const char *tools_csv;
} claw_cap_autonomous_request_t;

/** Stable policy decision, logged by the automation authorizer and host tests. */
typedef enum {
    /** Non-autonomous caller: existing authorization paths still apply. */
    CLAW_CAP_AUTH_TRUSTED = 0,
    /** Autonomous caller explicitly allowed by the read-only policy. */
    CLAW_CAP_AUTH_ALLOWED,
    /** Missing request fields or an empty explicit tool token. */
    CLAW_CAP_AUTH_DENIED_INVALID_REQUEST,
    /** The session did not yield an automation identity. */
    CLAW_CAP_AUTH_DENIED_IDENTITY_UNKNOWN,
    /** Capability ID is not in the immutable policy table. */
    CLAW_CAP_AUTH_DENIED_UNKNOWN_CAPABILITY,
    CLAW_CAP_AUTH_DENIED_FILE_MUTATION,
    CLAW_CAP_AUTH_DENIED_SCHEDULER_ADMIN,
    CLAW_CAP_AUTH_DENIED_MEMORY_MUTATION,
    CLAW_CAP_AUTH_DENIED_AUTOMATION_CONTROL,
    CLAW_CAP_AUTH_DENIED_SIDE_EFFECT,
    /** Registry group does not match the policy entry for the ID. */
    CLAW_CAP_AUTH_DENIED_GROUP_MISMATCH,
    /** Read-only, but not in the default set or the explicit list. */
    CLAW_CAP_AUTH_DENIED_NOT_LISTED,
    /** The automation definition is missing or unreadable. */
    CLAW_CAP_AUTH_DENIED_DEFINITION_MISSING,
    /** The automation definition or its tools list is malformed. */
    CLAW_CAP_AUTH_DENIED_DEFINITION_INVALID,
} claw_cap_auth_decision_t;

/** Look up one exact capability ID. Never performs prefix matching. */
const claw_cap_policy_entry_t *claw_cap_policy_lookup(const char *capability_id);

/**
 * Decide one autonomous capability call.
 *
 * A NULL request is denied. Non-autonomous callers return
 * #CLAW_CAP_AUTH_TRUSTED. Autonomous callers fail closed for an unknown
 * identity, a missing/invalid definition, an unknown capability, a group
 * mismatch, an effectful capability, or a capability that is not present in
 * the applicable read-only list. When `tools_csv` is non-empty every entry is
 * validated; a single unknown/effectful entry denies the whole run.
 */
claw_cap_auth_decision_t claw_cap_policy_authorize_autonomous(
    const claw_cap_autonomous_request_t *request);

/** True only for #CLAW_CAP_AUTH_ALLOWED. */
bool claw_cap_policy_is_allowed(claw_cap_auth_decision_t decision);

/**
 * Validate a complete comma-separated explicit tool list at definition-save
 * time. NULL/"" is allowed (the default read-only set applies). Every entry
 * must be an exact read-only policy ID; empty entries, unknown IDs and effect
 * classes return their specific denial so the caller can reject the save with
 * a diagnosable error. The authorizer re-validates the same list at call time;
 * this helper is defense in depth, not the authorization boundary.
 */
claw_cap_auth_decision_t claw_cap_policy_validate_tools(const char *tools_csv);

/**
 * True when a capability is a member of the historical default read-only set.
 * Used by deterministic capability tasks that execute without an LLM.
 */
bool claw_cap_policy_default_read_only(const char *capability_id);

/**
 * True when the context-free Lua capability bridge must refuse this ID.
 *
 * The bridge currently cannot prove its caller provenance, so it denies the
 * automation-control and file-mutation classes outright. Unknown IDs also fail
 * closed here. Scheduler and message-sending capabilities stay available
 * because bundled trusted scripts and the legacy scheduler workflow depend on
 * them; that delegated-context gap is documented in
 * docs/development/automations.md.
 */
bool claw_cap_policy_bridge_denied(const char *capability_id);

/** Human-readable effect name for logs. */
const char *claw_cap_effect_name(claw_cap_effect_t effect);

/** Human-readable decision name for logs and host tests. */
const char *claw_cap_auth_decision_name(claw_cap_auth_decision_t decision);

#ifdef __cplusplus
}
#endif
