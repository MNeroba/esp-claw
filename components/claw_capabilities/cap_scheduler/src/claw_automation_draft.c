/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Deterministic draft preview rendering and approval binding.
 *
 * The confirmation message is deliberately structured rather than a plain
 * instruction dump: destination, schedule, effective limits and tool policy
 * are written before the instruction, so an instruction of any accepted size
 * can never push those fields out of the preview. The instruction itself is
 * shown as a bounded, UTF-8-safe excerpt and further bytes are available only
 * through explicit bounded pages.
 */
#include "claw_automation_internal.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define DRAFT_HASH_OFFSET_BASIS UINT64_C(14695981039346656037)
#define DRAFT_HASH_PRIME        UINT64_C(1099511628211)

/* Keep the default tool list in sync with the shared read-only policy table in
 * claw_cap_policy.c. Only these read-only tools run when a draft has no
 * explicit list. */
#define DRAFT_DEFAULT_TOOLS_CSV "web_search, memory_list, get_system_info, get_current_time, time_now, inspect_image"

typedef struct {
    char *out;
    size_t size;
    size_t used;
    bool failed;
} draft_writer_t;

static void draft_hash_update(uint64_t *hash, const char *text, size_t length)
{
    for (size_t i = 0; i < length; i++) {
        *hash ^= (uint8_t)text[i];
        *hash *= DRAFT_HASH_PRIME;
    }
}

void claw_automation_draft_approval(const char *def_json,
                                    const char *instruction,
                                    const char *owner,
                                    char *out,
                                    size_t out_size)
{
    const char *def = def_json ? def_json : "";
    const char *text = instruction ? instruction : "";
    const char *chat = owner ? owner : "";
    uint64_t hash = DRAFT_HASH_OFFSET_BASIS;

    /* NUL terminators make the three segments unambiguous: neither JSON nor a
     * cJSON string can contain a raw NUL byte. */
    draft_hash_update(&hash, def, strlen(def) + 1);
    draft_hash_update(&hash, text, strlen(text) + 1);
    draft_hash_update(&hash, chat, strlen(chat) + 1);
    if (out && out_size > 0) {
        snprintf(out, out_size, "%016" PRIx64, hash);
    }
}

size_t claw_automation_text_prefix(const char *text,
                                   size_t offset,
                                   size_t max_bytes,
                                   size_t *out_start)
{
    size_t length = text ? strlen(text) : 0;
    size_t start;

    if (offset > length) {
        offset = length;
    }
    /* A callback offset is untrusted. Never start inside a UTF-8 sequence. */
    while (offset < length && ((unsigned char)text[offset] & 0xc0) == 0x80) {
        offset++;
    }
    start = offset;
    size_t available = length - start;
    size_t take = available < max_bytes ? available : max_bytes;

    /* Never end in the middle of a multi-byte code point. */
    while (take > 0 && start + take < length &&
            ((unsigned char)text[start + take] & 0xc0) == 0x80) {
        take--;
    }
    if (take == 0 && start < length) {
        size_t code_point = 1;

        while (start + code_point < length &&
                ((unsigned char)text[start + code_point] & 0xc0) == 0x80) {
            code_point++;
        }
        if (code_point <= max_bytes) {
            take = code_point;
        }
    }
    if (out_start) {
        *out_start = start;
    }
    return take;
}

static void draft_write(draft_writer_t *writer, const char *format, ...)
{
    va_list args;
    int written;

    if (writer->failed || !writer->out || writer->size == 0) {
        return;
    }
    if (writer->used >= writer->size) {
        writer->failed = true;
        return;
    }
    va_start(args, format);
    written = vsnprintf(writer->out + writer->used, writer->size - writer->used,
                        format, args);
    va_end(args);
    if (written < 0 || (size_t)written >= writer->size - writer->used) {
        writer->failed = true;
        writer->out[writer->size - 1] = '\0';
        return;
    }
    writer->used += (size_t)written;
}

static const char *draft_type_string(claw_automation_type_t type)
{
    switch (type) {
    case CLAW_AUTOMATION_TYPE_REMINDER:
        return "reminder";
    case CLAW_AUTOMATION_TYPE_AGENT_TASK:
        return "agent_task";
    case CLAW_AUTOMATION_TYPE_MONITORING:
        return "monitoring";
    case CLAW_AUTOMATION_TYPE_CAPABILITY_TASK:
    default:
        return "capability_task";
    }
}

static const char *draft_channel_string(claw_automation_delivery_channel_t channel)
{
    switch (channel) {
    case CLAW_AUTOMATION_DELIVERY_TELEGRAM:
        return "telegram";
    case CLAW_AUTOMATION_DELIVERY_NONE:
        return "none";
    case CLAW_AUTOMATION_DELIVERY_WEB:
    default:
        return "web";
    }
}

static const char *draft_policy_string(claw_automation_notify_policy_t policy)
{
    switch (policy) {
    case CLAW_AUTOMATION_POLICY_ON_CHANGE:
        return "on_change";
    case CLAW_AUTOMATION_POLICY_ON_ERROR:
        return "on_error";
    case CLAW_AUTOMATION_POLICY_NEVER:
        return "never";
    case CLAW_AUTOMATION_POLICY_ALWAYS:
    default:
        return "always";
    }
}

