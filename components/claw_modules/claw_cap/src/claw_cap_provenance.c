/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Pure AUTO-03 delegated-provenance policy. Host tests compile this file
 * directly; keep it free of ESP-IDF, FreeRTOS, cJSON and Lua dependencies.
 */
#include "claw_cap_provenance.h"

#include <stdatomic.h>
#include <string.h>

static atomic_uint s_next_provenance_token = ATOMIC_VAR_INIT(1U);

static uint32_t provenance_next_token(void)
{
    uint32_t token = (uint32_t)atomic_fetch_add_explicit(&s_next_provenance_token,
                                                         1U,
                                                         memory_order_relaxed);

    /* 0 is reserved for "no provenance". */
    return token ? token : 1U;
}

static bool provenance_origin_is_known(claw_cap_provenance_origin_t origin)
{
    return origin >= CLAW_CAP_PROVENANCE_TRUSTED_SYSTEM &&
           origin <= CLAW_CAP_PROVENANCE_DELEGATED_EXTERNAL;
}

static claw_cap_provenance_caller_t provenance_caller_for_origin(
    claw_cap_provenance_origin_t origin)
{
    switch (origin) {
    case CLAW_CAP_PROVENANCE_TRUSTED_SYSTEM:
        return CLAW_CAP_PROVENANCE_CALLER_SYSTEM;
    case CLAW_CAP_PROVENANCE_TRUSTED_CONSOLE:
        return CLAW_CAP_PROVENANCE_CALLER_CONSOLE;
    case CLAW_CAP_PROVENANCE_DELEGATED_AGENT:
        return CLAW_CAP_PROVENANCE_CALLER_AGENT;
    case CLAW_CAP_PROVENANCE_DELEGATED_SUB_AGENT:
        return CLAW_CAP_PROVENANCE_CALLER_SUB_AGENT;
    case CLAW_CAP_PROVENANCE_DELEGATED_AUTONOMOUS:
    case CLAW_CAP_PROVENANCE_DELEGATED_ROUTER:
    case CLAW_CAP_PROVENANCE_DELEGATED_EXTERNAL:
        /* All are dispatched as ordinary Agent callers so the registry
         * authorizer/visibility checks stay transitive. */
        return CLAW_CAP_PROVENANCE_CALLER_AGENT;
    case CLAW_CAP_PROVENANCE_NONE:
    default:
        return CLAW_CAP_PROVENANCE_CALLER_INVALID;
    }
}

