#include "cap_mcp_policy.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define ORIGIN "http://192.168.8.50:18791"
#define POLICY ORIGIN "|mcp|read_status,search\r\nhttps://sensor.local|api/mcp|-\n"

int main(void)
{
    assert(cap_mcp_policy_valid("") && !cap_mcp_policy_allows("", ORIGIN, "mcp", NULL));
    assert(cap_mcp_policy_valid(POLICY));
    assert(cap_mcp_policy_allows(POLICY, ORIGIN, "mcp", NULL));
    assert(cap_mcp_policy_allows(POLICY, ORIGIN, "mcp", "read_status"));
    assert(cap_mcp_policy_allows(POLICY, ORIGIN, "mcp", "search"));
    assert(!cap_mcp_policy_allows(POLICY, ORIGIN, "mcp", "read"));
    assert(!cap_mcp_policy_allows(POLICY, ORIGIN, "mcp", "write_status"));
    assert(!cap_mcp_policy_allows(POLICY, ORIGIN, "mcp", ""));
    assert(!cap_mcp_policy_allows(POLICY, ORIGIN, "other", NULL));
    assert(!cap_mcp_policy_allows(POLICY, ORIGIN ".evil.test", "mcp", NULL));
    assert(cap_mcp_policy_allows(POLICY, "https://sensor.local", "api/mcp", NULL));
    assert(!cap_mcp_policy_allows(POLICY, "https://sensor.local", "api/mcp", "read_status"));
    const char *bad[] = {NULL,"http://|mcp|a", "http://:80|mcp|a", "http://a:0|mcp|a",
        "http://a:65536|mcp|a", "http://a:080|mcp|a", "http://a:|mcp|a", "http://a:+80|mcp|a",
        "http://a..b|mcp|a", "http://-a|mcp|a", "http://a-|mcp|a", "http://a.|mcp|a",
        "http://a@b|mcp|a", "http://a?b|mcp|a", "http://a#b|mcp|a", "http://a/|mcp|a",
        "http://a%2fb|mcp|a", "http://a\\b|mcp|a", "http://a\tb|mcp|a", "ftp://a|mcp|a",
        "http://a|/mcp|a", "http://a|mcp/|a", "http://a|mcp//x|a", "http://a|mcp/../x|a",
        "http://a|mcp|", "http://a|mcp|a,", "http://a|mcp|,a", "http://a|mcp|a,,b",
        "http://a|mcp|*", "http://a|mcp|a|b", "http://a|mcp|a b", "http://a|mcp|-,a",
        POLICY "broken rule", "http://a|mcp|a\rb"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        assert(!cap_mcp_policy_valid(bad[i]));
        assert(!cap_mcp_policy_allows(bad[i], ORIGIN, "mcp", NULL));
    }
    char huge[CAP_MCP_POLICY_LEN + 1];
    memset(huge, 'a', sizeof(huge) - 1); huge[sizeof(huge) - 1] = 0;
    assert(!cap_mcp_policy_valid(huge));
    assert(!cap_mcp_policy_allows(POLICY, NULL, "mcp", NULL));
    assert(!cap_mcp_policy_allows(POLICY, ORIGIN, NULL, NULL));
    assert(cap_mcp_policy_valid("\n\r\nhttp://server.local:65535|mcp|read-v2.test\n"));
    assert(cap_mcp_policy_allows("\n\r\nhttp://server.local:65535|mcp|read-v2.test\n",
                                 "http://server.local:65535", "mcp", "read-v2.test"));
    // Bounded exhaustive prefix exercise under sanitizers.
    for (size_t n = 0; n < strlen(POLICY); ++n) {
        char prefix[sizeof(POLICY)]; memcpy(prefix, POLICY, n); prefix[n] = 0;
        (void)cap_mcp_policy_valid(prefix);
        (void)cap_mcp_policy_allows(prefix, ORIGIN, "mcp", "search");
    }
    puts("PASS: MCP exact allowlist, list-only, invalid inputs, corruption and bounded prefixes");
    return 0;
}
