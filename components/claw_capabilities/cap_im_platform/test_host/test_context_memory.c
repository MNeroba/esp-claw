/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "cap_im_tg_internal.h"
#include "claw_memory.h"

enum allocation_kind { BODY, JSON };
typedef struct {
    void *pointer;
    size_t size;
    enum allocation_kind kind;
} allocation_t;
static allocation_t allocations[2048];
static size_t live_bytes[2], live_count[2], body_attempts, body_requested[8];
static int fail_body_at = -1;

typedef struct {
    char *text;
    char *notice;
    char filename[96];
    char caption[128];
    unsigned documents, replies, closes, page_reads;
    size_t live_body_at_send, body_count_at_send, live_json_at_send;
    size_t requested[8], attempts;
    esp_err_t result;
} capture_t;
static capture_t *capture;
static const char *history_page;
static esp_err_t page_result, send_result, close_result;
static bool omit_page, omit_commands;

static void *allocate(size_t size, enum allocation_kind kind)
{
    if (kind == BODY) {
        assert(body_attempts < sizeof(body_requested) / sizeof(body_requested[0]));
        body_requested[body_attempts] = size;
        if ((int)body_attempts++ == fail_body_at) return NULL;
    }
    void *pointer = malloc(size);
    assert(pointer);
    for (size_t i = 0; i < sizeof(allocations) / sizeof(allocations[0]); ++i) {
        if (!allocations[i].pointer) {
            allocations[i] = (allocation_t){pointer, size, kind};
            live_bytes[kind] += size;
            live_count[kind]++;
            return pointer;
        }
    }
    abort();
}

static void tracked_free(void *pointer)
{
    if (!pointer) return;
    for (size_t i = 0; i < sizeof(allocations) / sizeof(allocations[0]); ++i) {
        if (allocations[i].pointer == pointer) {
            live_bytes[allocations[i].kind] -= allocations[i].size;
            live_count[allocations[i].kind]--;
            allocations[i].pointer = NULL;
            free(pointer);
            return;
        }
    }
    assert(!"Free of an untracked or already freed allocation");
}

static void *body_malloc(size_t size) { return allocate(size, BODY); }
static void *json_malloc(size_t size) { return allocate(size, JSON); }
static void *body_calloc(size_t count, size_t size)
{
    assert(!size || count <= SIZE_MAX / size);
    void *pointer = body_malloc(count * size);
    if (pointer) memset(pointer, 0, count * size);
    return pointer;
}

static void record_send(const char *text)
{
    assert(!capture->text);
    capture->text = strdup(text);
    assert(capture->text);
    capture->live_body_at_send = live_bytes[BODY];
    capture->body_count_at_send = live_count[BODY];
    capture->live_json_at_send = live_bytes[JSON];
}

esp_err_t claw_memory_read_session_messages(const char *session_id, size_t offset,
                                           size_t limit, cJSON **page)
{
    assert(strcmp(session_id, "test-session") == 0 && offset == 0 && limit == 50);
    capture->page_reads++;
    *page = omit_page ? NULL : cJSON_Parse(history_page);
    if (!omit_page) assert(*page);
    return page_result;
}

void cap_im_tg_format_clock(int64_t timestamp, char *out, size_t size)
{
    (void)timestamp;
    strlcpy(out, "09.12.2026 12:00", size);
}

esp_err_t cap_im_tg_api_send_text_document(const char *chat_id, const char *filename,
                                         const char *text, const char *caption)
{
    assert(strcmp(chat_id, "42") == 0);
    capture->documents++;
    strlcpy(capture->filename, filename, sizeof(capture->filename));
    strlcpy(capture->caption, caption, sizeof(capture->caption));
    record_send(text);
    return send_result;
}

esp_err_t cap_im_tg_ui_close(const cap_im_tg_cmd_ctx_t *ctx, const char *notice)
{
    assert(ctx && strcmp(ctx->chat_id, "42") == 0);
    capture->closes++;
    if (notice) {
        assert(!capture->notice);
        capture->notice = strdup(notice);
        assert(capture->notice);
    }
    return close_result;
}

