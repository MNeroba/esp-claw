/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Single field catalogue and validation contract for the NVS-backed
 * application settings (SEC-02).
 *
 * Every field is described once: API/member name, HTTP group, NVS key,
 * default, storage offset/size and a bounded value rule. Defaults, load,
 * save, the HTTP config API and the runtime save paths all derive from this
 * table. Adding a setting without adding a rule is a table change, not a
 * handler change.
 *
 * Values are stored as NUL-terminated strings. Validation rejects values that
 * do not fit the fixed buffer before any copy, so a UTF-8 character can never
 * be truncated at a buffer boundary. Error messages are static and never
 * include the submitted value (secrets stay out of responses and logs).
 */
#include "app_config.h"

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "app_capabilities.h"
#include "app_indicator.h"

/* Live registry probes installed by the composition root. While no probe is
 * installed the registry check is not wired: existence checks are skipped and
 * only the syntax contract applies. */
static app_config_llm_registry_probes_t s_llm_registry_probes;

/* ── Field model ────────────────────────────────────────────────────── */

typedef enum {
    APP_CONFIG_KIND_UTF8 = 0,      /* strict UTF-8, no control characters */
    APP_CONFIG_KIND_ASCII,         /* printable ASCII text (secrets) */
    APP_CONFIG_KIND_TOKEN,         /* visible ASCII, no whitespace */
    APP_CONFIG_KIND_IDENTIFIER,    /* [A-Za-z0-9_][A-Za-z0-9_.-]* */
    APP_CONFIG_KIND_ENUM,          /* exact match in allowed_values */
    APP_CONFIG_KIND_BOOLEAN,       /* true/false/1/0 */
    APP_CONFIG_KIND_DECIMAL,       /* bounded unsigned decimal */
    APP_CONFIG_KIND_CONTEXT_TARGET,/* 0 or CLAW_CONTEXT_TARGET_MIN..MAX */
    APP_CONFIG_KIND_URL,           /* absolute http(s) URL */
    APP_CONFIG_KIND_TIMEZONE,      /* bounded POSIX TZ or IANA name */
    APP_CONFIG_KIND_CSV_IDENTIFIER,/* comma-separated identifiers */
    APP_CONFIG_KIND_ALLOWLIST,     /* comma-separated host allowlist */
    APP_CONFIG_KIND_MCP_POLICY,    /* cap_mcp_policy_valid contract */
    APP_CONFIG_KIND_INDICATOR,     /* app_indicator_parse contract */
    APP_CONFIG_KIND_WIFI_SSID,     /* UTF-8, 802.11 byte limit */
    APP_CONFIG_KIND_WIFI_PASSWORD, /* UTF-8, WPA passphrase bytes */
    APP_CONFIG_KIND_TG_ADMIN_ID,   /* positive decimal Telegram user id */
    APP_CONFIG_KIND_TG_BOT_TOKEN,  /* "<bot id>:<token>" */
} app_config_kind_t;

#define APP_CONFIG_FLAG_ALLOW_EMPTY              (1U << 0)
#define APP_CONFIG_FLAG_LLM_BACKEND_REGISTRY     (1U << 1)
#define APP_CONFIG_FLAG_LLM_ENDPOINT_REGISTRY    (1U << 2)

typedef struct {
    app_config_kind_t kind;
    size_t min_len;
    size_t max_len;
    unsigned long min_value;
    unsigned long max_value;
    unsigned flags;
    const char *const *allowed_values;
} app_config_rule_t;

struct app_config_field {
    const char *name;      /* API/member name used by the WebUI and tests */
    const char *group;     /* HTTP config group */
    const char *nvs_key;   /* persisted key (never rename) */
    const char *default_value;
    size_t offset;
    size_t size;
    size_t available_offset; /* SIZE_MAX for required settings */
    app_config_rule_t rule;
};

#define CFG_OFFSET(member) offsetof(app_config_t, member)
#define CFG_SIZE(member)   sizeof(((app_config_t *)0)->member)

#define CFG_FIELD(member, group_name, nvs_key, default_literal, ...) \
    { #member, group_name, nvs_key, default_literal, \
      CFG_OFFSET(member), CFG_SIZE(member), SIZE_MAX, __VA_ARGS__ }

#define CFG_OPTIONAL_FIELD(member, group_name, nvs_key, default_literal, available_member, ...) \
    { #member, group_name, nvs_key, default_literal, \
      CFG_OFFSET(member), CFG_SIZE(member), CFG_OFFSET(available_member), __VA_ARGS__ }

#define CFG_TEXT(kind_, flags_, min_len_, max_len_) \
    { .kind = (kind_), .flags = (flags_), .min_len = (min_len_), .max_len = (max_len_) }

#define CFG_RANGE(kind_, min_value_, max_value_) \
    { .kind = (kind_), .min_value = (min_value_), .max_value = (max_value_) }

#define CFG_ENUM(flags_, values_) \
    { .kind = APP_CONFIG_KIND_ENUM, .flags = (flags_), .allowed_values = (values_) }

#define CFG_ALLOW_EMPTY APP_CONFIG_FLAG_ALLOW_EMPTY

static const char *const s_ap_behavior_values[] = {
    "", "keep", "close_on_sta", NULL,
};
static const char *const s_auth_type_values[] = {
    "", "bearer", "api-key", "none", NULL,
};
static const char *const s_reasoning_effort_values[] = {
    "", "none", "minimal", "low", "medium", "high", "xhigh", "max", NULL,
};
static const char *const s_tg_language_values[] = {
    /* Empty is a legacy spelling of auto and keeps old settings saveable. */
    "", "auto", "en", "ru", NULL,
};
static const char *const s_image_quality_values[] = {
    "fast", "balanced", "high", NULL,
};
static const char *const s_session_retention_values[] = {
    "0", "7", "14", "30", "90", NULL,
};
static const char *const s_memory_mode_values[] = {
    "off", "manual", "smart", NULL,
};
static const char *const s_search_provider_values[] = {
    "tavily", "brave", NULL,
};

