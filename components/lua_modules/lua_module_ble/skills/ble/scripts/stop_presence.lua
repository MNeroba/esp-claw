-- Stop the watcher and release the NimBLE host.

local thread = require("thread")
local ble = require("ble")

local stopped, output = thread.stop("ble_presence_watch", 5000)
if not stopped then
    print("BLE presence watcher was not running: " .. tostring(output))
end

assert(ble.scan_stop())
assert(ble.deinit())
print("BLE presence watcher stopped")
