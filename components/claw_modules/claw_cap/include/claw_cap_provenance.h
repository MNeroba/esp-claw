/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Non-overridable caller provenance for delegated execution (AUTO-03).
 *
 * A capability launcher that delegates work to another executor (today the Lua
 * runtime) captures the original caller here before control leaves the
 * dispatcher. The delegated executor may copy the token into its own job
 * lifecycle, but it must never accept a caller, channel, session or permission
 * set supplied by the delegated script/program itself.
 *
 * This translation unit is deliberately free of ESP-IDF, FreeRTOS, cJSON and
 * Lua dependencies so the exact production policy can be compiled and
 * exercised by host tests.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "claw_cap_policy.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Marks an initialized provenance record. */
#define CLAW_CAP_PROVENANCE_MAGIC 0x50525647U /* "PRVG" */

/* Bounded copies. A longer source value is truncated, never stored unbounded. */
#define CLAW_CAP_PROVENANCE_CHANNEL_MAX 32
#define CLAW_CAP_PROVENANCE_SESSION_MAX 128
#define CLAW_CAP_PROVENANCE_CHAT_MAX    64
#define CLAW_CAP_PROVENANCE_SOURCE_MAX  48

/**
 * Caller values mirrored from claw_cap_caller_t.
 *
 * They are kept as plain integers so this unit does not pull in claw_core.h
 * (which depends on FreeRTOS). cap_lua.c asserts the numeric equivalence at
 * compile time.
 */
typedef enum {
    CLAW_CAP_PROVENANCE_CALLER_INVALID = -1,
    CLAW_CAP_PROVENANCE_CALLER_SYSTEM = 0,
    CLAW_CAP_PROVENANCE_CALLER_AGENT = 1,
    CLAW_CAP_PROVENANCE_CALLER_CONSOLE = 2,
    CLAW_CAP_PROVENANCE_CALLER_SUB_AGENT = 3,
} claw_cap_provenance_caller_t;

/**
 * SYSTEM dispatches from the event router carry the router's source cap but no
 * rule-author provenance. They are treated as delegated because a router rule
 * is user-configurable configuration, not an explicit trusted host launch.
 */
#define CLAW_CAP_PROVENANCE_SOURCE_EVENT_ROUTER "claw_event_router"

/** How a delegated execution was authorized by its launcher. */
typedef enum {
    /** No usable provenance: every delegated call must fail closed. */
    CLAW_CAP_PROVENANCE_NONE = 0,
    /** Explicit trusted system launch (System UI, trusted host API). */
    CLAW_CAP_PROVENANCE_TRUSTED_SYSTEM,
    /** Explicit trusted local console/CLI launch. */
    CLAW_CAP_PROVENANCE_TRUSTED_CONSOLE,
    /** Ordinary agent launch: read-only delegated calls only. */
    CLAW_CAP_PROVENANCE_DELEGATED_AGENT,
    /** Sub-agent launch: read-only delegated calls only. */
    CLAW_CAP_PROVENANCE_DELEGATED_SUB_AGENT,
    /**
     * A SYSTEM caller whose context is the autonomous `automation` channel.
     * It is downgraded to an Agent caller so the deny-by-default automation
     * authorizer remains transitive.
     */
    CLAW_CAP_PROVENANCE_DELEGATED_AUTONOMOUS,
    /**
     * Event-router `run_script` dispatch. Router rules are user-configurable,
     * so the router's SYSTEM dispatch is not trusted host authority.
     */
    CLAW_CAP_PROVENANCE_DELEGATED_ROUTER,
    /** Explicitly untrusted/external launch (for example MCP input). */
    CLAW_CAP_PROVENANCE_DELEGATED_EXTERNAL,
} claw_cap_provenance_origin_t;

/**
 * Bounded, self-describing caller provenance token.
 *
 * The token is an opaque marker, not an authenticator: it is never exposed to
 * Lua or to a script-visible global. It exists so a copied record can be
 * distinguished from a zeroed/uninitialized one and so missing/ambiguous
 * handoffs fail closed instead of silently becoming SYSTEM authority.
 */
typedef struct {
    uint32_t magic;
    uint32_t token;
    claw_cap_provenance_origin_t origin;
    uint8_t caller;      /**< claw_cap_provenance_caller_t value */
    bool asynchronous;   /**< Job is executed by the async Lua lifecycle. */
    uint8_t reserved[2];
    char channel[CLAW_CAP_PROVENANCE_CHANNEL_MAX];
    char session_id[CLAW_CAP_PROVENANCE_SESSION_MAX];
    char chat_id[CLAW_CAP_PROVENANCE_CHAT_MAX];
    char source_cap[CLAW_CAP_PROVENANCE_SOURCE_MAX];
} claw_cap_provenance_t;

/** Resolved fields a delegated executor may use for one capability call. */
typedef struct {
    bool valid;
    claw_cap_provenance_caller_t caller;
    /** Never taken from a delegated script. */
    const char *channel;
    /** Never taken from a delegated script. */
    const char *session_id;
    /**
     * Destination hint. A delegated script may supply it only when the
     * captured provenance has no chat id; it never changes authorization.
     */
    const char *chat_id;
    /** Attribution hint with the same fallback rule as chat_id. */
    const char *source_cap;
} claw_cap_provenance_call_view_t;

