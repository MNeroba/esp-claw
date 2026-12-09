/* SPDX-License-Identifier: Apache-2.0 */
#include "app_indicator.h"

#include <stddef.h>
#include <string.h>

static bool take_word(const char **cursor, const char *word)
{
    size_t len = strlen(word);
    if (strncmp(*cursor, word, len) != 0 || (*cursor)[len] != ',') return false;
    *cursor += len + 1;
    return true;
}

static bool take_rgb(const char **cursor, uint32_t *rgb, bool last)
{
    uint32_t value = 0;
    const char *p = *cursor;
    for (unsigned i = 0; i < 6; ++i) {
        char c = *p;
        unsigned digit;
        if (c >= '0' && c <= '9') digit = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') digit = (unsigned)(c - 'a') + 10U;
        else if (c >= 'A' && c <= 'F') digit = (unsigned)(c - 'A') + 10U;
        else return false;
        value = (value << 4) | digit;
        ++p;
    }
    if (*p != (last ? '\0' : ',')) return false;
    *rgb = value;
    *cursor = last ? p : p + 1;
    return true;
}

bool app_indicator_parse(const char *text, app_indicator_config_t *out)
{
    if (!text || !out || strnlen(text, APP_INDICATOR_CONFIG_LEN) == APP_INDICATOR_CONFIG_LEN) return false;
    const char *p = text;
    app_indicator_config_t next = {0};
    if (!take_word(&p, "1")) return false;
    if (take_word(&p, "off")) next.mode = APP_INDICATOR_OFF;
    else if (take_word(&p, "auto")) next.mode = APP_INDICATOR_AUTO;
    else if (take_word(&p, "manual")) next.mode = APP_INDICATOR_MANUAL;
    else return false;
    unsigned brightness = 0;
    unsigned digits = 0;
    while (*p >= '0' && *p <= '9' && digits < 3) {
        brightness = brightness * 10U + (unsigned)(*p++ - '0');
        ++digits;
    }
    if (!digits || brightness > 100 || *p++ != ',') return false;
    next.brightness = (uint8_t)brightness;
    if (!take_rgb(&p, &next.manual_rgb, false)) return false;
    for (unsigned i = 0; i < APP_INDICATOR_PHASE_COUNT; ++i) {
        if (!take_rgb(&p, &next.palette[i], i + 1 == APP_INDICATOR_PHASE_COUNT)) return false;
    }
    *out = next;
    return true;
}

uint32_t app_indicator_target_rgb(const app_indicator_config_t *config, app_indicator_phase_t phase)
{
    if (!config || config->mode == APP_INDICATOR_OFF || config->brightness > 100) return 0;
    uint32_t rgb;
    if (config->mode == APP_INDICATOR_MANUAL) rgb = config->manual_rgb;
    else if (config->mode == APP_INDICATOR_AUTO && (unsigned)phase < APP_INDICATOR_PHASE_COUNT) rgb = config->palette[phase];
    else return 0;
    uint32_t scaled = 0;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        scaled |= (((((rgb >> shift) & 255U) * config->brightness) + 50U) / 100U) << shift;
    }
    return scaled;
}

const char *app_indicator_phase_name(app_indicator_phase_t phase)
{
    static const char *const names[] = {"boot", "offline", "idle", "context", "llm", "tool", "error"};
    return (unsigned)phase < APP_INDICATOR_PHASE_COUNT ? names[phase] : "unknown";
}

const char *app_indicator_result_name(app_indicator_result_t result)
{
    switch (result) {
    case APP_INDICATOR_RESULT_OFF: return "off";
    case APP_INDICATOR_RESULT_OK: return "ok";
    case APP_INDICATOR_RESULT_CONFLICT: return "conflict";
    case APP_INDICATOR_RESULT_ERROR: return "error";
    case APP_INDICATOR_RESULT_CONFIG_ERROR: return "config_error";
    case APP_INDICATOR_RESULT_PENDING: return "pending";
    default: return "unknown";
    }
}
