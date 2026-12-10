# Lua Capability

This module calls capabilities already registered with the agent runtime.

## API

```lua
local capability = require("capability")
local ok, output, err = capability.call(name, payload, opts)
```

- `name`: capability name or ID.
- `payload`: optional table, JSON string, or `nil`.
- `opts`: optional `chat_id`, `source_cap`, and `max_output_bytes`.
  `session_id` and `channel` are ignored: the caller, session and channel are
  captured by the Lua runtime before the script starts and cannot be overridden
  from Lua.
- Success returns `true, output, nil`; failure returns `false, output, error`.

## Caller authority

The runtime carries the original capability caller into every synchronous and
asynchronous Lua job. A script launched by an ordinary Agent, sub-agent or
external MCP input is **delegated**: it may call only read-only capability IDs
(for example `web_search`, `read_file`, `scheduler_list` or `automation_list`).
Automation creation/confirmation, file mutation, scheduler administration,
memory mutation, messaging/HTTP and other effectful IDs return
`false, nil, "capability ... denied through the Lua bridge: deny_effect ..."`.

Only explicitly trusted system or console launches keep effectful access (CLI
`lua run`, the System UI launcher, a trusted C host using the explicit
`cap_lua_run_script_ex()` API, and nested scripts that inherit such a launch).
Event-router `run_script` dispatches and MCP/external launches are delegated.
Missing or inconsistent provenance denies every call instead of falling back to
`SYSTEM`.

## Telegram Example

```lua
local capability = require("capability")

local ok, output, err = capability.call("tg_send_message", {
    message = "hello from Lua",
}, {
    chat_id = "123456789",
    source_cap = "lua_script",
})

assert(ok, err or output)
```

The chat id must be supplied in the payload or `opts`; it is a destination, not
an authorization boundary. For other calls, activate the capability's own
Skill and follow its input schema. The fork only includes Telegram and local/Web
messaging capabilities.
