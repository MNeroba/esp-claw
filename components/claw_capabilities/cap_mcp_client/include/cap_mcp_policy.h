/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#define CAP_MCP_POLICY_LEN 320
#define CAP_MCP_URL_LEN 256
#define CAP_MCP_ENDPOINT_LEN 64
#define CAP_MCP_TOOL_LEN 128

/* One origin|endpoint|tool1,tool2 rule per line; a '-' tool field permits
 * tools/list only. Empty policy denies all remote calls. No wildcard, URL
 * userinfo, path, query, fragment or credentials are allowed. */
bool cap_mcp_policy_valid(const char *policy);
bool cap_mcp_policy_allows(const char *policy, const char *origin,
                           const char *endpoint, const char *tool);