static void provenance_copy_bounded(char *dst, size_t dst_size, const char *src)
{
    size_t length;

    if (!dst || dst_size == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    length = strlen(src);
    if (length >= dst_size) {
        length = dst_size - 1;
    }
    memcpy(dst, src, length);
    dst[length] = '\0';
}

static bool provenance_string_is_bounded(const char *value, size_t size)
{
    return value && memchr(value, '\0', size) != NULL;
}

void claw_cap_provenance_reset(claw_cap_provenance_t *provenance)
{
    if (provenance) {
        memset(provenance, 0, sizeof(*provenance));
    }
}

void claw_cap_provenance_init(claw_cap_provenance_t *provenance,
                              claw_cap_provenance_origin_t origin,
                              bool asynchronous,
                              const char *channel,
                              const char *session_id,
                              const char *chat_id,
                              const char *source_cap)
{
    if (!provenance) {
        return;
    }

    memset(provenance, 0, sizeof(*provenance));
    if (!provenance_origin_is_known(origin)) {
        /* Leave magic/token at zero: this is an explicit NONE record. */
        return;
    }

    provenance->magic = CLAW_CAP_PROVENANCE_MAGIC;
    provenance->token = provenance_next_token();
    provenance->origin = origin;
    provenance->caller = (uint8_t)provenance_caller_for_origin(origin);
    provenance->asynchronous = asynchronous;
    provenance_copy_bounded(provenance->channel,
                            sizeof(provenance->channel),
                            channel);
    provenance_copy_bounded(provenance->session_id,
                            sizeof(provenance->session_id),
                            session_id);
    provenance_copy_bounded(provenance->chat_id,
                            sizeof(provenance->chat_id),
                            chat_id);
    provenance_copy_bounded(provenance->source_cap,
                            sizeof(provenance->source_cap),
                            source_cap);
}

void claw_cap_provenance_capture(claw_cap_provenance_t *provenance,
                                 claw_cap_provenance_caller_t caller,
                                 const char *channel,
                                 const char *session_id,
                                 const char *chat_id,
                                 const char *source_cap,
                                 bool asynchronous)
{
    claw_cap_provenance_origin_t origin = CLAW_CAP_PROVENANCE_NONE;

    if (caller < CLAW_CAP_PROVENANCE_CALLER_SYSTEM ||
            caller > CLAW_CAP_PROVENANCE_CALLER_SUB_AGENT) {
        claw_cap_provenance_init(provenance,
                                 CLAW_CAP_PROVENANCE_NONE,
                                 asynchronous,
                                 NULL, NULL, NULL, NULL);
        return;
    }

    if (source_cap && strcmp(source_cap,
                             CLAW_CAP_PROVENANCE_SOURCE_EVENT_ROUTER) == 0) {
        /* Router rules are mutable user configuration, so a router dispatch is
         * never explicit trusted-host authority even when it carries SYSTEM. */
        origin = CLAW_CAP_PROVENANCE_DELEGATED_ROUTER;
    } else {
        switch (caller) {
        case CLAW_CAP_PROVENANCE_CALLER_SYSTEM:
            /* An autonomous SYSTEM context must not carry system bypass into
             * the delegated script. Downgrade it to an Agent caller so the
             * existing deny-by-default automation authorizer still applies. */
            if (channel && strcmp(channel, "automation") == 0) {
                origin = CLAW_CAP_PROVENANCE_DELEGATED_AUTONOMOUS;
            } else {
                origin = CLAW_CAP_PROVENANCE_TRUSTED_SYSTEM;
            }
            break;
        case CLAW_CAP_PROVENANCE_CALLER_CONSOLE:
            origin = CLAW_CAP_PROVENANCE_TRUSTED_CONSOLE;
            break;
        case CLAW_CAP_PROVENANCE_CALLER_AGENT:
            origin = CLAW_CAP_PROVENANCE_DELEGATED_AGENT;
            break;
        case CLAW_CAP_PROVENANCE_CALLER_SUB_AGENT:
            origin = CLAW_CAP_PROVENANCE_DELEGATED_SUB_AGENT;
            break;
        default:
            origin = CLAW_CAP_PROVENANCE_NONE;
            break;
        }
    }

    claw_cap_provenance_init(provenance,
                             origin,
                             asynchronous,
                             channel,
                             session_id,
                             chat_id,
                             source_cap);
}

void claw_cap_provenance_init_trusted_system(claw_cap_provenance_t *provenance,
                                             bool asynchronous)
{
    claw_cap_provenance_init(provenance,
                             CLAW_CAP_PROVENANCE_TRUSTED_SYSTEM,
                             asynchronous,
                             NULL,
                             NULL,
                             NULL,
                             NULL);
}

void claw_cap_provenance_init_trusted_console(claw_cap_provenance_t *provenance,
                                              bool asynchronous)
{
    claw_cap_provenance_init(provenance,
                             CLAW_CAP_PROVENANCE_TRUSTED_CONSOLE,
                             asynchronous,
                             NULL,
                             NULL,
                             NULL,
                             NULL);
}

void claw_cap_provenance_init_delegated_external(claw_cap_provenance_t *provenance,
                                                 bool asynchronous)
{
    claw_cap_provenance_init(provenance,
                             CLAW_CAP_PROVENANCE_DELEGATED_EXTERNAL,
                             asynchronous,
                             NULL,
                             NULL,
                             NULL,
                             NULL);
}

bool claw_cap_provenance_is_valid(const claw_cap_provenance_t *provenance)
{
    if (!provenance ||
            provenance->magic != CLAW_CAP_PROVENANCE_MAGIC ||
            provenance->token == 0 ||
            !provenance_origin_is_known(provenance->origin)) {
        return false;
    }
    if (provenance->caller !=
            (uint8_t)provenance_caller_for_origin(provenance->origin)) {
        return false;
    }
    /* Defense in depth: a trusted token must never claim the autonomous
     * channel. That combination is ambiguous and fails closed. */
    if ((provenance->origin == CLAW_CAP_PROVENANCE_TRUSTED_SYSTEM ||
            provenance->origin == CLAW_CAP_PROVENANCE_TRUSTED_CONSOLE) &&
            strcmp(provenance->channel, "automation") == 0) {
        return false;
    }
    if (!provenance_string_is_bounded(provenance->channel,
                                      sizeof(provenance->channel)) ||
            !provenance_string_is_bounded(provenance->session_id,
                                          sizeof(provenance->session_id)) ||
            !provenance_string_is_bounded(provenance->chat_id,
                                          sizeof(provenance->chat_id)) ||
            !provenance_string_is_bounded(provenance->source_cap,
                                          sizeof(provenance->source_cap))) {
        return false;
    }
    return true;
}

bool claw_cap_provenance_is_trusted(const claw_cap_provenance_t *provenance)
{
    if (!claw_cap_provenance_is_valid(provenance)) {
        return false;
    }
    return provenance->origin == CLAW_CAP_PROVENANCE_TRUSTED_SYSTEM ||
           provenance->origin == CLAW_CAP_PROVENANCE_TRUSTED_CONSOLE;
}

claw_cap_provenance_caller_t claw_cap_provenance_effective_caller(
    const claw_cap_provenance_t *provenance)
{
    if (!claw_cap_provenance_is_valid(provenance)) {
        return CLAW_CAP_PROVENANCE_CALLER_INVALID;
    }
    return (claw_cap_provenance_caller_t)provenance->caller;
}

bool claw_cap_provenance_can_upgrade_script(
    const claw_cap_provenance_t *provenance)
{
    if (!claw_cap_provenance_is_valid(provenance)) {
        return false;
    }
    /* An autonomous-channel record must never be upgraded into trusted system
     * authority. */
    if (strcmp(provenance->channel, "automation") == 0) {
        return false;
    }
    /* Only an ordinary Agent/sub-agent launch may be upgraded by an explicit
     * firmware-owned script marker. Router/autonomous/external launches stay
     * delegated even if they name a marked path. */
    return provenance->origin == CLAW_CAP_PROVENANCE_DELEGATED_AGENT ||
           provenance->origin == CLAW_CAP_PROVENANCE_DELEGATED_SUB_AGENT;
}

void claw_cap_provenance_upgrade_trusted_script(
    claw_cap_provenance_t *provenance)
{
    if (!claw_cap_provenance_can_upgrade_script(provenance)) {
        return;
    }
    provenance->origin = CLAW_CAP_PROVENANCE_TRUSTED_SYSTEM;
    provenance->caller = (uint8_t)CLAW_CAP_PROVENANCE_CALLER_SYSTEM;
    /* Refresh the token so the upgraded authority is distinguishable from the
     * delegated record it replaced. */
    provenance->token = provenance_next_token();
}

bool claw_cap_provenance_copy(claw_cap_provenance_t *dst,
                              const claw_cap_provenance_t *src)
{
    if (!dst) {
        return false;
    }
    if (!claw_cap_provenance_is_valid(src)) {
        memset(dst, 0, sizeof(*dst));
        return false;
    }
    *dst = *src;
    return true;
}

void claw_cap_provenance_build_call_view(
    const claw_cap_provenance_t *provenance,
    const char *script_chat_id,
    const char *script_source_cap,
    claw_cap_provenance_call_view_t *out_view)
{
    if (!out_view) {
        return;
    }
    memset(out_view, 0, sizeof(*out_view));
    out_view->caller = CLAW_CAP_PROVENANCE_CALLER_INVALID;

    if (!claw_cap_provenance_is_valid(provenance)) {
        return;
    }

    out_view->valid = true;
    out_view->caller = (claw_cap_provenance_caller_t)provenance->caller;
    /* Authority-relevant fields are always the captured ones. */
    out_view->channel = provenance->channel[0] ? provenance->channel : NULL;
    out_view->session_id = provenance->session_id[0] ? provenance->session_id : NULL;
    /* Destination/attribution hints may fall back to the script only when the
     * captured caller did not provide them. */
    out_view->chat_id = provenance->chat_id[0] ? provenance->chat_id :
                        (script_chat_id && script_chat_id[0] ? script_chat_id : NULL);
    out_view->source_cap = provenance->source_cap[0] ? provenance->source_cap :
                           (script_source_cap && script_source_cap[0] ? script_source_cap : NULL);
}

claw_cap_bridge_decision_t claw_cap_provenance_bridge_authorize(
    const claw_cap_provenance_t *provenance, const char *capability_id)
{
    const claw_cap_policy_entry_t *entry = NULL;

    if (!claw_cap_provenance_is_valid(provenance)) {
        return CLAW_CAP_BRIDGE_DENY_MISSING_PROVENANCE;
    }

    entry = claw_cap_policy_lookup(capability_id);
    if (!entry) {
        /* Unknown IDs fail closed for every provenance class: the immutable
         * table is the single source of truth for delegated capabilities. */
        return CLAW_CAP_BRIDGE_DENY_UNKNOWN_CAPABILITY;
    }

    if (claw_cap_provenance_is_trusted(provenance)) {
        return CLAW_CAP_BRIDGE_ALLOW;
    }

    /* Ordinary Agent/sub-agent/external delegation is read-only. This closes
     * the direct-tool/confirmation, file-mutation, scheduler-admin, memory and
     * messaging/HTTP bypasses while preserving harmless inspection calls. */
    if (entry->effect == CLAW_CAP_EFFECT_READ_ONLY) {
        return CLAW_CAP_BRIDGE_ALLOW;
    }
    return CLAW_CAP_BRIDGE_DENY_EFFECT;
}

const char *claw_cap_provenance_origin_name(claw_cap_provenance_origin_t origin)
{
    switch (origin) {
    case CLAW_CAP_PROVENANCE_TRUSTED_SYSTEM:
        return "trusted_system";
    case CLAW_CAP_PROVENANCE_TRUSTED_CONSOLE:
        return "trusted_console";
    case CLAW_CAP_PROVENANCE_DELEGATED_AGENT:
        return "delegated_agent";
    case CLAW_CAP_PROVENANCE_DELEGATED_SUB_AGENT:
        return "delegated_sub_agent";
    case CLAW_CAP_PROVENANCE_DELEGATED_AUTONOMOUS:
        return "delegated_autonomous";
    case CLAW_CAP_PROVENANCE_DELEGATED_ROUTER:
        return "delegated_router";
    case CLAW_CAP_PROVENANCE_DELEGATED_EXTERNAL:
        return "delegated_external";
    case CLAW_CAP_PROVENANCE_NONE:
    default:
        return "none";
    }
}

const char *claw_cap_bridge_decision_name(claw_cap_bridge_decision_t decision)
{
    switch (decision) {
    case CLAW_CAP_BRIDGE_ALLOW:
        return "allow";
    case CLAW_CAP_BRIDGE_DENY_MISSING_PROVENANCE:
        return "deny_missing_provenance";
    case CLAW_CAP_BRIDGE_DENY_UNKNOWN_CAPABILITY:
        return "deny_unknown_capability";
    case CLAW_CAP_BRIDGE_DENY_EFFECT:
        return "deny_effect";
    default:
        return "deny_invalid_decision";
    }
}