/*
 * Persisted key strings are part of the on-device contract. Keep the exact
 * historical NVS names even when the API/member name differs.
 */
static const struct app_config_field s_fields[] = {
    /* wifi: byte limits mirror wifi_manager_validate_config() and 802.11. */
    CFG_FIELD(wifi_ssid, "wifi", "wifi_ssid", CONFIG_APP_WIFI_SSID,
              CFG_TEXT(APP_CONFIG_KIND_WIFI_SSID, CFG_ALLOW_EMPTY, 0, 31)),
    CFG_FIELD(wifi_password, "wifi", "wifi_password", CONFIG_APP_WIFI_PASSWORD,
              CFG_TEXT(APP_CONFIG_KIND_WIFI_PASSWORD, CFG_ALLOW_EMPTY, 0, 63)),
    CFG_FIELD(ap_ssid, "wifi", "ap_ssid", "",
              CFG_TEXT(APP_CONFIG_KIND_WIFI_SSID, CFG_ALLOW_EMPTY, 0, 32)),
    CFG_FIELD(ap_password, "wifi", "ap_password", "",
              CFG_TEXT(APP_CONFIG_KIND_WIFI_PASSWORD, CFG_ALLOW_EMPTY, 0, 63)),
    CFG_FIELD(ap_behavior, "wifi", "ap_behavior", "keep",
              CFG_ENUM(CFG_ALLOW_EMPTY, s_ap_behavior_values)),

    /* llm */
    CFG_FIELD(llm_api_key, "llm", "llm_api_key", "",
              CFG_TEXT(APP_CONFIG_KIND_ASCII, CFG_ALLOW_EMPTY, 0, 0)),
    CFG_FIELD(llm_backend_type, "llm", "llm_backend", "",
              CFG_TEXT(APP_CONFIG_KIND_IDENTIFIER,
                       CFG_ALLOW_EMPTY | APP_CONFIG_FLAG_LLM_BACKEND_REGISTRY, 0, 0)),
    CFG_FIELD(llm_endpoint_provider, "llm", "llm_endpoint", "static",
              CFG_TEXT(APP_CONFIG_KIND_IDENTIFIER,
                       CFG_ALLOW_EMPTY | APP_CONFIG_FLAG_LLM_ENDPOINT_REGISTRY, 0, 0)),
    CFG_FIELD(llm_model, "llm", "llm_model", "",
              CFG_TEXT(APP_CONFIG_KIND_UTF8, CFG_ALLOW_EMPTY, 0, 0)),
    CFG_FIELD(llm_base_url, "llm", "llm_base_url", "",
              CFG_TEXT(APP_CONFIG_KIND_URL, CFG_ALLOW_EMPTY, 0, 0)),
    CFG_FIELD(llm_auth_type, "llm", "llm_auth_type", "",
              CFG_ENUM(CFG_ALLOW_EMPTY, s_auth_type_values)),
    CFG_FIELD(llm_timeout_ms, "llm", "llm_timeout_ms", "120000",
              CFG_RANGE(APP_CONFIG_KIND_DECIMAL, 1, 3600000)),
    CFG_FIELD(llm_max_tokens, "llm", "llm_max_tokens", "8192",
              CFG_RANGE(APP_CONFIG_KIND_DECIMAL, 1, 1048576)),
    CFG_FIELD(llm_default_image_max_bytes, "llm", "llm_img_max_b", "524288",
              CFG_RANGE(APP_CONFIG_KIND_DECIMAL, 1, 524288)),
    CFG_FIELD(llm_max_tokens_field, "llm", "llm_max_toks_f", "",
              CFG_TEXT(APP_CONFIG_KIND_IDENTIFIER, CFG_ALLOW_EMPTY, 0, 0)),
    CFG_FIELD(llm_reasoning_effort, "llm", "llm_reason_eff", "medium",
              CFG_ENUM(CFG_ALLOW_EMPTY, s_reasoning_effort_values)),
    CFG_FIELD(llm_supports_tools, "llm", "llm_sup_tools", "false",
              CFG_TEXT(APP_CONFIG_KIND_BOOLEAN, 0, 0, 5)),
    CFG_FIELD(llm_supports_vision, "llm", "llm_sup_vis", "false",
              CFG_TEXT(APP_CONFIG_KIND_BOOLEAN, 0, 0, 5)),
    CFG_FIELD(llm_image_remote_url_only, "llm", "llm_img_url_o", "false",
              CFG_TEXT(APP_CONFIG_KIND_BOOLEAN, 0, 0, 5)),
    CFG_FIELD(image_quality, "llm", "img_quality", "balanced",
              CFG_ENUM(0, s_image_quality_values)),
    CFG_FIELD(image_auto_optimize, "llm", "img_auto_opt", "true",
              CFG_TEXT(APP_CONFIG_KIND_BOOLEAN, 0, 0, 5)),

    /* im */
    CFG_FIELD(tg_bot_token, "im", "tg_bot_token", "",
              CFG_TEXT(APP_CONFIG_KIND_TG_BOT_TOKEN, CFG_ALLOW_EMPTY, 0, 255)),
    CFG_FIELD(tg_admin_user_id, "im", "tg_admin_id", "",
              CFG_TEXT(APP_CONFIG_KIND_TG_ADMIN_ID, CFG_ALLOW_EMPTY, 0, 20)),
    CFG_FIELD(tg_send_reasoning, "im", "tg_send_reason", "false",
              CFG_TEXT(APP_CONFIG_KIND_BOOLEAN, 0, 0, 5)),
    CFG_FIELD(tg_language, "im", "tg_language", "auto",
              CFG_ENUM(CFG_ALLOW_EMPTY, s_tg_language_values)),
    CFG_FIELD(tg_live_progress, "im", "tg_live_prog", "true",
              CFG_TEXT(APP_CONFIG_KIND_BOOLEAN, 0, 0, 5)),
    CFG_FIELD(tg_notifications, "im", "tg_notify", "true",
              CFG_TEXT(APP_CONFIG_KIND_BOOLEAN, 0, 0, 5)),
    CFG_FIELD(tg_quick_actions, "im", "tg_quick_act", "false",
              CFG_TEXT(APP_CONFIG_KIND_BOOLEAN, 0, 0, 5)),
    CFG_FIELD(tg_auto_register, "im", "tg_auto_reg", "true",
              CFG_TEXT(APP_CONFIG_KIND_BOOLEAN, 0, 0, 5)),
    CFG_FIELD(session_retention_days, "im", "sess_ret", "0",
              CFG_ENUM(0, s_session_retention_values)),

    /* memory */
    CFG_FIELD(memory_mode, "memory", "mem_mode", "smart",
              CFG_ENUM(0, s_memory_mode_values)),
    CFG_FIELD(auto_compaction, "memory", "auto_comp", "true",
              CFG_TEXT(APP_CONFIG_KIND_BOOLEAN, 0, 0, 5)),
    CFG_FIELD(context_target_tokens, "memory", "ctx_target", "16384",
              CFG_RANGE(APP_CONFIG_KIND_CONTEXT_TARGET, 4096, 131072)),
    CFG_FIELD(recent_messages, "memory", "recent_msg", "12",
              CFG_RANGE(APP_CONFIG_KIND_DECIMAL, 1, 50)),
    CFG_FIELD(summary_budget, "memory", "sum_budget", "1024",
              CFG_RANGE(APP_CONFIG_KIND_DECIMAL, 128, 1024)),

    /* search */
    CFG_FIELD(search_brave_key, "search", "brave_key", "",
              CFG_TEXT(APP_CONFIG_KIND_ASCII, CFG_ALLOW_EMPTY, 0, 0)),
    CFG_FIELD(search_provider, "search", "search_provider", "tavily",
              CFG_ENUM(0, s_search_provider_values)),
    CFG_FIELD(search_tavily_key, "search", "tavily_key", "",
              CFG_TEXT(APP_CONFIG_KIND_ASCII, CFG_ALLOW_EMPTY, 0, 0)),
    CFG_FIELD(search_http_allowlist, "search", "http_allow_ls", CONFIG_APP_SEARCH_HTTP_ALLOWLIST,
              CFG_TEXT(APP_CONFIG_KIND_ALLOWLIST, CFG_ALLOW_EMPTY, 0, 0)),

    /* mcp */
    CFG_FIELD(mcp_policy, "mcp", "mcp_policy", "",
              CFG_TEXT(APP_CONFIG_KIND_MCP_POLICY, CFG_ALLOW_EMPTY, 0, 0)),

    /* capabilities / skills */
    CFG_FIELD(enabled_cap_groups, "capabilities", "en_cap_groups", "",
              CFG_TEXT(APP_CONFIG_KIND_CSV_IDENTIFIER, CFG_ALLOW_EMPTY, 0, 0)),
    CFG_FIELD(llm_visible_cap_groups, "capabilities", "vis_cap_groups", "",
              CFG_TEXT(APP_CONFIG_KIND_CSV_IDENTIFIER, CFG_ALLOW_EMPTY, 0, 0)),
    CFG_FIELD(enabled_lua_modules, "skills", "en_lua_mods", "",
              CFG_TEXT(APP_CONFIG_KIND_CSV_IDENTIFIER, CFG_ALLOW_EMPTY, 0, 0)),

    /* time */
    CFG_FIELD(time_timezone, "time", "time_timezone", "EET-2EEST,M3.5.0/3,M10.5.0/4",
              CFG_TEXT(APP_CONFIG_KIND_TIMEZONE, 0, 1, 31)),

    /* optional indicator */
    /* An empty optional indicator means the documented Off fallback; the
     * controller already treats unreadable/invalid text the same way. */
    CFG_OPTIONAL_FIELD(led_indicator, "indicator", "led_indicator", APP_INDICATOR_DEFAULT,
                       led_indicator_available,
                       CFG_TEXT(APP_CONFIG_KIND_INDICATOR, CFG_ALLOW_EMPTY, 0, 0)),
};

