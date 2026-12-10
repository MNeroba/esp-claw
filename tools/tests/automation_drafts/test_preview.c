/* Host tests for the bounded structured draft preview.
 * The production renderer/digest functions are extracted verbatim; only SDK
 * headers are replaced by the small host seams created by run_tests.py. */
#define _GNU_SOURCE
#include <assert.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "claw_automation.h"

#define DRAFT_HASH_OFFSET_BASIS UINT64_C(14695981039346656037)
#define DRAFT_HASH_PRIME        UINT64_C(1099511628211)
#define DRAFT_DEFAULT_TOOLS_CSV "web_search, memory_list, get_system_info, time_now, inspect_image"

typedef struct {
    char *out;
    size_t size;
    size_t used;
    bool failed;
} draft_writer_t;

esp_err_t claw_automation_render_draft(const claw_automation_def_t *def,
                                       const char *instruction,
                                       size_t instruction_offset,
                                       char *out,
                                       size_t out_size,
                                       claw_automation_draft_preview_t *out_preview);
void claw_automation_draft_approval(const char *def_json,
                                    const char *instruction,
                                    const char *owner,
                                    char *out,
                                    size_t out_size);
size_t claw_automation_text_prefix(const char *text,
                                   size_t offset,
                                   size_t max_bytes,
                                   size_t *out_start);

#include "draft.inc"

static void init_def(claw_automation_def_t *def)
{
    memset(def, 0, sizeof(*def));
    memset(def->name, 'N', sizeof(def->name) - 1);
    def->type = CLAW_AUTOMATION_TYPE_AGENT_TASK;
    def->channel = CLAW_AUTOMATION_DELIVERY_TELEGRAM;
    memset(def->chat_id, '9', sizeof(def->chat_id) - 1);
    def->policy = CLAW_AUTOMATION_POLICY_ON_CHANGE;
    def->schedule_kind = CLAW_AUTOMATION_SCHEDULE_WEEKLY;
    snprintf(def->time, sizeof(def->time), "%s", "23:59");
    def->weekdays = 0x7f;
    def->max_runs = 42;
    def->start_at_ms = 1765000000000LL;
    def->end_at_ms = 1767000000000LL;
    def->timeout_ms = 3600000;
    def->token_budget = 1000000;
    def->max_output_tokens = 999999;
    def->max_tool_calls = 777777;
    def->max_iterations = 555555;
    def->retries = 5;
    snprintf(def->tools_csv, sizeof(def->tools_csv), "%s",
             "web_search,memory_list,get_system_info,time_now,inspect_image");
}

static void assert_material_before_instruction(const char *text)
{
    const char *destination = strstr(text, "Destination: ");
    const char *schedule = strstr(text, "Schedule: ");
    const char *limits = strstr(text, "Limits: ");
    const char *caps = strstr(text, "Caps: ");
    const char *tools = strstr(text, "Tools: ");
    const char *instruction = strstr(text, "\nInstruction");

    assert(destination && schedule && limits && caps && tools && instruction);
    assert(destination < schedule);
    assert(schedule < limits);
    assert(limits < caps);
    assert(caps < tools);
    assert(tools < instruction);
    assert(strstr(text, "telegram:999999"));
    assert(strstr(text, "weekly at 23:59 on Sun,Mon,Tue,Wed,Thu,Fri,Sat"));
    assert(strstr(text, "max_runs=42"));
    assert(strstr(text, "timeout=3600s"));
    assert(strstr(text, "tokens=1000000"));
    assert(strstr(text, "iterations=555555"));
    assert(strstr(text, "tool_calls=777777"));
    assert(strstr(text, "output_tokens=999999"));
    assert(strstr(text, "retries=5"));
    assert(strstr(text, "web_search,memory_list,get_system_info,time_now,inspect_image"));
    assert(strstr(text, "explicit per-task list; hard-denied tools blocked"));
}

static void test_material_fields_and_truncation(void)
{
    claw_automation_def_t def;
    char text[CLAW_AUTOMATION_DRAFT_PREVIEW_MAX];
    claw_automation_draft_preview_t preview;
    char *instruction = calloc(1, CLAW_AUTOMATION_INSTRUCTION_MAX + 1);

    assert(instruction);
    memset(instruction, 'A', CLAW_AUTOMATION_INSTRUCTION_MAX);
    init_def(&def);
    memset(&preview, 0, sizeof(preview));
    assert(claw_automation_render_draft(&def, instruction, 0, text, sizeof(text),
                                        &preview) == ESP_OK);
    assert_material_before_instruction(text);
    assert(strstr(text, "[Instruction truncated:"));
    assert(strstr(text, "Use Review to read the rest."));
    assert(!strstr(text, "showing a complete"));
    assert(preview.instruction_len == CLAW_AUTOMATION_INSTRUCTION_MAX);
    assert(preview.instruction_bytes > 0);
    assert(preview.instruction_bytes < preview.instruction_len);
    assert(preview.next_offset == preview.instruction_bytes);
    assert(preview.instruction_truncated);

    /* A review page starts later but still renders every material field. */
    memset(&preview, 0, sizeof(preview));
    assert(claw_automation_render_draft(&def, instruction, preview.next_offset + 4096,
                                        text, sizeof(text), &preview) == ESP_OK);
    assert_material_before_instruction(text);
    assert(preview.instruction_offset >= 4096);
    assert(preview.instruction_bytes > 0);

    /* With a large enough buffer the exact 16 KiB instruction is complete. */
    char *large = calloc(1, 20000);
    assert(large);
    memset(&preview, 0, sizeof(preview));
    assert(claw_automation_render_draft(&def, instruction, 0, large, 20000,
                                        &preview) == ESP_OK);
    assert(!strstr(large, "[Instruction truncated:"));
    assert(preview.instruction_len == CLAW_AUTOMATION_INSTRUCTION_MAX);
    assert(preview.instruction_bytes == CLAW_AUTOMATION_INSTRUCTION_MAX);
    assert(preview.next_offset == 0);
    assert(!preview.instruction_truncated);
    assert(large[strlen(large) - 2] == 'A');
    free(large);
    free(instruction);
}