esp_err_t cap_im_tg_reply(const cap_im_tg_cmd_ctx_t *ctx, const char *text)
{
    assert(ctx && strcmp(ctx->chat_id, "42") == 0);
    capture->replies++;
    record_send(text);
    return send_result;
}

const char *cap_im_tg_trim(const char *text)
{
    if (!text) return "";
    while (isspace((unsigned char)*text)) text++;
    return text;
}

static const cap_im_tg_command_t commands[] = {
    {.id = "help", .category = CAP_IM_TG_CMD_CAT_CORE,
     .desc_en = "Show commands", .desc_ru = "Показать команды",
     .args_hint_en = "[category]", .args_hint_ru = "[категория]"},
    {.id = "status", .category = CAP_IM_TG_CMD_CAT_CORE,
     .desc_en = "Show status", .desc_ru = "Показать состояние", .requirements = 1},
    {.id = "remember", .category = CAP_IM_TG_CMD_CAT_MEMORY,
     .desc_en = "Remember a fact", .desc_ru = "Запомнить факт"},
    {.id = "files", .category = CAP_IM_TG_CMD_CAT_FILES,
     .desc_en = "Browse files", .desc_ru = "Открыть файлы",
     .args_hint_en = "[path]", .args_hint_ru = "[путь]"},
};

size_t cap_im_tg_command_count(void)
{
    return omit_commands ? 0 : sizeof(commands) / sizeof(commands[0]) + 1;
}

const cap_im_tg_command_t *cap_im_tg_command_at(size_t index)
{
    return index < sizeof(commands) / sizeof(commands[0]) ? &commands[index] : NULL;
}

bool cap_im_tg_command_available(const cap_im_tg_command_t *command)
{
    return command->requirements == 0;
}

/* Only the allocations in the extracted handlers are intercepted. The cJSON
 * translation unit uses its real hook API; its tree allocations share the
 * ledger but remain a distinct class. Output capture allocations are host-only. */
#define malloc body_malloc
#define calloc body_calloc
#define free tracked_free
#include "context_memory_helpers.inc"
#define cap_im_tg_export_sanitize baseline_export_sanitize
#define cap_im_tg_export_markdown baseline_export_markdown
#define cap_im_tg_append baseline_append
#define cap_im_tg_cmd_help baseline_help
#include "fixtures/context_memory_7ae79bc.inc"
#undef cap_im_tg_export_sanitize
#undef cap_im_tg_export_markdown
#undef cap_im_tg_append
#undef cap_im_tg_cmd_help
#undef malloc
#undef calloc
#undef free

static void reset_case(void)
{
    assert(live_bytes[BODY] == 0 && live_bytes[JSON] == 0);
    assert(live_count[BODY] == 0 && live_count[JSON] == 0);
    history_page = "{\"messages\":[]}";
    page_result = send_result = close_result = ESP_OK;
    omit_page = omit_commands = false;
    fail_body_at = -1;
}

static capture_t run(bool baseline, bool help, cap_im_tg_lang_t lang,
                     const char *args, const char *alias)
{
    capture_t result = {0};
    cap_im_tg_cmd_ctx_t ctx = {.chat_id = "42", .user_id = "42", .message_id = "1",
                             .args = args, .lang = lang};
    assert(live_count[BODY] == 0 && live_count[JSON] == 0);
    memset(body_requested, 0, sizeof(body_requested));
    body_attempts = 0;
    capture = &result;
    result.result = help ? (baseline ? baseline_help(&ctx) : cap_im_tg_cmd_help(&ctx))
        : (baseline ? baseline_export_markdown(&ctx, "test-session", alias)
                    : cap_im_tg_export_markdown(&ctx, "test-session", alias));
    result.attempts = body_attempts;
    memcpy(result.requested, body_requested, sizeof(body_requested));
    assert(live_bytes[BODY] == 0 && live_bytes[JSON] == 0);
    assert(live_count[BODY] == 0 && live_count[JSON] == 0);
    capture = NULL;
    return result;
}

