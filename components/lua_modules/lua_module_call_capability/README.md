# Lua Capability

This module calls capabilities already registered with the agent runtime.

## API

```lua
local capability = require("capability")
local ok, output, err = capability.call(name, payload, opts)
```

- `name`: capability name or ID.
- `payload`: optional table, JSON string, or `nil`.
- `opts`: optional `session_id`, `channel`, `chat_id`, `source_cap`, and
  `max_output_bytes`.
- Success returns `true, output, nil`; failure returns `false, output, error`.

Missing context fields may be inherited from the global `args` table.

## Telegram Example

```lua
local capability = require("capability")

local ok, output, err = capability.call("tg_send_message", {
    message = "hello from Lua",
}, {
    channel = "telegram",
    chat_id = "123456789",
    source_cap = "lua_script",
})

assert(ok, err or output)
```

For other calls, activate the capability's own Skill and follow its input
schema. The fork only includes Telegram and local/Web messaging capabilities.