static const char *draft_day_name(unsigned day)
{
    static const char *const names[] = {
        "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
    };

    return day < sizeof(names) / sizeof(names[0]) ? names[day] : "?";
}

static void draft_format_time(int64_t ms, char *out, size_t size)
{
    time_t at = (time_t)(ms / 1000);
    struct tm local = {0};

    if (localtime_r(&at, &local) != NULL &&
            strftime(out, size, "%Y-%m-%d %H:%M", &local) > 0) {
        return;
    }
    snprintf(out, size, "unknown");
}

static void draft_format_cap(uint32_t value, char *out, size_t size)
{
    if (value > 0) {
        snprintf(out, size, "%u", (unsigned)value);
    } else {
        snprintf(out, size, "unlimited");
    }
}

static void draft_write_schedule(draft_writer_t *writer,
                                 const claw_automation_def_t *def)
{
    char schedule[128];
    char when[40];

    switch (def->schedule_kind) {
    case CLAW_AUTOMATION_SCHEDULE_ONCE:
        draft_format_time(def->at_ms, when, sizeof(when));
        snprintf(schedule, sizeof(schedule), "once at %s", when);
        break;
    case CLAW_AUTOMATION_SCHEDULE_DAILY:
        snprintf(schedule, sizeof(schedule), "daily at %s", def->time);
        break;
    case CLAW_AUTOMATION_SCHEDULE_WEEKLY: {
        char days[48];
        size_t used = 0;

        days[0] = '\0';
        for (unsigned day = 0; day < 7; day++) {
            if ((def->weekdays & (1U << day)) == 0) {
                continue;
            }
            int written = snprintf(days + used, sizeof(days) - used, "%s%s",
                                   used ? "," : "", draft_day_name(day));
            if (written < 0 || (size_t)written >= sizeof(days) - used) {
                break;
            }
            used += (size_t)written;
        }
        snprintf(schedule, sizeof(schedule), "weekly at %s on %s",
                 def->time, days[0] ? days : "(no days)");
        break;
    }
    case CLAW_AUTOMATION_SCHEDULE_INTERVAL:
        if (def->interval_ms > 0 && def->interval_ms % 3600000 == 0) {
            snprintf(schedule, sizeof(schedule), "every %lldh",
                     (long long)(def->interval_ms / 3600000));
        } else if (def->interval_ms > 0 && def->interval_ms % 60000 == 0) {
            snprintf(schedule, sizeof(schedule), "every %lldm",
                     (long long)(def->interval_ms / 60000));
        } else if (def->interval_ms > 0 && def->interval_ms % 1000 == 0) {
            snprintf(schedule, sizeof(schedule), "every %llds",
                     (long long)(def->interval_ms / 1000));
        } else {
            snprintf(schedule, sizeof(schedule), "every %lldms",
                     (long long)def->interval_ms);
        }
        break;
    case CLAW_AUTOMATION_SCHEDULE_CRON:
    default:
        snprintf(schedule, sizeof(schedule), "cron %s", def->cron);
        break;
    }
    draft_write(writer, "Schedule: %s", schedule);
    if (def->max_runs > 0) {
        draft_write(writer, ", max_runs=%d", def->max_runs);
    }
    draft_write(writer, "\n");

    if (def->start_at_ms > 0 || def->end_at_ms > 0) {
        char start[40] = "any";
        char end[40] = "none";

        if (def->start_at_ms > 0) {
            draft_format_time(def->start_at_ms, start, sizeof(start));
        }
        if (def->end_at_ms > 0) {
            draft_format_time(def->end_at_ms, end, sizeof(end));
        }
        draft_write(writer, "Window: start=%s, end=%s\n", start, end);
    }
}

static void draft_write_limits(draft_writer_t *writer,
                               const claw_automation_def_t *def)
{
    uint32_t timeout_ms = def->timeout_ms ? def->timeout_ms :
                          CLAW_AUTOMATION_DEFAULT_TIMEOUT_MS;
    char iterations[16];
    char tool_calls[16];
    char output_tokens[16];

    draft_format_cap(def->max_iterations, iterations, sizeof(iterations));
    draft_format_cap(def->max_tool_calls, tool_calls, sizeof(tool_calls));
    draft_format_cap(def->max_output_tokens, output_tokens, sizeof(output_tokens));

    draft_write(writer, "Limits: timeout=%us, tokens=", (unsigned)(timeout_ms / 1000));
    if (def->token_budget > 0) {
        draft_write(writer, "%u", (unsigned)def->token_budget);
    } else {
        draft_write(writer, "unlimited");
    }
    draft_write(writer, ", retries=%u\n", (unsigned)def->retries);
    draft_write(writer, "Caps: iterations=%s, tool_calls=%s, output_tokens=%s\n",
                iterations, tool_calls, output_tokens);
}

