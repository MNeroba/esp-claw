/* SPDX-License-Identifier: Apache-2.0 */
#include "cap_mcp_policy.h"

#include <string.h>

static bool alpha_num(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9');
}

static bool identifier(const char *s, size_t n, size_t capacity)
{
    if (!n || n >= capacity || !alpha_num(s[0])) return false;
    for (size_t i = 1; i < n; ++i) {
        char c = s[i];
        if (!alpha_num(c) && c != '_' && c != '-' && c != '.') return false;
    }
    return true;
}

static bool endpoint_valid(const char *s, size_t n)
{
    if (!n || n >= CAP_MCP_ENDPOINT_LEN) return false;
    size_t start = 0;
    for (size_t i = 0; i <= n; ++i) {
        if (i == n || s[i] == '/') {
            if (!identifier(s + start, i - start, CAP_MCP_ENDPOINT_LEN)) return false;
            start = i + 1;
        }
    }
    return true;
}

/* The transport accepts an origin separately from its endpoint name. Restrict
 * origins to the unambiguous ASCII host[:port] subset (IPv4 or DNS name).
 * Explicit operator approval, not hostname syntax, establishes trust. */
static bool origin_valid(const char *s, size_t n)
{
    if (n >= CAP_MCP_URL_LEN) return false;
    size_t pos;
    if (n > 7 && memcmp(s, "http://", 7) == 0) pos = 7;
    else if (n > 8 && memcmp(s, "https://", 8) == 0) pos = 8;
    else return false;
    size_t host_start = pos;
    while (pos < n && s[pos] != ':') {
        if (!alpha_num(s[pos]) && s[pos] != '-' && s[pos] != '.') return false;
        ++pos;
    }
    size_t label = host_start;
    for (size_t i = host_start; i <= pos; ++i) {
        if (i == pos || s[i] == '.') {
            if (i == label || i - label > 63 || !alpha_num(s[label]) || !alpha_num(s[i - 1])) return false;
            label = i + 1;
        }
    }
    if (pos == n) return true;
    if (++pos == n || n - pos > 5 || s[pos] == '0') return false;
    unsigned port = 0;
    for (; pos < n; ++pos) {
        if (s[pos] < '0' || s[pos] > '9') return false;
        port = port * 10U + (unsigned)(s[pos] - '0');
    }
    return port > 0 && port <= 65535;
}

static bool same(const char *s, size_t n, const char *value)
{
    return value && strlen(value) == n && memcmp(s, value, n) == 0;
}

/* Validate every rule before returning any authorization. Do not authorize
 * a prefix of a corrupt policy. Parsing uses no heap and never mutates input. */
static bool evaluate(const char *policy, const char *origin, const char *endpoint,
                     const char *tool, bool *allowed)
{
    *allowed = false;
    if (!policy || strnlen(policy, CAP_MCP_POLICY_LEN) >= CAP_MCP_POLICY_LEN) return false;
    const char *line = policy;
    while (*line) {
        const char *end = strchr(line, '\n');
        if (!end) end = line + strlen(line);
        const char *last = end;
        if (last > line && last[-1] == '\r') --last;
        if (last == line) {
            line = *end ? end + 1 : end;
            continue;
        }
        const char *sep = memchr(line, '|', (size_t)(last - line));
        if (!sep || !origin_valid(line, (size_t)(sep - line))) return false;
        const char *sep2 = memchr(sep + 1, '|', (size_t)(last - sep - 1));
        if (!sep2 || !endpoint_valid(sep + 1, (size_t)(sep2 - sep - 1))) return false;
        const bool matches = same(line, (size_t)(sep - line), origin) &&
                             same(sep + 1, (size_t)(sep2 - sep - 1), endpoint);
        const char *start = sep2 + 1;
        if (last - start == 1 && *start == '-') {
            if (matches && !tool) *allowed = true;
        } else {
            while (true) {
                const char *comma = memchr(start, ',', (size_t)(last - start));
                const char *stop = comma ? comma : last;
                size_t len = (size_t)(stop - start);
                if (!identifier(start, len, CAP_MCP_TOOL_LEN)) return false;
                if (matches && (!tool || same(start, len, tool))) *allowed = true;
                if (!comma) break;
                start = comma + 1;
            }
        }
        line = *end ? end + 1 : end;
    }
    return true;
}

bool cap_mcp_policy_valid(const char *policy)
{
    bool allowed;
    return evaluate(policy, NULL, NULL, NULL, &allowed);
}

bool cap_mcp_policy_allows(const char *policy, const char *origin,
                           const char *endpoint, const char *tool)
{
    bool allowed;
    if (!origin || !endpoint || (tool && !*tool)) return false;
    return evaluate(policy, origin, endpoint, tool, &allowed) && allowed;
}
