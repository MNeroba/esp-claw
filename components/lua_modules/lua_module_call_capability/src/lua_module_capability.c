/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_capability.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "cap_lua.h"
#include "claw_cap.h"
#include "esp_err.h"
#include "esp_log.h"
#include "lauxlib.h"

#define LUA_MODULE_CAPABILITY_NAME "capability"
#define LUA_MODULE_CAPABILITY_DEFAULT_OUTPUT_SIZE (64 * 1024)
#define LUA_MODULE_CAPABILITY_MAX_OUTPUT_SIZE     (256 * 1024)

static const char *TAG = "lua_capability";

static const char *lua_module_capability_get_string_field(lua_State *L,
                                                          int index,
                                                          const char *field_name)
{
    const char *value = NULL;

    index = lua_absindex(L, index);
    lua_getfield(L, index, field_name);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return NULL;
    }
    if (!lua_isstring(L, -1)) {
        lua_pop(L, 1);
        luaL_error(L, "field '%s' must be a string", field_name);
    }

    value = lua_tostring(L, -1);
    lua_pop(L, 1);
    return value;
}

static const char *lua_module_capability_get_args_string_field(lua_State *L,
                                                               const char *field_name)
{
    const char *value = NULL;

    lua_getglobal(L, "args");
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return NULL;
    }

    lua_getfield(L, -1, field_name);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 2);
        return NULL;
    }
    if (!lua_isstring(L, -1)) {
        lua_pop(L, 2);
        luaL_error(L, "global args.%s must be a string", field_name);
    }

    value = lua_tostring(L, -1);
    lua_pop(L, 2);
    return value;
}

static size_t lua_module_capability_get_size_field(lua_State *L,
                                                   int index,
                                                   const char *field_name,
                                                   size_t default_value,
                                                   size_t min_value,
                                                   size_t max_value)
{
    lua_Number value;
    size_t size_value;

    if (lua_isnoneornil(L, index)) {
        return default_value;
    }

    index = lua_absindex(L, index);
    lua_getfield(L, index, field_name);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return default_value;
    }
    if (!lua_isnumber(L, -1)) {
        lua_pop(L, 1);
        luaL_error(L, "field '%s' must be a number", field_name);
    }

    value = lua_tonumber(L, -1);
    lua_pop(L, 1);

    if (value < (lua_Number)min_value) {
        return min_value;
    }
    if (value > (lua_Number)max_value) {
        return max_value;
    }

    size_value = (size_t)value;
    return size_value > 0 ? size_value : default_value;
}

static cJSON *lua_module_capability_json_from_value(lua_State *L, int index);

static bool lua_module_capability_table_is_array(lua_State *L, int index)
{
    lua_Integer expected = 1;
    bool has_entries = false;

    index = lua_absindex(L, index);
    lua_pushnil(L);
    while (lua_next(L, index) != 0) {
        if (!lua_isinteger(L, -2) || lua_tointeger(L, -2) != expected) {
            lua_pop(L, 2);
            return false;
        }
        has_entries = true;
        expected++;
        lua_pop(L, 1);
    }

    return has_entries;
}

static cJSON *lua_module_capability_json_from_table(lua_State *L, int index)
{
    cJSON *json = NULL;

    index = lua_absindex(L, index);
    if (lua_module_capability_table_is_array(L, index)) {
        json = cJSON_CreateArray();
        lua_pushnil(L);
        while (lua_next(L, index) != 0) {
            cJSON *child = lua_module_capability_json_from_value(L, -1);

            lua_pop(L, 1);
            if (!child || !cJSON_AddItemToArray(json, child)) {
                cJSON_Delete(child);
                cJSON_Delete(json);
                return NULL;
            }
        }
        return json;
    }

    json = cJSON_CreateObject();
    lua_pushnil(L);
    while (lua_next(L, index) != 0) {
        const char *key = NULL;
        char key_buf[32];
        cJSON *child = NULL;

        if (lua_type(L, -2) == LUA_TSTRING) {
            key = lua_tostring(L, -2);
        } else if (lua_isinteger(L, -2)) {
            snprintf(key_buf, sizeof(key_buf), "%lld", (long long)lua_tointeger(L, -2));
            key = key_buf;
        } else {
            lua_pop(L, 2);
            cJSON_Delete(json);
            return NULL;
        }

        child = lua_module_capability_json_from_value(L, -1);
        lua_pop(L, 1);
        if (!child || !cJSON_AddItemToObject(json, key, child)) {
            cJSON_Delete(child);
            cJSON_Delete(json);
            return NULL;
        }
    }

    return json;
}

