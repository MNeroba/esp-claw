/* SPDX-License-Identifier: Apache-2.0 */
#include "claw_context_budget.h"

#include <stddef.h>

#define MAX_TREE_DEPTH 32U
#define BASE_TOKENS 32U

bool claw_context_budget_parse(const char *text, uint32_t *target)
{
    if (!text || !*text || !target) return false;
    if (text[0] == '0') {
        if (text[1]) return false;
        *target = 0;
        return true;
    }
    uint32_t value = 0;
    for (const char *p = text; *p; ++p) {
        if (*p < '0' || *p > '9') return false;
        unsigned digit = (unsigned)(*p - '0');
        if (value > (CLAW_CONTEXT_TARGET_MAX - digit) / 10U) return false;
        value = value * 10U + digit;
    }
    if (value < CLAW_CONTEXT_TARGET_MIN) return false;
    *target = value;
    return true;
}

/* Accumulate estimated quarter-token units, bounded by the chosen target.
 * Non-ASCII UTF-8 bytes carry double weight; escaping is conservatively
 * counted for control characters, quote and backslash. This is intentionally
 * a heuristic, not a proof of the remote model's context length. */
static bool charge(uint32_t *remaining, uint32_t cost)
{
    if (cost > *remaining) return false;
    *remaining -= cost;
    return true;
}

static bool charge_text(uint32_t *remaining, const char *text)
{
    if (!text) return true;
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        uint32_t cost = *p < 0x20U ? 6U :
                        (*p >= 0x80U || *p == '"' || *p == '\\') ? 2U : 1U;
        if (!charge(remaining, cost)) return false;
    }
    return true;
}

static bool charge_tree(uint32_t *remaining, const cJSON *node, unsigned depth)
{
    if (!node || depth > MAX_TREE_DEPTH || !charge(remaining, 8U) ||
            !charge_text(remaining, node->string)) return false;
    if (cJSON_IsString(node) || cJSON_IsRaw(node)) {
        return node->valuestring && charge_text(remaining, node->valuestring);
    }
    if (cJSON_IsArray(node) || cJSON_IsObject(node)) {
        const cJSON *child;
        cJSON_ArrayForEach(child, node) {
            if (!charge_tree(remaining, child, depth + 1U)) return false;
        }
        return true;
    }
    if (cJSON_IsNumber(node)) return charge(remaining, 24U);
    return cJSON_IsBool(node) || cJSON_IsNull(node);
}

bool claw_context_budget_fit(uint32_t target, uint32_t configured_output,
                             uint32_t requested_output, const char *system_prompt,
                             const cJSON *messages, const char *tools_json,
                             const cJSON *image_input, uint32_t *out_input,
                             uint32_t *out_output)
{
    if (!out_input || !out_output) return false;
    *out_input = 0;
    *out_output = 0;
    if (target == 0) {
        *out_output = requested_output;
        return true;
    }
    if (target < CLAW_CONTEXT_TARGET_MIN || target > CLAW_CONTEXT_TARGET_MAX ||
            !system_prompt || !cJSON_IsArray(messages)) return false;
    const uint32_t total_units = target * 4U;
    uint32_t remaining = total_units;
    if (!charge(&remaining, BASE_TOKENS * 4U) || !charge_text(&remaining, system_prompt) ||
            !charge_text(&remaining, tools_json) || !charge_tree(&remaining, messages, 0)) {
        *out_input = target; /* at least the budget; do not report a fake exact count */
        return false;
    }
    if (image_input) {
        const cJSON *paths = cJSON_GetObjectItemCaseSensitive(image_input, "paths");
        int count = cJSON_GetArraySize(paths);
        if (!cJSON_IsArray(paths) || count < 1 || count > 4) return false;
        const cJSON *path;
        cJSON_ArrayForEach(path, paths) {
            if (!cJSON_IsString(path) || !path->valuestring || !path->valuestring[0]) return false;
            if (!charge(&remaining, CLAW_CONTEXT_IMAGE_RESERVE * 4U)) {
                *out_input = target;
                return false;
            }
        }
    }
    *out_input = (total_units - remaining + 3U) / 4U;
    uint32_t output = configured_output ? configured_output : CLAW_CONTEXT_DEFAULT_OUTPUT;
    if (requested_output && requested_output < output) output = requested_output;
    const uint32_t minimum = output < CLAW_CONTEXT_MIN_OUTPUT ? output : CLAW_CONTEXT_MIN_OUTPUT;
    const uint32_t available = remaining / 4U;
    if (available < minimum) return false;
    *out_output = available < output ? available : output;
    return true;
}