static void same_text(const char *a, const char *b)
{
    assert((a == NULL) == (b == NULL));
    if (a) assert(strcmp(a, b) == 0);
}

static void compare(const capture_t *before, const capture_t *after)
{
    assert(before->result == after->result);
    assert(before->documents == after->documents && before->replies == after->replies);
    assert(before->closes == after->closes && before->page_reads == after->page_reads);
    same_text(before->text, after->text);
    same_text(before->notice, after->notice);
    assert(strcmp(before->filename, after->filename) == 0);
    assert(strcmp(before->caption, after->caption) == 0);
    assert(after->live_json_at_send == 0);
}

static void release_capture(capture_t *result)
{
    free(result->text);
    free(result->notice);
}

static size_t compare_export(cap_im_tg_lang_t lang, const char *alias)
{
    capture_t before = run(true, false, lang, "", alias);
    capture_t after = run(false, false, lang, "", alias);
    compare(&before, &after);
    if (after.documents) {
        assert(before.attempts == 1 && before.requested[0] == CAP_IM_TG_EXPORT_MAX);
        assert(after.attempts == 1 && after.requested[0] == strlen(after.text) + 1);
        assert(after.requested[0] <= CAP_IM_TG_EXPORT_MAX);
        assert(after.live_body_at_send == after.requested[0]);
        assert(after.body_count_at_send == 1);
    }
    size_t size = after.text ? strlen(after.text) : 0;
    release_capture(&before);
    release_capture(&after);
    return size;
}

static char *long_page(size_t text_bytes, bool unicode)
{
    /* A large JSON fixture is constructed outside the allocation ledger. */
    const char prefix[] = "{\"messages\":[{\"role\":\"user\",\"text\":\"";
    const char suffix[] = "\"}]}";
    char *page = malloc(sizeof(prefix) + text_bytes + sizeof(suffix));
    assert(page);
    size_t offset = sizeof(prefix) - 1;
    memcpy(page, prefix, offset);
    if (unicode) {
        const char text[] = "Рига🙂";
        for (size_t i = 0; i < text_bytes; i++) page[offset + i] = text[i % (sizeof(text) - 1)];
    } else {
        memset(page + offset, 'x', text_bytes);
    }
    memcpy(page + offset + text_bytes, suffix, sizeof(suffix));
    return page;
}