static cJSON *lua_module_capability_json_from_value(lua_State *L, int index)
{
    index = lua_absindex(L, index);

    switch (lua_type(L, index)) {
    case LUA_TNIL:
        return cJSON_CreateNull();
    case LUA_TBOOLEAN:
        return cJSON_CreateBool(lua_toboolean(L, index));
    case LUA_TNUMBER:
        return cJSON_CreateNumber(lua_tonumber(L, index));
    case LUA_TSTRING:
        return cJSON_CreateString(lua_tostring(L, index));
    case LUA_TTABLE:
        return lua_module_capability_json_from_table(L, index);
    default:
        return NULL;
    }
}

static char *lua_module_capability_build_payload_json(lua_State *L, int index)
{
    cJSON *json = NULL;
    char *payload_json = NULL;

    if (lua_isnoneornil(L, index)) {
        payload_json = strdup("{}");
        if (!payload_json) {
            luaL_error(L, "out of memory");
        }
        return payload_json;
    }

    if (lua_type(L, index) == LUA_TSTRING) {
        cJSON *parsed = cJSON_Parse(lua_tostring(L, index));

        if (!parsed) {
            luaL_error(L, "payload string must be valid JSON");
        }
        cJSON_Delete(parsed);

        payload_json = strdup(lua_tostring(L, index));
        if (!payload_json) {
            luaL_error(L, "out of memory");
        }
        return payload_json;
    }

    if (!lua_istable(L, index)) {
        luaL_error(L, "payload must be nil, a table, or a JSON string");
    }

    json = lua_module_capability_json_from_value(L, index);
    if (!json) {
        luaL_error(L, "failed to convert payload to JSON");
    }

    payload_json = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    if (!payload_json) {
        luaL_error(L, "failed to serialize payload as JSON");
    }

    return payload_json;
}

/* The Lua runtime carries the original capability caller through synchronous
 * and asynchronous execution. This bridge reconstructs only a narrow call view
 * from that captured provenance; session/channel authority is never taken from
 * script-visible opts or globals. */
_Static_assert((int)CLAW_CAP_PROVENANCE_CALLER_SYSTEM ==
               (int)CLAW_CAP_CALLER_SYSTEM,
               "caller enum mirror drift");
_Static_assert((int)CLAW_CAP_PROVENANCE_CALLER_AGENT ==
               (int)CLAW_CAP_CALLER_AGENT,
               "caller enum mirror drift");
_Static_assert((int)CLAW_CAP_PROVENANCE_CALLER_CONSOLE ==
               (int)CLAW_CAP_CALLER_CONSOLE,
               "caller enum mirror drift");
_Static_assert((int)CLAW_CAP_PROVENANCE_CALLER_SUB_AGENT ==
               (int)CLAW_CAP_CALLER_SUB_AGENT,
               "caller enum mirror drift");

static const char *lua_module_capability_resolve_id(const char *cap_name)
{
    const claw_cap_descriptor_t *descriptor = claw_cap_find(cap_name);

    return descriptor && descriptor->id ? descriptor->id : cap_name;
}

/* Returns false when provenance is missing/ambiguous. Script fields may supply
 * only a destination chat id and attribution; caller/channel/session always
 * come from the captured provenance. */
