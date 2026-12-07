/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "lua_module_ble_priv.h"

#include <stdio.h>

#include "esp_timer.h"

static int lua_ble_scan_gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    return lua_ble_handle_gap_disc(event);
}

static uint16_t lua_ble_scan_ms_to_units(lua_State *L, lua_Integer ms, const char *name)
{
    if (ms < 3 || ms > 40959) {
        luaL_error(L, "%s must be in 3..40959 ms", name);
    }
    return (uint16_t)(((uint32_t)ms * 8U) / 5U);
}

static bool lua_ble_scan_get_bool(lua_State *L, int table_index, const char *field, bool default_value)
{
    bool value = default_value;

    lua_getfield(L, table_index, field);
    if (!lua_isnil(L, -1)) {
        luaL_checktype(L, -1, LUA_TBOOLEAN);
        value = lua_toboolean(L, -1);
    }
    lua_pop(L, 1);
    return value;
}

static int lua_ble_scan_cache_slot(const ble_addr_t *addr)
{
    int empty = -1;
    int oldest = 0;

    for (int i = 0; i < LUA_BLE_SCAN_CACHE_MAX; i++) {
        lua_ble_scan_entry_t *entry = &s_ble_rt.scan_cache[i];
        if (entry->used && entry->addr_type == addr->type &&
                memcmp(entry->addr, addr->val, sizeof(entry->addr)) == 0) {
            return i;
        }
        if (!entry->used && empty < 0) {
            empty = i;
        } else if (entry->used && entry->last_seen_us < s_ble_rt.scan_cache[oldest].last_seen_us) {
            oldest = i;
        }
    }
    return empty >= 0 ? empty : oldest;
}

static void lua_ble_scan_cache_report(const struct ble_gap_disc_desc *report)
{
    struct ble_hs_adv_fields fields = {0};
    lua_ble_scan_entry_t *entry;
    int slot;

    if (!report) {
        return;
    }
    if (report->data && report->length_data > 0) {
        (void)ble_hs_adv_parse_fields(&fields, report->data, report->length_data);
    }

    lua_ble_runtime_lock();
    slot = lua_ble_scan_cache_slot(&report->addr);
    entry = &s_ble_rt.scan_cache[slot];
    if (!entry->used || entry->addr_type != report->addr.type ||
            memcmp(entry->addr, report->addr.val, sizeof(entry->addr)) != 0) {
        memset(entry, 0, sizeof(*entry));
        entry->used = true;
        entry->addr_type = report->addr.type;
        memcpy(entry->addr, report->addr.val, sizeof(entry->addr));
    }
    entry->rssi = report->rssi;
    entry->event_type = report->event_type;
    entry->last_seen_us = esp_timer_get_time();
    if (fields.name && fields.name_len > 0) {
        size_t name_len = fields.name_len;
        if (name_len > LUA_BLE_SCAN_NAME_MAX) {
            name_len = LUA_BLE_SCAN_NAME_MAX;
        }
        memcpy(entry->name, fields.name, name_len);
        entry->name[name_len] = '\0';
    }
    lua_ble_runtime_unlock();
}

int lua_ble_handle_gap_disc(struct ble_gap_event *event)
{
    if (!event) {
        return 0;
    }
    if (event->type == BLE_GAP_EVENT_DISC) {
        lua_ble_scan_cache_report(&event->disc);
        return 0;
    }
    if (event->type == BLE_GAP_EVENT_DISC_COMPLETE) {
        lua_ble_event_t *scan_event = lua_ble_event_alloc();
        lua_ble_runtime_lock();
        s_ble_rt.scanning = false;
        lua_ble_runtime_unlock();
        if (scan_event) {
            scan_event->type = LUA_BLE_EVENT_SCAN_COMPLETE;
            scan_event->error_code = event->disc_complete.reason;
            strlcpy(scan_event->reason, "complete", sizeof(scan_event->reason));
            lua_ble_event_enqueue(scan_event);
        } else {
            ESP_LOGW(TAG, "BLE event alloc failed type=%d", LUA_BLE_EVENT_SCAN_COMPLETE);
        }
    }
    return 0;
}