static void draft_write_tools(draft_writer_t *writer,
                              const claw_automation_def_t *def)
{
    if (def->tools_csv[0]) {
        draft_write(writer, "Tools: %s (explicit per-task list; hard-denied tools blocked)\n",
                    def->tools_csv);
    } else {
        draft_write(writer, "Tools: %s (default read-only allowlist; side-effect tools blocked)\n",
                    DRAFT_DEFAULT_TOOLS_CSV);
    }
}

static esp_err_t draft_write_instruction(draft_writer_t *writer,
                                         const char *instruction,
                                         size_t offset,
                                         claw_automation_draft_preview_t *preview)
{
    size_t length = instruction ? strlen(instruction) : 0;
    size_t available = writer->size > writer->used ? writer->size - writer->used : 0;
    size_t start = offset;
    size_t prefix_len;
    char prefix[96];
    size_t budget;
    size_t actual;
    bool more;

    if (preview) {
        preview->instruction_len = length;
        preview->instruction_offset = 0;
        preview->instruction_bytes = 0;
        preview->next_offset = 0;
        preview->instruction_truncated = false;
    }
    if (!instruction || length == 0) {
        draft_write(writer, "\nInstruction: (empty)\n");
        return writer->failed ? ESP_ERR_INVALID_SIZE : ESP_OK;
    }
    /* Align the requested offset first so the page label reports the actual
     * byte where the excerpt starts. */
    (void)claw_automation_text_prefix(instruction, offset, 0, &start);
    if (start >= length) {
        draft_write(writer, "\nInstruction: (end of instruction)\n");
        if (preview) {
            preview->instruction_len = length;
            preview->instruction_offset = length;
        }
        return writer->failed ? ESP_ERR_INVALID_SIZE : ESP_OK;
    }

    if (start == 0) {
        prefix_len = (size_t)snprintf(prefix, sizeof(prefix), "\nInstruction: ");
    } else {
        prefix_len = (size_t)snprintf(prefix, sizeof(prefix),
                                      "\nInstruction continuation from byte %u of %u:\n",
                                      (unsigned)start, (unsigned)length);
    }
    if (prefix_len >= sizeof(prefix) || available <= prefix_len + 1) {
        return ESP_ERR_INVALID_SIZE;
    }
    budget = available - prefix_len - 1;
    actual = claw_automation_text_prefix(instruction, start, budget, &start);
    more = start + actual < length;
    if (more) {
        /* Reserve room for an explicit marker and retake the excerpt only
         * when the instruction really continues. A UTF-8 code point that gets
         * clipped at the exact boundary is handled by the second pass too. */
        const size_t reserve = 160;

        if (budget <= reserve + 1) {
            return ESP_ERR_INVALID_SIZE;
        }
        budget -= reserve;
        actual = claw_automation_text_prefix(instruction, start, budget, &start);
    }
    if (actual == 0) {
        return ESP_ERR_INVALID_SIZE;
    }
    draft_write(writer, "%s", prefix);
    draft_write(writer, "%.*s", (int)actual, instruction + start);

    if (start == 0 && !more) {
        draft_write(writer, "\n");
    } else if (start == 0) {
        draft_write(writer,
                    "\n[Instruction truncated: preview shows bytes %u-%u of %u. "
                    "Use Review to read the rest.]\n",
                    (unsigned)start, (unsigned)(start + actual), (unsigned)length);
    } else if (more) {
        draft_write(writer, "\n[More instruction remains. Use Next.]\n");
    } else {
        draft_write(writer, "\n[End of instruction.]\n");
    }
    if (preview) {
        preview->instruction_len = length;
        preview->instruction_offset = start;
        preview->instruction_bytes = actual;
        preview->instruction_truncated = more;
        preview->next_offset = more ? start + actual : 0;
    }
    return writer->failed ? ESP_ERR_INVALID_SIZE : ESP_OK;
}

esp_err_t claw_automation_render_draft(const claw_automation_def_t *def,
                                       const char *instruction,
                                       size_t instruction_offset,
                                       char *out,
                                       size_t out_size,
                                       claw_automation_draft_preview_t *out_preview)
{
    draft_writer_t writer;

    if (!def || !out || out_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    out[0] = '\0';
    writer.out = out;
    writer.size = out_size;
    writer.used = 0;
    writer.failed = false;

    draft_write(&writer, "Automation: %s\n", def->name[0] ? def->name : "(unnamed)");
    draft_write(&writer, "Type: %s\n", draft_type_string(def->type));
    draft_write(&writer, "Destination: %s", draft_channel_string(def->channel));
    if (def->chat_id[0]) {
        draft_write(&writer, ":%s", def->chat_id);
    }
    draft_write(&writer, " (notification policy: %s)\n",
                draft_policy_string(def->policy));
    draft_write_schedule(&writer, def);
    draft_write_limits(&writer, def);
    draft_write_tools(&writer, def);
    if (writer.failed) {
        return ESP_ERR_INVALID_SIZE;
    }
    return draft_write_instruction(&writer, instruction, instruction_offset,
                                   out_preview);
}
