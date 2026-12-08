/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Small formatting and parsing helpers shared by the Telegram command
 * handlers, plus the "last request" memory used by /retry.
 */
#include "cap_im_tg_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ctype.h>

static char s_last_text[CAP_IM_TG_LAST_TEXT_MAX];
static char s_last_tools[CAP_IM_TG_LAST_TOOLS_MAX];
static bool s_last_valid;

bool cap_im_tg_parse_delay(const char **cursor, int64_t *out_ms)
{
    const char *text = cap_im_tg_trim(*cursor);
    char *end = NULL;
    long value;

    if (!isdigit((unsigned char)text[0])) {
        return false;
    }
    value = strtol(text, &end, 10);
    if (!end || value <= 0) {
        return false;
    }
    int64_t multiplier;
    const char *unit = end;

    if (*unit == 's' || *unit == 'S') {
        multiplier = 1000;
        unit++;
    } else if (*unit == 'm' || *unit == 'M') {
        multiplier = 60 * 1000;
        unit++;
    } else if (*unit == 'h' || *unit == 'H') {
        multiplier = 60 * 60 * 1000;
        unit++;
    } else if (*unit == 'd' || *unit == 'D') {
        multiplier = 24 * 60 * 60 * 1000;
        unit++;
    } else {
        return false;
    }
    if (*unit != ' ' && *unit != '\t' && *unit != '\0') {
        return false;
    }
    int64_t ms = (int64_t)value * multiplier;

    if (ms <= 0 || ms > CAP_IM_TG_REMIND_MAX_MS) {
        return false;
    }
    *out_ms = ms;
    *cursor = unit;
    return true;
}


const char *cap_im_tg_trim(const char *text)
{
    if (!text) {
        return "";
    }
    while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n') {
        text++;
    }
    return text;
}

void cap_im_tg_format_bytes(uint64_t bytes, char *buf, size_t size)
{
    static const char *units[] = { "B", "KiB", "MiB", "GiB" };
    double value = (double)bytes;
    size_t unit = 0;

    if (!buf || size == 0) {
        return;
    }
    while (value >= 1024.0 && unit + 1 < sizeof(units) / sizeof(units[0])) {
        value /= 1024.0;
        unit++;
    }
    if (unit == 0) {
        snprintf(buf, size, "%" PRIu64 " %s", bytes, units[unit]);
    } else {
        snprintf(buf, size, "%.1f %s", value, units[unit]);
    }
}

void cap_im_tg_format_duration(int64_t total_seconds, char *buf, size_t size)
{
    int64_t days;
    int64_t hours;
    int64_t minutes;
    int64_t seconds;

    if (!buf || size == 0) {
        return;
    }
    if (total_seconds < 0) {
        total_seconds = 0;
    }
    days = total_seconds / 86400;
    hours = (total_seconds % 86400) / 3600;
    minutes = (total_seconds % 3600) / 60;
    seconds = total_seconds % 60;

    if (days > 0) {
        snprintf(buf, size, "%lldd %lldh", (long long)days, (long long)hours);
    } else if (hours > 0) {
        snprintf(buf, size, "%lldh %lldm", (long long)hours, (long long)minutes);
    } else if (minutes > 0) {
        snprintf(buf, size, "%lldm %llds",
                 (long long)minutes, (long long)seconds);
    } else {
        snprintf(buf, size, "%llds", (long long)seconds);
    }
}

void cap_im_tg_format_clock(int64_t unix_seconds, char *buf, size_t size)
{
    time_t stamp = (time_t)unix_seconds;
    struct tm local = {0};

    if (!buf || size == 0) {
        return;
    }
    if (unix_seconds <= 0 || !localtime_r(&stamp, &local)) {
        snprintf(buf, size, "-");
        return;
    }
    if (strftime(buf, size, "%Y-%m-%d %H:%M", &local) == 0) {
        snprintf(buf, size, "-");
    }
}

bool cap_im_tg_parse_u32(const char *text, uint32_t min, uint32_t max, uint32_t *out)
{
    char *end = NULL;
    unsigned long value;

    if (!text || !out) {
        return false;
    }
    text = cap_im_tg_trim(text);
    if (!*text) {
        return false;
    }
    value = strtoul(text, &end, 10);
    if (!end || *cap_im_tg_trim(end) != '\0' || value < min || value > max) {
        return false;
    }
    *out = (uint32_t)value;
    return true;
}

void cap_im_tg_note_last_request(const char *text, const char *tool_calls_csv)
{
    if (!text || !text[0]) {
        return;
    }
    strlcpy(s_last_text, text, sizeof(s_last_text));
    strlcpy(s_last_tools, tool_calls_csv ? tool_calls_csv : "", sizeof(s_last_tools));
    s_last_valid = true;
}

void cap_im_tg_note_last_tools(const char *tool_calls_csv)
{
    if (!s_last_valid) {
        return;
    }
    strlcpy(s_last_tools, tool_calls_csv ? tool_calls_csv : "", sizeof(s_last_tools));
}

bool cap_im_tg_take_last_request(char *text,
                                 size_t text_size,
                                 char *tools,
                                 size_t tools_size)
{
    if (!s_last_valid || !text || text_size == 0) {
        return false;
    }
    strlcpy(text, s_last_text, text_size);
    if (tools && tools_size > 0) {
        strlcpy(tools, s_last_tools, tools_size);
    }
    return true;
}