int lua_ble_scan_start(lua_State *L)
{
#if !CONFIG_BT_NIMBLE_ROLE_OBSERVER
    (void)L;
    return lua_ble_push_err_string(L, "ble_scan_unsupported");
#else
    struct ble_gap_disc_params params = {
        .filter_duplicates = 1,
    };
    int32_t duration_ms = BLE_HS_FOREVER;
    int rc;

    if (!s_stack_inited) {
        return lua_ble_push_err_string(L, "ble_invalid_state");
    }
    if (lua_istable(L, 1)) {
        lua_getfield(L, 1, "duration_ms");
        if (!lua_isnil(L, -1)) {
            lua_Integer duration = luaL_checkinteger(L, -1);
            if (duration < 0 || duration > 3600000) {
                return luaL_error(L, "duration_ms must be 0..3600000 (0 scans until stopped)");
            }
            duration_ms = duration == 0 ? BLE_HS_FOREVER : (int32_t)duration;
        }
        lua_pop(L, 1);

        lua_getfield(L, 1, "interval_ms");
        if (!lua_isnil(L, -1)) {
            params.itvl = lua_ble_scan_ms_to_units(L, luaL_checkinteger(L, -1), "interval_ms");
        }
        lua_pop(L, 1);
        lua_getfield(L, 1, "window_ms");
        if (!lua_isnil(L, -1)) {
            params.window = lua_ble_scan_ms_to_units(L, luaL_checkinteger(L, -1), "window_ms");
        }
        lua_pop(L, 1);
        if (params.itvl && params.window && params.window > params.itvl) {
            return luaL_error(L, "window_ms must be <= interval_ms");
        }
        params.passive = !lua_ble_scan_get_bool(L, 1, "active", true);
        params.filter_duplicates = lua_ble_scan_get_bool(L, 1, "filter_duplicates", true);
    } else if (!lua_isnoneornil(L, 1)) {
        return luaL_error(L, "scan_start expects an options table or nil");
    }

    lua_ble_runtime_lock();
    if (s_ble_rt.scanning) {
        lua_ble_runtime_unlock();
        return lua_ble_push_err_string(L, "ble_scan_already_running");
    }
    s_ble_rt.scanning = true;
    lua_ble_runtime_unlock();

    rc = ble_gap_disc(s_own_addr_type, duration_ms, &params, lua_ble_scan_gap_event, NULL);
    if (rc != 0) {
        lua_ble_runtime_lock();
        s_ble_rt.scanning = false;
        lua_ble_runtime_unlock();
        ESP_LOGW(TAG, "ble_gap_disc failed rc=%d", rc);
        return lua_ble_push_err_string(L, rc == BLE_HS_EBUSY ? "ble_resource_busy" : "ble_scan_failed");
    }
    lua_pushboolean(L, 1);
    return 1;
#endif
}

void lua_ble_scan_stop_internal(void)
{
    bool scanning;

    lua_ble_runtime_lock();
    scanning = s_ble_rt.scanning;
    lua_ble_runtime_unlock();
    if (!scanning) {
        return;
    }

    int rc = ble_gap_disc_cancel();
    if (rc == 0 || rc == BLE_HS_EALREADY) {
        lua_ble_runtime_lock();
        s_ble_rt.scanning = false;
        lua_ble_runtime_unlock();
    } else {
        ESP_LOGW(TAG, "ble_gap_disc_cancel failed rc=%d", rc);
    }
}

int lua_ble_scan_stop(lua_State *L)
{
    lua_ble_scan_stop_internal();
    lua_pushboolean(L, 1);
    return 1;
}

int lua_ble_scan_clear(lua_State *L)
{
    (void)L;
    lua_ble_runtime_lock();
    memset(s_ble_rt.scan_cache, 0, sizeof(s_ble_rt.scan_cache));
    lua_ble_runtime_unlock();
    lua_pushboolean(L, 1);
    return 1;
}

static void lua_ble_scan_push_address(lua_State *L, const lua_ble_scan_entry_t *entry)
{
    char address[18];

    snprintf(address, sizeof(address), "%02X:%02X:%02X:%02X:%02X:%02X",
             entry->addr[5], entry->addr[4], entry->addr[3],
             entry->addr[2], entry->addr[1], entry->addr[0]);
    lua_pushstring(L, address);
    lua_setfield(L, -2, "address");
}

int lua_ble_scan_results(lua_State *L)
{
    lua_ble_scan_entry_t snapshot[LUA_BLE_SCAN_CACHE_MAX];
    lua_Integer max_age_ms = 0;
    int count = 0;
    int result_index;
    int64_t now_us = esp_timer_get_time();

    if (lua_istable(L, 1)) {
        lua_getfield(L, 1, "max_age_ms");
        if (!lua_isnil(L, -1)) {
            max_age_ms = luaL_checkinteger(L, -1);
            if (max_age_ms < 0 || max_age_ms > 86400000) {
                return luaL_error(L, "max_age_ms must be 0..86400000");
            }
        }
        lua_pop(L, 1);
    } else if (!lua_isnoneornil(L, 1)) {
        return luaL_error(L, "scan_results expects an options table or nil");
    }

    lua_ble_runtime_lock();
    memcpy(snapshot, s_ble_rt.scan_cache, sizeof(snapshot));
    lua_ble_runtime_unlock();

    lua_newtable(L);
    result_index = lua_absindex(L, -1);
    for (int i = 0; i < LUA_BLE_SCAN_CACHE_MAX; i++) {
        lua_ble_scan_entry_t *entry = &snapshot[i];
        int64_t age_us;
        lua_Integer age_ms;

        if (!entry->used) {
            continue;
        }
        age_us = now_us >= entry->last_seen_us ? now_us - entry->last_seen_us : 0;
        age_ms = (lua_Integer)(age_us / 1000);
        if (max_age_ms > 0 && age_ms > max_age_ms) {
            continue;
        }
        lua_newtable(L);
        lua_ble_scan_push_address(L, entry);
        lua_pushstring(L, lua_ble_addr_type_name(entry->addr_type));
        lua_setfield(L, -2, "address_type");
        lua_pushinteger(L, entry->rssi);
        lua_setfield(L, -2, "rssi");
        lua_pushstring(L, entry->name);
        lua_setfield(L, -2, "name");
        lua_pushinteger(L, age_ms);
        lua_setfield(L, -2, "age_ms");
        lua_pushinteger(L, entry->event_type);
        lua_setfield(L, -2, "event_type");
        lua_rawseti(L, result_index, ++count);
    }
    return 1;
}
