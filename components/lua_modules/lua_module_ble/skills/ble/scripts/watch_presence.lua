-- Scan for one nearby BLE device and publish appearance/disappearance triggers.
-- Start this as an async thread job; see start_presence.lua.

local ble = require("ble")
local event_publisher = require("event_publisher")

local options = args or {}
local scan_ms = tonumber(options.scan_ms) or 3000
local missing_after_ms = tonumber(options.missing_after_ms) or 15000
local wanted_name = options.name and string.lower(options.name) or nil
local wanted_name_contains = options.name_contains and string.lower(options.name_contains) or nil
local wanted_address = options.address and string.upper(options.address) or nil

if not wanted_name and not wanted_name_contains and not wanted_address then
    error("set one of args.name, args.name_contains, or args.address")
end
if scan_ms < 1000 or scan_ms > 30000 then
    error("args.scan_ms must be 1000..30000")
end
if missing_after_ms < scan_ms * 2 or missing_after_ms > 600000 then
    error("args.missing_after_ms must be at least twice scan_ms and at most 600000")
end

assert(ble.init())
assert(ble.on_event(function(_) end))
ble.scan_clear()

local state = "unknown"
local last_match = nil

local function matches(device)
    local name = string.lower(device.name or "")
    if wanted_address and string.upper(device.address or "") == wanted_address then
        return true
    end
    if wanted_name and name == wanted_name then
        return true
    end
    return wanted_name_contains and string.find(name, wanted_name_contains, 1, true) ~= nil
end

local function publish(event_key, device)
    assert(event_publisher.publish_trigger({
        source_cap = "ble_presence",
        event_type = "trigger",
        event_key = event_key,
        payload = {
            address = device and device.address or "",
            address_type = device and device.address_type or "",
            name = device and device.name or "",
            rssi = device and device.rssi or 0,
        },
    }))
end

while true do
    assert(ble.scan_start({
        duration_ms = scan_ms,
        active = true,
        filter_duplicates = true,
    }))

    -- The scan is finite so that a stopped worker cannot leave an endless
    -- observer procedure behind. Stop it explicitly before deinitializing BLE.
    while ble.stats().scanning do
        ble.process_events(500)
    end

    local match = nil
    for _, device in ipairs(ble.scan_results({ max_age_ms = missing_after_ms })) do
        if matches(device) and (not match or device.age_ms < match.age_ms) then
            match = device
        end
    end

    if match then
        last_match = match
        if match.age_ms <= scan_ms + 1000 and state ~= "present" then
            state = "present"
            publish("device_appeared", match)
        elseif match.age_ms >= missing_after_ms and state == "present" then
            state = "absent"
            publish("device_disappeared", match)
        end
    elseif state == "present" then
        state = "absent"
        publish("device_disappeared", last_match)
    end
end
