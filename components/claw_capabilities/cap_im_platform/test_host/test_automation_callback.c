/* Host tests for the Automation draft Telegram callback decisions.
 * The production callback and its argument parsers are extracted verbatim;
 * delivery, localization and Automation Manager boundaries are scripted. */
#define _GNU_SOURCE
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int esp_err_t;
enum {
    ESP_OK = 0,
    ESP_FAIL = -1,
    ESP_ERR_NO_MEM = 1,
    ESP_ERR_INVALID_SIZE,
    ESP_ERR_INVALID_ARG,
    ESP_ERR_INVALID_RESPONSE,
    ESP_ERR_INVALID_STATE,
    ESP_ERR_NOT_FOUND,
    ESP_ERR_TIMEOUT,
};

#define CLAW_AUTOMATION_ID_LEN 40
#define CAP_IM_TG_AUTO_DRAFT_ID_MAX 40
#define CLAW_AUTOMATION_INSTRUCTION_MAX (16 * 1024)
#define CLAW_AUTOMATION_DRAFT_APPROVAL_LEN 17
#define ESP_LOGW(...) ((void)0)

typedef enum {
    CAP_IM_TG_LANG_EN = 0,
    CAP_IM_TG_LANG_RU,
} cap_im_tg_lang_t;

typedef enum {
    CAP_IM_TG_STR_AUTO_CANCELLED = 0,
    CAP_IM_TG_STR_AUTO_CREATE_FAILED,
    CAP_IM_TG_STR_AUTO_CONFIRM_EXPIRED,
    CAP_IM_TG_STR_AUTO_CONFIRM_MISMATCH,
    CAP_IM_TG_STR_AUTO_CANCEL_FAILED,
    CAP_IM_TG_STR_AUTO_CREATED,
    CAP_IM_TG_STR_AUTO_CREATED_HINT,
    CAP_IM_TG_STR_AUTO_DRAFT_LOAD_FAILED,
    CAP_IM_TG_STR_COUNT,
} cap_im_tg_i18n_id_t;

typedef struct {
    const char *chat_id;
    const char *message_id;
    cap_im_tg_lang_t lang;
    bool from_callback;
} cap_im_tg_cmd_ctx_t;

static const char *s_names[CAP_IM_TG_STR_COUNT] = {
    [CAP_IM_TG_STR_AUTO_CANCELLED] = "AUTO_CANCELLED",
    [CAP_IM_TG_STR_AUTO_CREATE_FAILED] = "AUTO_CREATE_FAILED:%s",
    [CAP_IM_TG_STR_AUTO_CONFIRM_EXPIRED] = "AUTO_CONFIRM_EXPIRED",
    [CAP_IM_TG_STR_AUTO_CONFIRM_MISMATCH] = "AUTO_CONFIRM_MISMATCH",
    [CAP_IM_TG_STR_AUTO_CANCEL_FAILED] = "AUTO_CANCEL_FAILED:%s",
    [CAP_IM_TG_STR_AUTO_CREATED] = "AUTO_CREATED:%s",
    [CAP_IM_TG_STR_AUTO_CREATED_HINT] = "HINT",
    [CAP_IM_TG_STR_AUTO_DRAFT_LOAD_FAILED] = "AUTO_DRAFT_LOAD_FAILED:%s",
};

static char s_close_text[512];
static int s_close_calls;
static esp_err_t s_confirm_error;
static esp_err_t s_discard_error;
static int s_confirm_calls;
static int s_discard_calls;
static char s_seen_draft[64];

static const char *cap_im_tg_tr(cap_im_tg_lang_t lang, cap_im_tg_i18n_id_t id)
{
    (void)lang;
    return (unsigned)id < CAP_IM_TG_STR_COUNT ? s_names[id] : "";
}