/** Lua bridge authorization result. */
typedef enum {
    CLAW_CAP_BRIDGE_ALLOW = 0,
    /** Provenance is absent, zeroed, corrupt or internally inconsistent. */
    CLAW_CAP_BRIDGE_DENY_MISSING_PROVENANCE,
    /** Capability ID is not in the immutable policy table. */
    CLAW_CAP_BRIDGE_DENY_UNKNOWN_CAPABILITY,
    /** Delegated caller requested an effectful capability. */
    CLAW_CAP_BRIDGE_DENY_EFFECT,
} claw_cap_bridge_decision_t;

/** Reset a record to an invalid/NONE state. */
void claw_cap_provenance_reset(claw_cap_provenance_t *provenance);

/** Initialize an explicit record. Unknown origins produce an invalid record. */
void claw_cap_provenance_init(claw_cap_provenance_t *provenance,
                              claw_cap_provenance_origin_t origin,
                              bool asynchronous,
                              const char *channel,
                              const char *session_id,
                              const char *chat_id,
                              const char *source_cap);

/**
 * Capture provenance from the original caller before delegating execution.
 *
 * - SYSTEM outside the autonomous channel -> trusted system, except
 *   event-router dispatches, which are delegated router authority.
 * - SYSTEM on the autonomous `automation` channel -> delegated autonomous
 *   (effective caller becomes AGENT).
 * - CONSOLE -> trusted console.
 * - AGENT/SUB_AGENT -> delegated, read-only only.
 * - Anything else -> NONE (fails closed).
 */
void claw_cap_provenance_capture(claw_cap_provenance_t *provenance,
                                 claw_cap_provenance_caller_t caller,
                                 const char *channel,
                                 const char *session_id,
                                 const char *chat_id,
                                 const char *source_cap,
                                 bool asynchronous);

/** Explicit trusted host launchers. */
void claw_cap_provenance_init_trusted_system(claw_cap_provenance_t *provenance,
                                             bool asynchronous);
void claw_cap_provenance_init_trusted_console(claw_cap_provenance_t *provenance,
                                              bool asynchronous);
/** External input that is allowed to run Lua but has no system authority. */
void claw_cap_provenance_init_delegated_external(claw_cap_provenance_t *provenance,
                                                 bool asynchronous);

/** True only for a fully initialized, internally consistent record. */
bool claw_cap_provenance_is_valid(const claw_cap_provenance_t *provenance);

/** True for explicit system/console provenance that keeps effectful access. */
bool claw_cap_provenance_is_trusted(const claw_cap_provenance_t *provenance);

/**
 * True when a delegated Agent/sub-agent launch may be upgraded to trusted
 * script authority by an explicit trusted-script marker.
 *
 * Router, autonomous and external provenance never upgrade; a script path
 * marker is a firmware-owned decision, not a launcher-supplied one.
 */
bool claw_cap_provenance_can_upgrade_script(const claw_cap_provenance_t *provenance);

/**
 * Upgrade an eligible delegated Agent/sub-agent provenance to trusted system
 * script authority in place, preserving channel/session/chat/source context and
 * refreshing the token. No-op for invalid, already trusted, router, autonomous
 * or external provenance.
 */
void claw_cap_provenance_upgrade_trusted_script(
    claw_cap_provenance_t *provenance);

/** Effective caller for capability dispatch, or CALLER_INVALID. */
claw_cap_provenance_caller_t claw_cap_provenance_effective_caller(
    const claw_cap_provenance_t *provenance);

/**
 * Copy one provenance token into a job/execution record.
 *
 * Returns false and resets @p dst when @p src is missing or ambiguous, which is
 * the fail-closed handoff used by the async Lua job lifecycle.
 */
bool claw_cap_provenance_copy(claw_cap_provenance_t *dst,
                              const claw_cap_provenance_t *src);

/**
 * Build the non-overridable call view for a delegated capability call.
 *
 * There is intentionally no parameter for a script-supplied channel or session:
 * those fields always come from the captured provenance. The script may supply
 * only a destination chat id and source attribution, and only as a fallback
 * when the captured context has none.
 */
void claw_cap_provenance_build_call_view(
    const claw_cap_provenance_t *provenance,
    const char *script_chat_id,
    const char *script_source_cap,
    claw_cap_provenance_call_view_t *out_view);

/**
 * Authorize one capability call made through a delegated executor.
 *
 * Trusted system/console provenance keeps the pre-existing effectful access.
 * Every delegated origin may call only `CLAW_CAP_EFFECT_READ_ONLY` IDs; all
 * effect classes (automation control/confirmation, file mutation, scheduler
 * administration, memory mutation, messaging/HTTP and other side effects) are
 * denied. Unknown IDs and missing/ambiguous provenance always fail closed.
 */
claw_cap_bridge_decision_t claw_cap_provenance_bridge_authorize(
    const claw_cap_provenance_t *provenance, const char *capability_id);

/** Human-readable origin/decision names for logs and host tests. */
const char *claw_cap_provenance_origin_name(claw_cap_provenance_origin_t origin);
const char *claw_cap_bridge_decision_name(claw_cap_bridge_decision_t decision);

#ifdef __cplusplus
}
#endif
