-- Start the BLE presence watcher as a managed asynchronous Lua job.

local storage = require("storage")
local thread = require("thread")

local options = args or {}
local script_path = storage.join_path(
    storage.get_root_dir(),
    "skills",
    "ble",
    "scripts",
    "watch_presence.lua"
)

local started, output = thread.start(script_path, options, {
    timeout_ms = 0,
    name = "ble_presence_watch",
    exclusive = "ble_presence_watch",
    replace = true,
})
if not started then
    error("could not start BLE presence watcher: " .. tostring(output))
end
print("BLE presence watcher started")
