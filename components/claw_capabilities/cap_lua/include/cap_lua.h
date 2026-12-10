/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "claw_cap_provenance.h"
#include "claw_core.h"
#include "claw_hw_registry.h"
#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *name;
    lua_CFunction open_fn;
} cap_lua_module_t;

typedef void (*cap_lua_exit_cleanup_fn_t)(lua_State *L);

#define CAP_LUA_JOB_NAME_MAX            32
#define CAP_LUA_JOB_EXCLUSIVE_MAX       32
#define CAP_LUA_JOB_PATH_MAX            192
#define CAP_LUA_JOB_ID_LEN              9

typedef enum {
    CAP_LUA_JOB_QUEUED = 0,
    CAP_LUA_JOB_RUNNING,
    CAP_LUA_JOB_DONE,
    CAP_LUA_JOB_FAILED,
    CAP_LUA_JOB_TIMEOUT,
    CAP_LUA_JOB_STOPPED,
} cap_lua_job_status_t;

typedef enum {
    CAP_LUA_JOB_EVENT_CREATED = 0,
    CAP_LUA_JOB_EVENT_RUNNING,
    CAP_LUA_JOB_EVENT_STOP_REQUESTED,
    CAP_LUA_JOB_EVENT_TERMINAL,
} cap_lua_job_event_type_t;

typedef struct {
    cap_lua_job_event_type_t type;
    cap_lua_job_status_t status;
    char job_id[CAP_LUA_JOB_ID_LEN];
    char name[CAP_LUA_JOB_NAME_MAX];
    char exclusive[CAP_LUA_JOB_EXCLUSIVE_MAX];
    char path[CAP_LUA_JOB_PATH_MAX];
} cap_lua_job_event_t;

typedef void (*cap_lua_job_event_cb_t)(const cap_lua_job_event_t *event, void *user_ctx);

typedef struct {
    char job_id[CAP_LUA_JOB_ID_LEN];
    char name[CAP_LUA_JOB_NAME_MAX];
    char exclusive[CAP_LUA_JOB_EXCLUSIVE_MAX];
    char path[CAP_LUA_JOB_PATH_MAX];
    cap_lua_job_status_t status;
} cap_lua_job_snapshot_t;

esp_err_t cap_lua_register_group(void);
esp_err_t cap_lua_add_package_path_dir(const char *dir);
/**
 * Explicitly mark one firmware-baked script as trusted.
 *
 * The path is SYSTEM-root-relative (for example
 * "/skills/skills_lab_downloader/scripts/download_package.lua"). Only an
 * Agent/sub-agent launch of exactly that read-only script may be upgraded from
 * delegated read-only authority to trusted script authority; router, autonomous
 * and external launches are never upgraded. Call before group init.
 *
 * This is deliberately a bounded, firmware-owned list, not a path prefix or a
 * script-supplied flag.
 */
esp_err_t cap_lua_register_trusted_script(const char *system_relative_path);
esp_err_t cap_lua_register_module(const char *name, lua_CFunction open_fn);
esp_err_t cap_lua_register_modules(const cap_lua_module_t *modules, size_t count);
esp_err_t cap_lua_register_exit_cleanup(cap_lua_exit_cleanup_fn_t cleanup_fn);
esp_err_t cap_lua_register_job_event_cb(cap_lua_job_event_cb_t cb, void *user_ctx);
esp_err_t cap_lua_unregister_job_event_cb(cap_lua_job_event_cb_t cb, void *user_ctx);
bool cap_lua_runtime_stop_requested(lua_State *L);
/** Cooperatively request cancellation of the Lua job owning L. */
bool cap_lua_runtime_request_stop(lua_State *L);
/** Return the async job ID owning L, or NULL outside a Lua job context. */
const char *cap_lua_runtime_job_id(lua_State *L);
/**
 * Return the captured caller provenance of the Lua job owning L, or NULL.
 *
 * The pointer is owned by the running job and stays valid for the script's
 * lifetime. The capability bridge uses it instead of accepting a caller,
 * channel or session supplied by the script.
 */
const claw_cap_provenance_t *cap_lua_runtime_provenance(lua_State *L);
/**
 * Return the provenance of the Lua job currently executing on this task, or
 * NULL. Nested launches (for example the `thread` module) inherit this value
 * instead of falling back to trusted/system authority.
 */
const claw_cap_provenance_t *cap_lua_current_provenance(void);

/**
 * Run a Lua script with an explicit, non-script-supplied provenance.
 *
 * A NULL/invalid provenance fails closed. Direct host entry points that are
 * intentionally trusted (CLI, system UI, test harness) must say so explicitly
 * through claw_cap_provenance_init_trusted_*(); external input must use
 * claw_cap_provenance_init_delegated_external().
 */
esp_err_t cap_lua_run_script_ex(const claw_cap_provenance_t *provenance,
                                const char *path,
                                const char *args_json,
                                uint32_t timeout_ms,
                                char *output,
                                size_t output_size);

/**
 * Run a Lua script synchronously.
 *
 * This compatibility entry point inherits the provenance of the Lua job that
 * is currently executing on this task. It fails closed outside a Lua job; host
 * entry points must use cap_lua_run_script_ex() to state their authority.
 */
esp_err_t cap_lua_run_script(const char *path,
                             const char *args_json,
                             uint32_t timeout_ms,
                             char *output,
                             size_t output_size);

/** Async counterpart of cap_lua_run_script_ex(); provenance is copied into the job. */
esp_err_t cap_lua_run_script_async_ex(const claw_cap_provenance_t *provenance,
                                      const char *path,
                                      const char *args_json,
                                      uint32_t timeout_ms,
                                      const char *name,
                                      const char *exclusive,
                                      bool replace,
                                      char *output,
                                      size_t output_size);

/**
 * Run a Lua script asynchronously.
 *
 * Inherits the provenance of the Lua job currently executing on this task and
 * fails closed outside a Lua job. The provenance is copied into the async job
 * context, so the worker never reconstructs it from script-visible data.
 */
esp_err_t cap_lua_run_script_async(const char *path,
                                   const char *args_json,
                                   uint32_t timeout_ms,
                                   const char *name,
                                   const char *exclusive,
                                   bool replace,
                                   char *output,
                                   size_t output_size);
size_t cap_lua_collect_active_jobs(cap_lua_job_snapshot_t *out, size_t max);
esp_err_t cap_lua_list_jobs(const char *status, char *output, size_t output_size);
esp_err_t cap_lua_get_job(const char *id_or_name, char *output, size_t output_size);
esp_err_t cap_lua_stop_job(const char *id_or_name,
                           uint32_t wait_ms,
                           char *output,
                           size_t output_size);
esp_err_t cap_lua_stop_all_jobs(const char *exclusive_filter,
                                uint32_t wait_ms,
                                char *output,
                                size_t output_size);

size_t cap_lua_get_active_async_job_count(void);

/* Format "lua/job/<id>" for the currently running Lua job's task, or NULL
 * outside any job context. Pointer stays valid for the job's lifetime. */
const char *cap_lua_current_owner_tag(void);

/* Bind once before starting Lua jobs; the application owns the registry. */
esp_err_t cap_lua_set_hw_registry(claw_hw_registry_handle_t registry);

#ifdef __cplusplus
}
#endif