static bool is_utf8_boundary(const char *text, size_t offset)
{
    return offset == 0 || ((unsigned char)text[offset] & 0xc0) != 0x80;
}

static void test_utf8_excerpt_and_paging(void)
{
    static const char *const pieces[] = {
        "Ж", "€", "😀", "a", "\n",
    };
    char *instruction = calloc(1, 20000);
    size_t used = 0;

    assert(instruction);
    while (used + 8 < 19000) {
        const char *piece = pieces[used % (sizeof(pieces) / sizeof(pieces[0]))];
        size_t length = strlen(piece);
        memcpy(instruction + used, piece, length);
        used += length;
    }
    instruction[used] = '\0';

    /* Every page boundary is a valid UTF-8 start and concatenation loses no
     * bytes, including 2/3/4-byte code points at the cut. */
    char *rebuilt = calloc(1, used + 1);
    size_t offset = 0;
    size_t rebuilt_used = 0;
    unsigned pages = 0;

    assert(rebuilt);
    while (offset < used) {
        size_t start = 0;
        size_t take = claw_automation_text_prefix(instruction, offset, 97, &start);

        assert(take > 0);
        assert(start >= offset);
        assert(is_utf8_boundary(instruction, start));
        assert(start + take <= used);
        if (start + take < used) {
            assert(is_utf8_boundary(instruction, start + take));
        }
        memcpy(rebuilt + rebuilt_used, instruction + start, take);
        rebuilt_used += take;
        offset = start + take;
        pages++;
    }
    assert(pages > 100);
    assert(rebuilt_used == used);
    assert(strcmp(rebuilt, instruction) == 0);

    /* An unaligned callback offset is advanced to the next code point. */
    size_t start = 0;
    size_t take = claw_automation_text_prefix(instruction, 1, 64, &start);
    assert(start > 0);
    assert(is_utf8_boundary(instruction, start));
    assert(take > 0);

    /* The renderer's own excerpt must not split a code point either. */
    claw_automation_def_t def;
    char text[CLAW_AUTOMATION_DRAFT_PAGE_MAX];
    claw_automation_draft_preview_t preview;

    init_def(&def);
    def.tools_csv[0] = '\0';
    memset(&preview, 0, sizeof(preview));
    assert(claw_automation_render_draft(&def, instruction, 0, text, sizeof(text),
                                        &preview) == ESP_OK);
    assert(strstr(text, "default read-only allowlist"));
    assert(strstr(text, "[Instruction truncated:"));
    assert(is_utf8_boundary(instruction, preview.instruction_offset));
    assert(is_utf8_boundary(instruction,
                            preview.instruction_offset + preview.instruction_bytes));

    free(rebuilt);
    free(instruction);
}

static void test_approval_binding(void)
{
    char first[CLAW_AUTOMATION_DRAFT_APPROVAL_LEN];
    char second[CLAW_AUTOMATION_DRAFT_APPROVAL_LEN];

    claw_automation_draft_approval("{\"name\":\"task\"}", "instruction", "chat-1",
                                   first, sizeof(first));
    claw_automation_draft_approval("{\"name\":\"task\"}", "instruction", "chat-1",
                                   second, sizeof(second));
    assert(strlen(first) == CLAW_AUTOMATION_DRAFT_APPROVAL_LEN - 1);
    assert(strcmp(first, second) == 0);

    claw_automation_draft_approval("{\"name\":\"task\"}", "instruction", "chat-2",
                                   second, sizeof(second));
    assert(strcmp(first, second) != 0);
    claw_automation_draft_approval("{\"name\":\"task\"}", "instruction!", "chat-1",
                                   second, sizeof(second));
    assert(strcmp(first, second) != 0);
    claw_automation_draft_approval("{\"name\":\"task!\"}", "instruction", "chat-1",
                                   second, sizeof(second));
    assert(strcmp(first, second) != 0);
}

static void test_small_buffer_is_rejected(void)
{
    claw_automation_def_t def;
    char small[64];
    claw_automation_draft_preview_t preview;

    init_def(&def);
    memset(&preview, 0, sizeof(preview));
    assert(claw_automation_render_draft(&def, "text", 0, small, sizeof(small),
                                        &preview) == ESP_ERR_INVALID_SIZE);
}

int main(void)
{
    test_material_fields_and_truncation();
    test_utf8_excerpt_and_paging();
    test_approval_binding();
    test_small_buffer_is_rejected();
    puts("PASS draft preview: material fields first, explicit 16 KiB truncation, "
         "UTF-8-safe paging, approval digest and bounded-buffer rejection");
    return 0;
}