static void test_export(void)
{
    static const char mixed_page[] =
        "{\"messages\":[{\"role\":\"user\",\"text\":\"Рига — 09.12.2026 🙂\\n**проверка**\"},"
        "{\"role\":\"tool\",\"text\":\"A\\nB\"},{\"text\":\"No role\"},{\"role\":7,\"text\":\"Last\"}]}";
    static const char *const pages[] = {
        "{}", "{\"messages\":null}", "{\"messages\":{}}", "{\"messages\":[]}",
        "{\"messages\":[{},null,{\"text\":null},{\"text\":3}]}",
        "{\"messages\":[{\"role\":\"user\",\"text\":\"\"}]}",
        "{\"messages\":[{\"role\":\"user\",\"text\":\"Hi\"},{\"role\":\"assistant\",\"text\":\"Hello\"}]}",
        mixed_page,
    };
    for (int lang = CAP_IM_TG_LANG_EN; lang <= CAP_IM_TG_LANG_RU; lang++) {
        for (size_t i = 0; i < sizeof(pages) / sizeof(pages[0]); i++) {
            reset_case(); history_page = pages[i];
            size_t bytes = compare_export(lang, i % 2 ? "Только русский🙂" : "My-session_42/unsafe?");
            if (i == 6) printf("export %s short document: %zu bytes allocated instead of %u\n",
                               lang == CAP_IM_TG_LANG_RU ? "RU" : "EN", bytes + 1, CAP_IM_TG_EXPORT_MAX);
        }
        reset_case();
        char *empty = long_page(0, false); history_page = empty;
        size_t overhead = compare_export(lang, "edge");
        free(empty);
        const size_t content_sizes[] = {CAP_IM_TG_EXPORT_MAX - overhead - 2,
                                      CAP_IM_TG_EXPORT_MAX - overhead - 1,
                                      CAP_IM_TG_EXPORT_MAX - overhead,
                                      CAP_IM_TG_EXPORT_MAX * 2U};
        for (size_t i = 0; i < sizeof(content_sizes) / sizeof(content_sizes[0]); i++) {
            reset_case();
            char *large = long_page(content_sizes[i], false); history_page = large;
            size_t bytes = compare_export(lang, "edge");
            assert(bytes == (i == 0 ? CAP_IM_TG_EXPORT_MAX - 2U : CAP_IM_TG_EXPORT_MAX - 1U));
            free(large);
        }
        reset_case();
        char *unicode = long_page(30000U * (sizeof("Рига🙂") - 1), true);
        history_page = unicode;
        assert(compare_export(lang, "unicode") == CAP_IM_TG_EXPORT_MAX - 1U);
        free(unicode);
        for (int mode = 0; mode < 6; mode++) {
            reset_case(); history_page = pages[6];
            if (mode == 0) page_result = ESP_FAIL;
            if (mode == 1) omit_page = true;
            if (mode == 2) { omit_page = true; page_result = ESP_ERR_NO_MEM; }
            if (mode == 3) fail_body_at = 0;
            if (mode == 4) send_result = ESP_FAIL;
            if (mode == 5) close_result = ESP_FAIL;
            compare_export(lang, "errors");
        }
    }
    assert(cap_im_tg_export_add_size(0, SIZE_MAX) == CAP_IM_TG_EXPORT_MAX);
    assert(cap_im_tg_export_add_size(CAP_IM_TG_EXPORT_MAX - 1U, SIZE_MAX) == CAP_IM_TG_EXPORT_MAX);
    assert(cap_im_tg_export_add_size(CAP_IM_TG_EXPORT_MAX, 0) == CAP_IM_TG_EXPORT_MAX);
    assert(cap_im_tg_export_add_size(7, 9) == 16);
}

static void compare_help(cap_im_tg_lang_t lang, const char *args)
{
    capture_t before = run(true, true, lang, args, "");
    capture_t after = run(false, true, lang, args, "");
    compare(&before, &after);
    assert(before.attempts == after.attempts);
    assert(memcmp(before.requested, after.requested, sizeof(before.requested)) == 0);
    if (after.replies && after.attempts == 3) {
        assert(before.body_count_at_send == 3 && after.body_count_at_send == 1);
        assert(before.live_body_at_send - after.live_body_at_send == 12544);
        assert(after.live_body_at_send == after.requested[2]);
    } else if (after.replies) {
        assert(before.live_body_at_send == 0 && after.live_body_at_send == 0);
    }
    release_capture(&before);
    release_capture(&after);
}

static void test_help(void)
{
    const char *const filters[] = {"", "all", "ALL", "core", "memory", "files", "missing"};
    for (int lang = CAP_IM_TG_LANG_EN; lang <= CAP_IM_TG_LANG_RU; lang++) {
        for (size_t i = 0; i < sizeof(filters) / sizeof(filters[0]); i++) {
            reset_case(); compare_help(lang, filters[i]);
        }
        reset_case();
        compare_help(lang, cap_im_tg_category_name(CAP_IM_TG_CMD_CAT_CORE, lang));
        reset_case(); omit_commands = true; compare_help(lang, "");
        reset_case(); send_result = ESP_FAIL; compare_help(lang, "");
        for (int fail = 0; fail < 3; fail++) {
            reset_case(); fail_body_at = fail; compare_help(lang, "");
        }
    }
    puts("help RU/EN parity: 12544 temporary bytes released before send; allocation failures balanced");
}

int main(void)
{
    cJSON_Hooks hooks = {.malloc_fn = json_malloc, .free_fn = tracked_free};
    cJSON_InitHooks(&hooks);
    test_export();
    test_help();
    reset_case();
    cJSON_InitHooks(NULL);
    puts("Telegram context/help memory contracts: PASS");
    return 0;
}