static bool lua_module_capability_fill_context(lua_State *L,
                                               int opts_index,
                                               claw_cap_call_context_t *ctx,
                                               char *reason,
                                               size_t reason_size)
{
    const char *script_chat_id = NULL;
    const char *script_source_cap = NULL;
    claw_cap_provenance_call_view_t view = {0};

    memset(ctx, 0, sizeof(*ctx));

    if (!lua_isnoneornil(L, opts_index)) {
        if (!lua_istable(L, opts_index)) {
            luaL_error(L, "opts must be a table");
        }

        /* session_id and channel are intentionally ignored here: they are
         * authorization-bearing fields and must never be script-controlled. */
        script_chat_id = lua_module_capability_get_string_field(L, opts_index,
                                                               "chat_id");
        script_source_cap = lua_module_capability_get_string_field(L, opts_index,
                                                                   "source_cap");
    }

    if (!script_chat_id) {
        script_chat_id = lua_module_capability_get_args_string_field(L, "chat_id");
    }
    if (!script_source_cap) {
        script_source_cap = lua_module_capability_get_args_string_field(L, "source_cap");
    }

    claw_cap_provenance_build_call_view(cap_lua_runtime_provenance(L),
                                        script_chat_id,
                                        script_source_cap,
                                        &view);
    if (!view.valid) {
        snprintf(reason, reason_size,
                 "missing or ambiguous Lua caller provenance");
        return false;
    }

    ctx->caller = (claw_cap_caller_t)view.caller;
    ctx->channel = view.channel;
    ctx->session_id = view.session_id;
    ctx->chat_id = view.chat_id;
    ctx->source_cap = view.source_cap;
    return true;
}

static int lua_module_capability_push_denied(lua_State *L,
                                             const char *cap_name,
                                             claw_cap_bridge_decision_t decision,
                                             const claw_cap_provenance_t *provenance)
{
    char message[192];

    snprintf(message,
             sizeof(message),
             "capability '%s' denied through the Lua bridge: %s (origin=%s)",
             cap_name ? cap_name : "(null)",
             claw_cap_bridge_decision_name(decision),
             claw_cap_provenance_origin_name(provenance ? provenance->origin :
                                             CLAW_CAP_PROVENANCE_NONE));
    ESP_LOGW(TAG, "%s", message);
    lua_pushboolean(L, 0);
    lua_pushnil(L);
    lua_pushstring(L, message);
    return 3;
}

static int lua_module_capability_call(lua_State *L)
{
    const char *cap_name = luaL_checkstring(L, 1);
    const claw_cap_provenance_t *provenance = cap_lua_runtime_provenance(L);
    const char *cap_id = lua_module_capability_resolve_id(cap_name);
    claw_cap_bridge_decision_t decision =
        claw_cap_provenance_bridge_authorize(provenance, cap_id);
    claw_cap_call_context_t ctx = {0};
    char reason[192] = {0};
    char *payload_json = NULL;
    char *output = NULL;
    size_t output_size;
    esp_err_t err;

    if (decision != CLAW_CAP_BRIDGE_ALLOW) {
        return lua_module_capability_push_denied(L, cap_name, decision, provenance);
    }

    /* Parse opts/globals (which can raise -> longjmp) before allocating any
     * heap buffers, otherwise a bad field would leak payload_json. */
    if (!lua_module_capability_fill_context(L, 3, &ctx, reason, sizeof(reason))) {
        lua_pushboolean(L, 0);
        lua_pushnil(L);
        lua_pushstring(L, reason);
        return 3;
    }
    output_size = lua_module_capability_get_size_field(L,
                                                       3,
                                                       "max_output_bytes",
                                                       LUA_MODULE_CAPABILITY_DEFAULT_OUTPUT_SIZE,
                                                       1024,
                                                       LUA_MODULE_CAPABILITY_MAX_OUTPUT_SIZE);

    payload_json = lua_module_capability_build_payload_json(L, 2);

    output = calloc(1, output_size);
    if (!output) {
        free(payload_json);
        return luaL_error(L, "out of memory");
    }

    err = claw_cap_call(cap_id, payload_json, &ctx, output, output_size);
    free(payload_json);

    if (err == ESP_OK) {
        lua_pushboolean(L, 1);
        lua_pushstring(L, output);
        lua_pushnil(L);
        free(output);
        return 3;
    }

    lua_pushboolean(L, 0);
    if (output[0]) {
        lua_pushstring(L, output);
    } else {
        lua_pushnil(L);
    }
    lua_pushstring(L, esp_err_to_name(err));
    free(output);
    return 3;
}

int luaopen_capability(lua_State *L)
{
    lua_newtable(L);

    lua_pushcfunction(L, lua_module_capability_call);
    lua_setfield(L, -2, "call");

    return 1;
}

esp_err_t lua_module_capability_register(void)
{
    return cap_lua_register_module(LUA_MODULE_CAPABILITY_NAME, luaopen_capability);
}
