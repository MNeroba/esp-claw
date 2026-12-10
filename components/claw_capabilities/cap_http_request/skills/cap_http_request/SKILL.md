---
{
  "name": "cap_http_request",
  "description": "Call allowlisted HTTP or HTTPS endpoints directly and return response status plus body text, or stream the response body to a file.",
  "metadata": {
    "cap_groups": [
     "cap_http_request"
    ]
  }
}
---

# HTTP Request

Use this skill when the task needs a direct HTTP or HTTPS request to a known endpoint instead of search-engine results.

## When to use
- The user needs raw API or file content from a specific URL.
- A workflow already knows the target endpoint and only needs a guarded fetch.
- The request should stay inside the device allowlist policy.

## Available capability
- `http_request`: send standard HTTP requests to allowlisted domains or IPs and return status plus body text, or save the response body directly to a file.

## Calling rules
- Only call `http_request` when the target host is expected to be in the configured allowlist.
- Input must be a JSON object:

```json
{
  "url": "https://api.example.com/v1/data",
  "method": "GET",
  "headers": {
    "Authorization": "Bearer <token>"
  },
  "body": "",
  "timeout_ms": 15000,
  "max_body_bytes": 16384,
  "save_path": "<DATA_ROOT>/download.bin",
  "max_file_bytes": 1048576
}
```

- `url` is required and must start with `http://` or `https://`.
- `method` defaults to `GET`.
- `body` is only valid for methods that accept a request body.
- `save_path` is optional. Resolve `<DATA_ROOT>` in these examples to the actual authorized writable DATA root and use an existing parent directory. The response is staged and published only after the complete body and file checks succeed. GET requires final HTTP 200; other body-bearing methods accept complete 2xx except 206. HEAD does not accept `save_path`.
- `max_body_bytes` applies only when returning the response body as text.
- `max_file_bytes` is optional and applies only when `save_path` is present; exceeding the limit fails without publishing a partial file.
- On a failed file save, do not delete the destination or automatically retry an uncertain publication. Inspect retained transaction files and verify the destination first.
- Redirects are allowed only when the redirect target also matches the allowlist.

## Output shape
- The capability returns plain text, not JSON.
- Success format:
  - `HTTP <status>`
  - followed by the response body text
- File-save success format:
  - `HTTP <status>`
  - `Saved response body to <path> (<bytes> bytes)`
- Common error strings include:
  - `Error: HTTP allowlist is empty; configure search_http_allowlist first`
  - `Error: host '...' is not in allowlist`
  - `Error: method must be GET/POST/PUT/PATCH/DELETE/HEAD`
  - `Error: save_path must be a non-empty string`
  - `Error: cannot stage save_path; check destination and recovery files`
  - `Error: failed to finalize save_path; check destination and recovery files before retrying`
  - `Error: http request failed (...)`

## Examples

```json
{
  "url": "https://skills-lab.esp-claw.com/raw/tags.json"
}
```

```json
{
  "url": "https://api.example.com/v1/items",
  "method": "POST",
  "headers": {
    "Content-Type": "application/json"
  },
  "body": "{\"name\":\"demo\"}"
}
```

```json
{
  "url": "https://example.com/file.bin",
  "save_path": "<DATA_ROOT>/file.bin",
  "max_file_bytes": 10485760
}
```