static const size_t s_field_count = sizeof(s_fields) / sizeof(s_fields[0]);

/* ── Small ASCII helpers (locale independent) ───────────────────────── */

static bool ascii_alpha(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool ascii_digit(char c)
{
    return c >= '0' && c <= '9';
}

static bool ascii_alnum(char c)
{
    return ascii_alpha(c) || ascii_digit(c);
}

static bool ascii_hex(char c)
{
    return ascii_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static bool ascii_printable(char c)
{
    return c >= 0x20 && c <= 0x7e;
}

static bool ascii_visible(char c)
{
    return c >= 0x21 && c <= 0x7e;
}

/*
 * Strict UTF-8 (RFC 3629): rejects truncated sequences, overlong encodings,
 * UTF-16 surrogates and code points above U+10FFFF. Control bytes are not
 * valid in configuration text and are rejected as well.
 */
static bool utf8_text_is_valid(const char *text, size_t length)
{
    const unsigned char *s = (const unsigned char *)text;
    size_t remaining = length;

    while (remaining > 0) {
        unsigned char c = *s++;
        remaining--;
        if (c < 0x20 || c == 0x7f) {
            return false;
        }
        if (c < 0x80) {
            continue;
        }

        size_t follow;
        uint32_t cp;
        if ((c & 0xe0) == 0xc0) {
            follow = 1;
            cp = c & 0x1f;
            if (cp < 2) {
                return false; /* overlong */
            }
        } else if ((c & 0xf0) == 0xe0) {
            follow = 2;
            cp = c & 0x0f;
        } else if ((c & 0xf8) == 0xf0) {
            follow = 3;
            cp = c & 0x07;
        } else {
            return false; /* continuation byte or invalid lead */
        }
        if (remaining < follow) {
            return false; /* truncated at a character boundary */
        }
        for (size_t i = 0; i < follow; i++) {
            unsigned char next = *s++;
            remaining--;
            if ((next & 0xc0) != 0x80) {
                return false;
            }
            cp = (cp << 6) | (next & 0x3f);
        }
        if ((follow == 2 && cp < 0x800) ||
                (follow == 3 && cp < 0x10000) ||
                (cp >= 0xd800 && cp <= 0xdfff) ||
                cp > 0x10ffff) {
            return false;
        }
    }
    return true;
}

/* ── Rule validators ────────────────────────────────────────────────── */

static bool identifier_valid(const char *value, size_t length)
{
    if (length == 0) {
        return false;
    }
    if (!ascii_alnum(value[0]) && value[0] != '_') {
        return false;
    }
    for (size_t i = 1; i < length; i++) {
        char c = value[i];
        if (!ascii_alnum(c) && c != '_' && c != '-' && c != '.') {
            return false;
        }
    }
    return true;
}

static bool enum_valid(const char *value, const char *const *allowed)
{
    if (!allowed) {
        return false;
    }
    for (size_t i = 0; allowed[i] != NULL; i++) {
        if (strcmp(value, allowed[i]) == 0) {
            return true;
        }
    }
    return false;
}

static bool boolean_valid(const char *value)
{
    return strcmp(value, "true") == 0 || strcmp(value, "false") == 0 ||
           strcmp(value, "1") == 0 || strcmp(value, "0") == 0;
}

/* Unsigned decimal without a leading zero, bounded and overflow safe. */
static bool decimal_parse(const char *value, unsigned long minimum,
                          unsigned long maximum, bool allow_zero,
                          unsigned long *out_value)
{
    size_t length = strlen(value);
    unsigned long parsed = 0;

    if (length == 0 || length > 20) {
        return false;
    }
    if (length > 1 && value[0] == '0') {
        return false;
    }
    if (value[0] == '0' && !allow_zero) {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        unsigned digit;
        if (!ascii_digit(value[i])) {
            return false;
        }
        digit = (unsigned)(value[i] - '0');
        if (parsed > (ULONG_MAX - digit) / 10UL) {
            return false;
        }
        parsed = parsed * 10UL + digit;
    }
    if (parsed < minimum || parsed > maximum) {
        return false;
    }
    if (out_value) {
        *out_value = parsed;
    }
    return true;
}

static bool decimal_range_valid(const char *value, const app_config_rule_t *rule)
{
    return decimal_parse(value, rule->min_value, rule->max_value, false, NULL);
}

static bool context_target_valid(const char *value, const app_config_rule_t *rule)
{
    /* 0 explicitly disables the context guard; any other accepted value must
     * be inside the documented 4096-131072 window. */
    if (strcmp(value, "0") == 0) {
        return true;
    }
    return decimal_parse(value, rule->min_value, rule->max_value, false, NULL);
}

/* Keep in sync with cap_im_tg_admin_user_id_is_valid() in cap_im_tg.c. */
static bool tg_admin_id_valid(const char *value)
{
    size_t length = strlen(value);

    if (length == 0 || length > 20 || value[0] == '0') {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        if (!ascii_digit(value[i])) {
            return false;
        }
    }
    return true;
}

static bool prefix_ci(const char *value, size_t length, const char *prefix)
{
    size_t prefix_length = strlen(prefix);

    if (length < prefix_length) {
        return false;
    }
    for (size_t i = 0; i < prefix_length; i++) {
        char a = value[i];
        char b = prefix[i];
        if (a >= 'A' && a <= 'Z') {
            a = (char)(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = (char)(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

/*
 * Absolute http(s) URL with a non-empty host (DNS name, IPv4 or bracketed
 * IPv6) and an optional valid port. Userinfo is intentionally allowed here:
 * llm_base_url can carry credentials, which the redaction paths already
 * treat as sensitive. Whitespace, control bytes and backslashes are rejected
 * so the value cannot inject an HTTP header or alter request framing.
 */
static bool url_valid(const char *value, size_t length)
{
    const char *end = value + length;
    const char *cursor;

    if (prefix_ci(value, length, "https://")) {
        cursor = value + 8;
    } else if (prefix_ci(value, length, "http://")) {
        cursor = value + 7;
    } else {
        return false;
    }
    for (const char *p = value; p < end; p++) {
        if (!ascii_visible(*p) || *p == '\\') {
            return false;
        }
    }

    const char *authority_end = cursor;
    while (authority_end < end && *authority_end != '/' &&
            *authority_end != '?' && *authority_end != '#') {
        authority_end++;
    }
    if (authority_end == cursor) {
        return false;
    }

    const char *host = cursor;
    for (const char *p = cursor; p < authority_end; p++) {
        if (*p == '@') {
            if (p == cursor) {
                return false;
            }
            host = p + 1;
        }
    }
    if (host >= authority_end) {
        return false;
    }

    const char *host_end;
    if (*host == '[') {
        const char *close = memchr(host + 1, ']', (size_t)(authority_end - host - 1));
        if (!close || close == host + 1) {
            return false;
        }
        for (const char *p = host + 1; p < close; p++) {
            if (!ascii_hex(*p) && *p != ':' && *p != '.') {
                return false;
            }
        }
        host_end = close + 1;
    } else {
        host_end = host;
        while (host_end < authority_end && *host_end != ':') {
            host_end++;
        }
        if (host_end == host) {
            return false;
        }
        if (host[0] == '.' || host_end[-1] == '.') {
            return false;
        }
        for (const char *p = host; p < host_end; p++) {
            if (!ascii_alnum(*p) && *p != '.' && *p != '-' && *p != '_') {
                return false;
            }
        }
        for (const char *p = host; p + 1 < host_end; p++) {
            if (p[0] == '.' && p[1] == '.') {
                return false;
            }
        }
    }
    if (host_end < authority_end) {
        if (*host_end != ':') {
            return false;
        }
        const char *port = host_end + 1;
        unsigned long parsed = 0;
        if (port == authority_end || (size_t)(authority_end - port) > 5) {
            return false;
        }
        for (const char *p = port; p < authority_end; p++) {
            if (!ascii_digit(*p)) {
                return false;
            }
            parsed = parsed * 10UL + (unsigned long)(*p - '0');
        }
        if (parsed == 0 || parsed > 65535) {
            return false;
        }
    }
    return true;
}

static bool tz_parse_name(const char **cursor, const char *end)
{
    const char *p = *cursor;

    if (p < end && *p == '<') {
        const char *close = memchr(p + 1, '>', (size_t)(end - p - 1));
        if (!close || close == p + 1) {
            return false;
        }
        for (const char *q = p + 1; q < close; q++) {
            if (!ascii_alnum(*q) && *q != '+' && *q != '-' && *q != '_') {
                return false;
            }
        }
        *cursor = close + 1;
        return true;
    }
    const char *start = p;
    while (p < end && ascii_alpha(*p)) {
        p++;
    }
    if ((size_t)(p - start) < 3) {
        return false;
    }
    *cursor = p;
    return true;
}

static bool tz_parse_two_digits(const char **cursor, const char *end, unsigned limit,
                                unsigned *out)
{
    const char *p = *cursor;
    unsigned value = 0;

    if (p >= end || !ascii_digit(*p)) {
        return false;
    }
    while (p < end && ascii_digit(*p)) {
        value = value * 10U + (unsigned)(*p - '0');
        p++;
        if (value > limit) {
            return false;
        }
    }
    *cursor = p;
    *out = value;
    return true;
}

static bool tz_parse_offset(const char **cursor, const char *end, bool required)
{
    const char *p = *cursor;
    unsigned hour = 0;
    unsigned part = 0;

    if (p < end && (*p == '+' || *p == '-')) {
        p++;
    } else if (!required) {
        return false;
    }
    if (p >= end || !ascii_digit(*p)) {
        return false;
    }
    unsigned digits = 0;
    while (p < end && ascii_digit(*p) && digits < 3) {
        hour = hour * 10U + (unsigned)(*p - '0');
        p++;
        digits++;
    }
    if (hour > 24) {
        return false;
    }
    for (unsigned field = 0; field < 2 && p < end && *p == ':'; field++) {
        p++;
        if (!tz_parse_two_digits(&p, end, 59, &part)) {
            return false;
        }
    }
    *cursor = p;
    return true;
}

static bool tz_parse_rule(const char **cursor, const char *end)
{
    const char *p = *cursor;
    unsigned value = 0;

    if (p >= end) {
        return false;
    }
    if (*p == 'J') {
        p++;
        if (!tz_parse_two_digits(&p, end, 365, &value) || value == 0) {
            return false;
        }
    } else if (*p == 'M') {
        unsigned month = 0;
        unsigned week = 0;
        unsigned day = 0;
        p++;
        if (!tz_parse_two_digits(&p, end, 12, &month) || month == 0 ||
                p >= end || *p++ != '.' ||
                !tz_parse_two_digits(&p, end, 5, &week) || week == 0 ||
                p >= end || *p++ != '.' ||
                !tz_parse_two_digits(&p, end, 6, &day)) {
            return false;
        }
    } else if (ascii_digit(*p)) {
        if (!tz_parse_two_digits(&p, end, 365, &value)) {
            return false;
        }
    } else {
        return false;
    }
    if (p < end && *p == '/') {
        p++;
        unsigned hour = 0;
        unsigned minute = 0;
        if (!tz_parse_two_digits(&p, end, 167, &hour)) {
            return false;
        }
        if (p < end && *p == ':') {
            p++;
            if (!tz_parse_two_digits(&p, end, 59, &minute)) {
                return false;
            }
            if (p < end && *p == ':') {
                p++;
                if (!tz_parse_two_digits(&p, end, 59, &minute)) {
                    return false;
                }
            }
        }
    }
    *cursor = p;
    return true;
}

static bool iana_timezone_valid(const char *value, size_t length)
{
    size_t components = 0;
    size_t component_length = 0;
    bool first_component = true;

    if (length == 0 || !ascii_alpha(value[0])) {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        char c = value[i];
        if (c == '/') {
            if (component_length == 0) {
                return false;
            }
            components++;
            component_length = 0;
            first_component = false;
            continue;
        }
        if (!ascii_alnum(c) && c != '_' && c != '+' && c != '-') {
            return false;
        }
        if (first_component && !ascii_alpha(c) && i == 0) {
            return false;
        }
        component_length++;
    }
    return component_length > 0 && components >= 1;
}

/*
 * Accept the POSIX TZ form used by the device (optionally with DST rules)
 * and the IANA Area/City spelling. The grammar is bounded and does not call
 * setenv()/tzset(); the actual runtime fallback remains in main.c.
 */
static bool timezone_valid(const char *value, size_t length)
{
    const char *end = value + length;
    const char *p = value;

    for (size_t i = 0; i < length; i++) {
        char c = value[i];
        if (!ascii_alnum(c) && c != '+' && c != '-' && c != ':' &&
                c != ',' && c != '.' && c != '/' && c != '<' &&
                c != '>' && c != '_') {
            return false;
        }
    }
    if (strchr(value, '/') && !strchr(value, ',') && !strchr(value, '<')) {
        return iana_timezone_valid(value, length);
    }
    if (!tz_parse_name(&p, end)) {
        return false;
    }
    if (p == end) {
        return true;
    }
    if (!tz_parse_offset(&p, end, true)) {
        return false;
    }
    if (p == end) {
        return true;
    }
    if (!tz_parse_name(&p, end)) {
        return false;
    }
    if (p == end) {
        return true;
    }
    if (*p != ',') {
        if (!tz_parse_offset(&p, end, true)) {
            return false;
        }
        if (p == end) {
            return true;
        }
    }
    if (p >= end || *p != ',') {
        return false;
    }
    p++;
    if (!tz_parse_rule(&p, end)) {
        return false;
    }
    if (p >= end || *p != ',') {
        return false;
    }
    p++;
    if (!tz_parse_rule(&p, end)) {
        return false;
    }
    return p == end;
}

static bool csv_identifier_valid(const char *value, size_t length)
{
    const char *end = value + length;
    const char *token = value;

    if (length == 0) {
        return true;
    }
    while (token <= end) {
        const char *comma = memchr(token, ',', (size_t)(end - token));
        const char *token_end = comma ? comma : end;
        const char *start = token;
        const char *stop = token_end;

        while (start < stop && (*start == ' ' || *start == '\t')) {
            start++;
        }
        while (stop > start && (stop[-1] == ' ' || stop[-1] == '\t')) {
            stop--;
        }
        if (start == stop || (size_t)(stop - start) > 63 ||
                !identifier_valid(start, (size_t)(stop - start))) {
            return false;
        }
        if (!comma) {
            return true;
        }
        token = comma + 1;
        if (token == end) {
            return false; /* trailing comma */
        }
    }
    return false;
}

static bool allowlist_token_valid(const char *token, size_t length)
{
    if (length == 0) {
        return false;
    }
    if (length >= 2 && token[0] == '[' && token[length - 1] == ']') {
        token++;
        length -= 2;
        if (length == 0) {
            return false;
        }
    }
    if (length == 1 && token[0] == '*') {
        return true;
    }
    if (length >= 2 && token[0] == '*' && token[1] == '.') {
        token += 2;
        length -= 2;
        if (length == 0) {
            return false;
        }
    } else if (token[0] == '.') {
        token++;
        length--;
        if (length == 0) {
            return false;
        }
    }
    for (size_t i = 0; i < length; i++) {
        char c = token[i];
        if (!ascii_alnum(c) && c != '.' && c != '-' && c != '_' && c != ':') {
            return false;
        }
    }
    return true;
}

static bool allowlist_valid(const char *value, size_t length)
{
    const char *end = value + length;
    const char *token = value;

    if (length == 0) {
        return true;
    }
    while (token <= end) {
        const char *comma = memchr(token, ',', (size_t)(end - token));
        const char *token_end = comma ? comma : end;
        const char *start = token;
        const char *stop = token_end;

        while (start < stop && (*start == ' ' || *start == '\t')) {
            start++;
        }
        while (stop > start && (stop[-1] == ' ' || stop[-1] == '\t')) {
            stop--;
        }
        if (!allowlist_token_valid(start, (size_t)(stop - start))) {
            return false;
        }
        if (!comma) {
            return true;
        }
        token = comma + 1;
        if (token == end) {
            return false; /* trailing comma */
        }
    }
    return false;
}

/* Telegram bot tokens are "<bot id>:<token>". Keep the domain bounded but do
 * not depend on the provider's current token length. */
static bool policy_text_valid(const char *value)
{
    return app_capabilities_mcp_policy_valid(value);
}

/* Telegram tokens are "<bot id>:<token>"; keep this stricter than the
 * runtime's non-empty check but independent of the current token length. */
static bool tg_bot_token_valid(const char *value)
{
    const char *colon = strchr(value, ':');

    if (!colon || colon == value || colon - value > 20) {
        return false;
    }
    for (const char *p = value; p < colon; p++) {
        if (!ascii_digit(*p) || (p == value && *p == '0')) {
            return false;
        }
    }
    const char *token = colon + 1;
    size_t token_length = strlen(token);
    if (token_length == 0) {
        return false;
    }
    for (const char *p = token; *p; p++) {
        if (!ascii_alnum(*p) && *p != '_' && *p != '-') {
            return false;
        }
    }
    return true;
}

/* ── Public field accessors ─────────────────────────────────────────── */

size_t app_config_field_count(void)
{
    return s_field_count;
}

const app_config_field_t *app_config_field_at(size_t index)
{
    return index < s_field_count ? &s_fields[index] : NULL;
}

const app_config_field_t *app_config_field_find_by_name(const char *name)
{
    if (!name) {
        return NULL;
    }
    for (size_t i = 0; i < s_field_count; i++) {
        if (strcmp(s_fields[i].name, name) == 0) {
            return &s_fields[i];
        }
    }
    return NULL;
}

const app_config_field_t *app_config_field_find_by_nvs_key(const char *nvs_key)
{
    if (!nvs_key) {
        return NULL;
    }
    for (size_t i = 0; i < s_field_count; i++) {
        if (strcmp(s_fields[i].nvs_key, nvs_key) == 0) {
            return &s_fields[i];
        }
    }
    return NULL;
}

const char *app_config_field_name(const app_config_field_t *field)
{
    return field ? field->name : NULL;
}

const char *app_config_field_group(const app_config_field_t *field)
{
    return field ? field->group : NULL;
}

const char *app_config_field_nvs_key(const app_config_field_t *field)
{
    return field ? field->nvs_key : NULL;
}

const char *app_config_field_default(const app_config_field_t *field)
{
    return field ? field->default_value : NULL;
}

size_t app_config_field_size(const app_config_field_t *field)
{
    return field ? field->size : 0;
}

bool app_config_field_is_optional(const app_config_field_t *field)
{
    return field && field->available_offset != SIZE_MAX;
}

const char *app_config_field_value(const app_config_t *config,
                                   const app_config_field_t *field)
{
    if (!config || !field) {
        return NULL;
    }
    return (const char *)config + field->offset;
}

char *app_config_field_value_mut(app_config_t *config,
                                 const app_config_field_t *field)
{
    if (!config || !field) {
        return NULL;
    }
    return (char *)config + field->offset;
}

bool app_config_field_available(const app_config_t *config,
                                const app_config_field_t *field)
{
    if (!field) {
        return false;
    }
    if (field->available_offset == SIZE_MAX) {
        return true;
    }
    if (!config) {
        return false;
    }
    return *(const bool *)((const char *)config + field->available_offset);
}

void app_config_field_set_available(app_config_t *config,
                                    const app_config_field_t *field,
                                    bool available)
{
    if (!config || !field || field->available_offset == SIZE_MAX) {
        return;
    }
    *(bool *)((char *)config + field->available_offset) = available;
}

/* ── Validation ─────────────────────────────────────────────────────── */

static esp_err_t reject(app_config_validation_error_t *error,
                        const app_config_field_t *field, const char *message)
{
    if (error) {
        error->field = field ? field->name : NULL;
        error->message = message;
    }
    return ESP_ERR_INVALID_ARG;
}

esp_err_t app_config_field_validate(const app_config_field_t *field,
                                    const char *value,
                                    app_config_validation_error_t *error)
{
    if (error) {
        error->field = NULL;
        error->message = NULL;
    }
    if (!field || !value) {
        return reject(error, field, "missing value");
    }

    size_t stored_length = strnlen(value, field->size);
    if (stored_length == field->size) {
        return reject(error, field, "value does not fit the configuration buffer");
    }
    size_t limit = field->size - 1;
    if (field->rule.max_len != 0 && field->rule.max_len < limit) {
        limit = field->rule.max_len;
    }
    if (stored_length > limit) {
        return reject(error, field, "value is too long");
    }
    if (stored_length == 0) {
        if (!(field->rule.flags & APP_CONFIG_FLAG_ALLOW_EMPTY)) {
            return reject(error, field, "value must not be empty");
        }
    }
    if (stored_length < field->rule.min_len) {
        return reject(error, field, "value is too short");
    }

    switch (field->rule.kind) {
    case APP_CONFIG_KIND_UTF8:
    case APP_CONFIG_KIND_WIFI_SSID:
        if (stored_length != 0 && !utf8_text_is_valid(value, stored_length)) {
            return reject(error, field, "value must be valid UTF-8 without control characters");
        }
        break;
    case APP_CONFIG_KIND_WIFI_PASSWORD:
        if (stored_length != 0 &&
                (stored_length < 8 || stored_length > 63 ||
                 !utf8_text_is_valid(value, stored_length))) {
            return reject(error, field,
                          "value must be empty or 8-63 UTF-8 bytes without control characters");
        }
        break;
    case APP_CONFIG_KIND_ASCII:
        for (size_t i = 0; i < stored_length; i++) {
            if (!ascii_printable(value[i])) {
                return reject(error, field, "value must be printable ASCII");
            }
        }
        if (stored_length != 0 &&
                (value[0] == ' ' || value[stored_length - 1] == ' ')) {
            return reject(error, field, "value must not start or end with whitespace");
        }
        break;
    case APP_CONFIG_KIND_TOKEN:
        for (size_t i = 0; i < stored_length; i++) {
            if (!ascii_visible(value[i])) {
                return reject(error, field, "value must be visible ASCII without spaces");
            }
        }
        break;
    case APP_CONFIG_KIND_IDENTIFIER:
        if (stored_length != 0 && !identifier_valid(value, stored_length)) {
            return reject(error, field, "value must be an identifier ([A-Za-z0-9_.-])");
        }
        break;
    case APP_CONFIG_KIND_ENUM:
        if (!enum_valid(value, field->rule.allowed_values)) {
            return reject(error, field, "unsupported value");
        }
        break;
    case APP_CONFIG_KIND_BOOLEAN:
        if (!boolean_valid(value)) {
            return reject(error, field, "value must be true, false, 1 or 0");
        }
        break;
    case APP_CONFIG_KIND_DECIMAL:
        if (!decimal_range_valid(value, &field->rule)) {
            return reject(error, field, "value is not a decimal integer in the supported range");
        }
        break;
    case APP_CONFIG_KIND_CONTEXT_TARGET:
        if (!context_target_valid(value, &field->rule)) {
            return reject(error, field, "value must be 0 or a decimal integer in the supported range");
        }
        break;
    case APP_CONFIG_KIND_URL:
        if (stored_length != 0 && !url_valid(value, stored_length)) {
            return reject(error, field, "value must be an absolute http(s) URL");
        }
        break;
    case APP_CONFIG_KIND_TIMEZONE:
        if (!timezone_valid(value, stored_length)) {
            return reject(error, field, "value must be a bounded POSIX TZ or IANA timezone");
        }
        break;
    case APP_CONFIG_KIND_CSV_IDENTIFIER:
        if (!csv_identifier_valid(value, stored_length)) {
            return reject(error, field, "value must be a comma-separated list of identifiers");
        }
        break;
    case APP_CONFIG_KIND_ALLOWLIST:
        if (!allowlist_valid(value, stored_length)) {
            return reject(error, field, "value must be a comma-separated host allowlist");
        }
        break;
    case APP_CONFIG_KIND_MCP_POLICY:
        if (!policy_text_valid(value)) {
            return reject(error, field, "value must be a valid MCP policy");
        }
        break;
    case APP_CONFIG_KIND_INDICATOR: {
        app_indicator_config_t parsed;
        if (stored_length != 0 && !app_indicator_parse(value, &parsed)) {
            return reject(error, field, "value must be a valid LED indicator setting");
        }
        break;
    }
    case APP_CONFIG_KIND_TG_ADMIN_ID:
        if (stored_length != 0 && !tg_admin_id_valid(value)) {
            return reject(error, field, "value must be a positive numeric Telegram user ID");
        }
        break;
    case APP_CONFIG_KIND_TG_BOT_TOKEN:
        if (stored_length != 0 && !tg_bot_token_valid(value)) {
            return reject(error, field, "value must be a Telegram bot token");
        }
        break;
    default:
        return reject(error, field, "unsupported validation rule");
    }

    /* The registry probes are live lookups, not a boot-time snapshot: an ID
     * registered later is accepted by the next validation. An empty value is
     * "not configured yet" (or the static endpoint default), not an ID. */
    if (stored_length != 0) {
        if ((field->rule.flags & APP_CONFIG_FLAG_LLM_BACKEND_REGISTRY) &&
                s_llm_registry_probes.backend_registered &&
                !s_llm_registry_probes.backend_registered(value)) {
            return reject(error, field, "unknown LLM backend type");
        }
        if ((field->rule.flags & APP_CONFIG_FLAG_LLM_ENDPOINT_REGISTRY) &&
                s_llm_registry_probes.endpoint_provider_registered &&
                !s_llm_registry_probes.endpoint_provider_registered(value)) {
            return reject(error, field, "unknown LLM endpoint provider");
        }
    }
    return ESP_OK;
}

esp_err_t app_config_field_set(app_config_t *config,
                               const app_config_field_t *field,
                               const char *value)
{
    if (!config || !field || !value) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = app_config_field_validate(field, value, NULL);
    if (err != ESP_OK) {
        return err;
    }
    size_t length = strlen(value);
    memcpy(app_config_field_value_mut(config, field), value, length + 1);
    app_config_field_set_available(config, field, true);
    return ESP_OK;
}

void app_config_set_llm_registry_probes(const app_config_llm_registry_probes_t *probes)
{
    if (probes) {
        s_llm_registry_probes = *probes;
    } else {
        memset(&s_llm_registry_probes, 0, sizeof(s_llm_registry_probes));
    }
}

esp_err_t app_config_validate(const app_config_t *config,
                              app_config_validation_error_t *error)
{
    if (error) {
        error->field = NULL;
        error->message = NULL;
    }
    if (!config) {
        return reject(error, NULL, "missing configuration snapshot");
    }
    for (size_t i = 0; i < s_field_count; i++) {
        const app_config_field_t *field = &s_fields[i];
        esp_err_t err = app_config_field_validate(field,
                                                  app_config_field_value(config, field),
                                                  error);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static const char *wifi_validation_message(const app_config_field_t *field)
{
    if (strcmp(field->name, "wifi_ssid") == 0) {
        return "wifi_ssid must be 1-31 characters";
    }
    if (strcmp(field->name, "wifi_password") == 0) {
        return "wifi_password must be empty or 8-63 characters";
    }
    if (strcmp(field->name, "ap_ssid") == 0) {
        return "ap_ssid must be 1-32 characters";
    }
    if (strcmp(field->name, "ap_password") == 0) {
        return "ap_password must be empty or 8-63 characters";
    }
    if (strcmp(field->name, "ap_behavior") == 0) {
        return "ap_behavior must be keep or close_on_sta";
    }
    return "invalid Wi-Fi configuration";
}

esp_err_t app_config_validate_wifi(const app_config_t *config, const char **message)
{
    if (message) {
        *message = NULL;
    }
    if (!config) {
        if (message) {
            *message = "Missing Wi-Fi configuration";
        }
        return ESP_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < s_field_count; i++) {
        const app_config_field_t *field = &s_fields[i];
        if (strcmp(field->group, "wifi") != 0) {
            continue;
        }
        if (app_config_field_validate(field, app_config_field_value(config, field), NULL) != ESP_OK) {
            if (message) {
                *message = wifi_validation_message(field);
            }
            return ESP_ERR_INVALID_ARG;
        }
    }
    return ESP_OK;
}