static esp_err_t cap_im_tg_fmt(char *buf, size_t size, cap_im_tg_lang_t lang,
                               cap_im_tg_i18n_id_t id, ...)
{
    va_list args;
    int written;

    va_start(args, id);
    written = vsnprintf(buf, size, cap_im_tg_tr(lang, id), args);
    va_end(args);
    return written >= 0 && (size_t)written < size ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

static esp_err_t cap_im_tg_ui_close(const cap_im_tg_cmd_ctx_t *ctx,
                                    const char *final_text)
{
    (void)ctx;
    s_close_calls++;
    snprintf(s_close_text, sizeof(s_close_text), "%s", final_text ? final_text : "");
    return ESP_OK;
}

static esp_err_t claw_automation_confirm_draft_bound(const char *draft_id,
                                                     const char *owner,
                                                     const char *approval,
                                                     char *out_id,
                                                     size_t out_id_size)
{
    (void)owner;
    (void)approval;
    s_confirm_calls++;
    snprintf(s_seen_draft, sizeof(s_seen_draft), "%s", draft_id);
    if (s_confirm_error == ESP_OK) {
        snprintf(out_id, out_id_size, "%s", "auto_1");
    }
    return s_confirm_error;
}

static esp_err_t claw_automation_discard_draft(const char *draft_id,
                                               const char *owner)
{
    (void)owner;
    s_discard_calls++;
    snprintf(s_seen_draft, sizeof(s_seen_draft), "%s", draft_id);
    return s_discard_error;
}

static void cap_im_tg_automation_page(const cap_im_tg_cmd_ctx_t *ctx,
                                      const char *draft_id,
                                      size_t instruction_offset)
{
    (void)ctx;
    (void)draft_id;
    (void)instruction_offset;
}

static const char *esp_err_to_name(esp_err_t err)
{
    (void)err;
    return "EIO";
}

#include "automation_cb.inc"

static void reset(void)
{
    s_close_text[0] = '\0';
    s_close_calls = 0;
    s_confirm_error = ESP_OK;
    s_discard_error = ESP_OK;
    s_confirm_calls = 0;
    s_discard_calls = 0;
    s_seen_draft[0] = '\0';
}

static void test_cancel_results(void)
{
    const struct {
        esp_err_t err;
        const char *expected;
        const char *forbidden;
    } cases[] = {
        { ESP_OK, "AUTO_CANCELLED", "AUTO_CANCEL_FAILED" },
        { ESP_ERR_TIMEOUT, "AUTO_CONFIRM_EXPIRED", "AUTO_CANCELLED" },
        { ESP_ERR_NOT_FOUND, "AUTO_CONFIRM_EXPIRED", "AUTO_CANCELLED" },
        { ESP_ERR_INVALID_STATE, "AUTO_CONFIRM_MISMATCH", "AUTO_CANCELLED" },
        { ESP_ERR_NO_MEM, "AUTO_CANCEL_FAILED:EIO", "AUTO_CANCELLED" },
        { ESP_FAIL, "AUTO_CANCEL_FAILED:EIO", "AUTO_CANCELLED" },
    };
    cap_im_tg_cmd_ctx_t ctx = {
        .chat_id = "12345",
        .message_id = "99",
        .lang = CAP_IM_TG_LANG_EN,
        .from_callback = true,
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        reset();
        s_discard_error = cases[i].err;
        cap_im_tg_cmd_automation_callback(&ctx, "no", "dr_123");
        assert(s_discard_calls == 1);
        assert(!strcmp(s_seen_draft, "dr_123"));
        assert(strstr(s_close_text, cases[i].expected));
        assert(!strstr(s_close_text, cases[i].forbidden));
    }
}

static void test_confirm_results(void)
{
    const struct {
        esp_err_t err;
        const char *expected;
        const char *forbidden;
    } cases[] = {
        { ESP_OK, "AUTO_CREATED:auto_1", "AUTO_CANCEL_FAILED" },
        { ESP_ERR_TIMEOUT, "AUTO_CONFIRM_EXPIRED", "AUTO_CREATED" },
        { ESP_ERR_NOT_FOUND, "AUTO_CONFIRM_EXPIRED", "AUTO_CREATED" },
        { ESP_ERR_INVALID_STATE, "AUTO_CONFIRM_MISMATCH", "AUTO_CREATED" },
        { ESP_ERR_INVALID_RESPONSE, "AUTO_CONFIRM_MISMATCH", "AUTO_CREATED" },
        { ESP_ERR_NO_MEM, "AUTO_CREATE_FAILED:EIO", "AUTO_CREATED" },
    };
    cap_im_tg_cmd_ctx_t ctx = {
        .chat_id = "12345",
        .message_id = "99",
        .lang = CAP_IM_TG_LANG_EN,
        .from_callback = true,
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        reset();
        s_confirm_error = cases[i].err;
        cap_im_tg_cmd_automation_callback(&ctx, "ok", "dr_123:0123456789abcdef");
        assert(s_confirm_calls == 1);
        assert(!strcmp(s_seen_draft, "dr_123"));
        assert(strstr(s_close_text, cases[i].expected));
        assert(!strstr(s_close_text, cases[i].forbidden));
    }

    /* A missing approval payload is rejected before the Automation Manager. */
    reset();
    cap_im_tg_cmd_automation_callback(&ctx, "ok", "dr_123:");
    assert(s_confirm_calls == 0);
    assert(strstr(s_close_text, "AUTO_CREATED") == NULL);
    assert(strstr(s_close_text, "AUTO_CONFIRM_MISMATCH"));
}

static void test_page_offset_validation(void)
{
    cap_im_tg_cmd_ctx_t ctx = {
        .chat_id = "12345",
        .message_id = "99",
        .lang = CAP_IM_TG_LANG_EN,
        .from_callback = true,
    };

    reset();
    cap_im_tg_cmd_automation_callback(&ctx, "pg", "dr_123:0");
    assert(!strcmp(s_close_text, ""));

    reset();
    cap_im_tg_cmd_automation_callback(&ctx, "pg", "dr_123:-1");
    assert(strstr(s_close_text, "AUTO_CONFIRM_MISMATCH"));

    reset();
    cap_im_tg_cmd_automation_callback(&ctx, "pg", "dr_123:999999999999999999999");
    assert(strstr(s_close_text, "AUTO_CONFIRM_MISMATCH"));
}

int main(void)
{
    test_cancel_results();
    test_confirm_results();
    test_page_offset_validation();
    puts("PASS Telegram automation callback: honest cancel/discard results, "
         "expired/mismatch mapping, approval-carrying confirm and page-offset validation");
    return 0;
}
