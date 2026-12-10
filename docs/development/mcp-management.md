# MCP client access management

Status: phase 1 only. Policy enforcement, strict request parsing, result
validation and bounded status/pagination metadata are implemented and
host-tested; the real SDK/TLS/mDNS transport, dedicated connection-test UI and
credential support remain blocked on MCP-04. Do not present MCP phase 2 as
available.

The existing cap_mcp_client performs MCP initialize, tools/list and tools/call
through mcp-c-sdk HTTP client transport. Discovery uses existing LAN mDNS.
This change does not add a transport, server, background task or new HTTP
endpoint. It does not claim compatibility with arbitrary Streamable HTTP,
SSE servers, stdio, OAuth or token-authenticated MCP services.

## Configure

Open Settings → Internet & Search → MCP servers and permissions.
If MCP Client is compiled but disabled, enable the capability group in Developer.
Use one line per approved origin and endpoint; names are exact and case sensitive.

    http://server.local:18791|mcp|read_status,search
    https://another.example|api/mcp|-

These are examples, not configured servers. The final field '-' permits list
operations only. An empty policy denies all remote calls, including previously
unrestricted calls from Lua. Discovery does not grant permission. Save and restart.
The existing mcp_list_tools operation can check initialization and list a server's
tools without invoking one. A tool name must be explicitly permitted before a
call. The dedicated UI connection test and credential support are not implemented.

The entire configuration is limited to 319 ASCII bytes, stored using the
additive NVS key mcp_policy. Allowed origin syntax is http:// or https:// plus
an ASCII hostname/IPv4 address and optional decimal port. Endpoint segments
and tool names must start with an alphanumeric character and may contain
alphanumerics, underscore, hyphen and dot; endpoint segments may be separated
by slash. No URL path, userinfo, query, fragment, wildcard, percent escape or
credential is accepted. A blank line is ignored. Do not enter secrets in this
non-secret field. HTTP must only be used on a trusted LAN. HTTPS is attempted
with the ESP-IDF certificate bundle when compiled; otherwise it is rejected.
TLS and the actual server protocol must still be verified on the target.

## Enforcement

The boot-time policy is checked in the common MCP request parser before
arguments are detached and before opening a transport. An invalid stored
policy fails closed without erasing it or preventing boot. The check applies
to MCP list/call, not just model visibility. It does not sandbox arbitrary
network code in other capabilities or Lua modules. Admin-approved server
identity remains dependent on the configured origin, DNS and TLS.

Reject malformed/trailing JSON, wrong field types, missing required values,
overlong values (no truncation), and non-object tool arguments. Reject
unauthorized origins/endpoints/tools. Bound discovery timeout to 100–5000 ms.
Keep the existing 20-second HTTP timeout. Set disable_auto_redirect and
bypass the shared HTTP connection pool to avoid its ambiguous POST retry
and stale transport settings. This does not independently prove SDK
transport retry/redirect semantics. Treat remote application/protocol errors
as failures instead of reporting successful tool calls. Discovery reports
the origin separately from its endpoint.

Discovery accepts only `timeout_ms` and `include_self`; unknown fields, the wrong
JSON type, trailing bytes and a non-integer or out-of-range timeout are rejected
before mDNS starts. When the discovery output buffer is full, it keeps the last
complete device block and appends an explicit truncated status instead of
terminating a partial endpoint as complete. The result envelope is validated for the requested method
before formatting: a missing or mistyped required `result`, `content` or `tools`
field, or a mistyped optional `nextCursor`, produces an explicit error instead of
a successful empty answer. Formatted output ends with a bounded `[mcp-status: …]` marker whose base
state is `complete`, `partial`, `truncated` or `unsupported`, carrying
`nextCursor` for a usable list page or an explicit cursor omission/problem
marker. UTF-8 text and whole list lines are never split; the status tail is
reserved so a complete cursor is not clipped. Structured-only or non-text tool
results are reported as unsupported/partial rather than silently dropped.

## Checks

    python3 tools/tests/mcp_policy/run_tests.py

The policy and exact request parser were compiled with -Werror, ASan and
UBSan, using system libcjson for the parser. Tests passed for default deny,
exact origins/endpoints/tool names, list-only rules, malformed and corrupted
policies, prefix inputs, immutable configuration, wrong JSON types, trailing
JSON and overlong fields. No live MCP request was sent. The transport SDK,
full firmware/frontend build, browser settings UI, NVS persistence, and
real HTTP/TLS/mDNS integration have not been tested here. Regenerate the
tracked frontend gzip with the normal pnpm build before flashing.
Credential support must be verified against the actual MCP SDK transport;
do not add secrets to URLs or send credentials to arbitrary endpoints.
