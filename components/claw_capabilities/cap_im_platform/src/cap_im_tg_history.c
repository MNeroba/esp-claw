/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Answer actions keep only a bounded receipt. Their text stays in the existing
 * session history and is read in full only when the administrator acts on it.
 */
#include "cap_im_tg_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_agent_mgr.h"
#include "claw_memory.h"
#include "claw_session_mgr.h"
#include "claw_utils_string.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"

#define CAP_IM_TG_HISTORY_SLOTS 8
#define CAP_IM_TG_HISTORY_SCAN 8
#define CAP_IM_TG_HISTORY_PREVIEW 320

typedef struct {
    uint32_t request_id;
    uint32_t user_seq;
    uint32_t assistant_seq;
    uint32_t user_hash;
    uint32_t assistant_hash;
    uint32_t token;
    int64_t expires_ms;
    char session[CLAW_SESSION_PUBLIC_ID_SIZE];
} cap_im_tg_history_receipt_t;

static cap_im_tg_history_receipt_t s_receipts[CAP_IM_TG_HISTORY_SLOTS];
static portMUX_TYPE s_receipt_lock = portMUX_INITIALIZER_UNLOCKED;

static void *history_alloc(size_t size)
{
    void *result = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    return result ? result : malloc(size);
}

static uint32_t history_hash(const char *text)
{
    uint32_t hash = UINT32_C(2166136261);

    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        hash = (hash ^ *p) * UINT32_C(16777619);
    }
    return hash;
}

static uint32_t history_seq(const cJSON *message)
{
    const cJSON *seq = cJSON_GetObjectItem(message, "seq");

    if (!cJSON_IsNumber(seq) || seq->valuedouble < 1 ||
            seq->valuedouble > UINT32_MAX) return 0;
    uint32_t value = (uint32_t)seq->valuedouble;

    return seq->valuedouble == value ? value : 0;
}

static const char *history_text(const cJSON *message, const char *role)
{
    const char *actual_role = cJSON_GetStringValue(cJSON_GetObjectItem(message, "role"));
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(message, "text"));

    return actual_role && strcmp(actual_role, role) == 0 && text && text[0] ? text : NULL;
}

/* History pages own their string values. Transfer the selected string instead
 * of allocating a second full prompt/answer; release it with cJSON_free(). */
static char *history_take_text(cJSON *message)
{
    cJSON *value = cJSON_GetObjectItem(message, "text");

    if (!cJSON_IsString(value) || (value->type & cJSON_IsReference)) return NULL;
    char *text = value->valuestring;
    value->valuestring = NULL;
    return text;
}

static bool history_owned_session(const claw_session_info_t *info, const char *chat_id)
{
    const char *admin = cap_im_tg_admin_id();

    return info && admin && admin[0] && chat_id && strcmp(chat_id, admin) == 0 &&
           info->agent_id == 0 && strcmp(info->channel, "telegram") == 0 &&
           strcmp(info->chat_id, chat_id) == 0 && info->id[0] && info->session_id[0];
}

static esp_err_t history_current(const cap_im_tg_cmd_ctx_t *ctx, claw_session_info_t *info)
{
    char *session_id = history_alloc(CLAW_SESSION_MGR_ID_SIZE);

    if (!session_id) return ESP_ERR_NO_MEM;
    esp_err_t err = cap_im_tg_current_session(session_id, CLAW_SESSION_MGR_ID_SIZE);

    if (err == ESP_OK) err = claw_session_mgr_catalog_get_by_session_id(session_id, info);
    free(session_id);
    if (err == ESP_OK && !history_owned_session(info, ctx->chat_id)) err = ESP_ERR_NOT_FOUND;
    return err;
}

static esp_err_t history_resolve(const cap_im_tg_cmd_ctx_t *ctx,
                                 const cap_im_tg_history_receipt_t *receipt,
                                 claw_session_info_t *info)
{
    esp_err_t err = claw_session_mgr_catalog_get(receipt->session, info);

    if (err == ESP_OK && !history_owned_session(info, ctx->chat_id)) err = ESP_ERR_NOT_FOUND;
    return err;
}

/* A completion snapshot is synchronous with the core's persistence step. Do
 * not attach actions if persistence failed and the tail is an older answer. */
static esp_err_t history_capture(const claw_session_info_t *info,
                                 const char *expected_final,
                                 cap_im_tg_history_receipt_t *receipt)
{
    cJSON *page = NULL;
    esp_err_t err = claw_memory_read_session_messages(info->session_id, 0, 2, &page);

    if (err != ESP_OK) return err;
    cJSON *messages = cJSON_GetObjectItem(page, "messages");
    int count = cJSON_GetArraySize(messages);
    const cJSON *last = count ? cJSON_GetArrayItem(messages, count - 1) : NULL;
    const char *final = history_text(last, "assistant");

    if (!count || (expected_final && (!final || !history_seq(last) ||
                                     strcmp(final, expected_final) != 0))) {
        cJSON_Delete(page);
        return ESP_ERR_NOT_FOUND;
    }
    memset(receipt, 0, sizeof(*receipt));
    strlcpy(receipt->session, info->id, sizeof(receipt->session));
    if (final) {
        receipt->assistant_seq = history_seq(last);
        receipt->assistant_hash = history_hash(final);
    }

    for (unsigned pass = 0; pass < 2; pass++) {
        for (int i = count - 1; i >= 0; i--) {
            const cJSON *message = cJSON_GetArrayItem(messages, i);
            const char *text = history_text(message, "user");
            uint32_t seq = history_seq(message);

            if (text && seq && (!expected_final || seq < receipt->assistant_seq)) {
                receipt->user_seq = seq;
                receipt->user_hash = history_hash(text);
                cJSON_Delete(page);
                return ESP_OK;
            }
        }
        uint32_t oldest = history_seq(cJSON_GetArrayItem(messages, 0));

        cJSON_Delete(page);
        page = NULL;
        if (pass || oldest <= 1) break;
        err = claw_memory_read_session_messages(info->session_id, oldest - 1,
                                                CAP_IM_TG_HISTORY_SCAN, &page);
        if (err != ESP_OK) return err;
        messages = cJSON_GetObjectItem(page, "messages");
        count = cJSON_GetArraySize(messages);
    }
    return ESP_ERR_NOT_FOUND;
}

void cap_im_tg_history_completed(const claw_core_completion_summary_t *summary)
{
    cap_im_tg_history_receipt_t receipt;

    if (!cap_im_tg_ui_config().quick_actions || !summary || !summary->context_persisted ||
            !summary->request_id || !summary->session_id ||
            !summary->final_text || !summary->final_text[0]) return;
    claw_session_info_t *info = history_alloc(sizeof(*info));

    if (!info) return;
    bool captured = claw_session_mgr_catalog_get_by_session_id(summary->session_id, info) == ESP_OK &&
                    history_owned_session(info, cap_im_tg_admin_id()) &&
                    history_capture(info, summary->final_text, &receipt) == ESP_OK;
    free(info);
    if (!captured) return;
    receipt.request_id = summary->request_id;
    receipt.expires_ms = esp_timer_get_time() / 1000LL + CAP_IM_TG_MENU_TTL_MS;

    /* No allocation, I/O or transport while the cross-task receipt lock is held. */
    portENTER_CRITICAL(&s_receipt_lock);
    size_t chosen = 0;
    for (size_t i = 0; i < CAP_IM_TG_HISTORY_SLOTS; i++) {
        if (!s_receipts[i].request_id ||
                (s_receipts[i].request_id == receipt.request_id &&
                 strcmp(s_receipts[i].session, receipt.session) == 0)) {
            chosen = i;
            break;
        }
        if (s_receipts[i].expires_ms < s_receipts[chosen].expires_ms) chosen = i;
    }
    s_receipts[chosen] = receipt;
    portEXIT_CRITICAL(&s_receipt_lock);
}

esp_err_t cap_im_tg_history_action_token(uint32_t request_id,
                                        const char *session_id,
                                        char *token,
                                        size_t token_size)
{
    char public_id[CLAW_SESSION_PUBLIC_ID_SIZE];
    uint32_t value = 0;
    uint32_t candidate = esp_random();
    int64_t now = esp_timer_get_time() / 1000LL;

    if (!token || token_size < 9 || !request_id || !session_id) return ESP_ERR_INVALID_ARG;
    token[0] = '\0';
    claw_session_info_t *info = history_alloc(sizeof(*info));

    if (!info) return ESP_ERR_NO_MEM;
    esp_err_t err = claw_session_mgr_catalog_get_by_session_id(session_id, info);
    if (err == ESP_OK && !history_owned_session(info, cap_im_tg_admin_id())) err = ESP_ERR_NOT_FOUND;
    if (err == ESP_OK) strlcpy(public_id, info->id, sizeof(public_id));
    free(info);
    if (err != ESP_OK) return err;
    portENTER_CRITICAL(&s_receipt_lock);
    for (size_t i = 0; i < CAP_IM_TG_HISTORY_SLOTS; i++) {
        cap_im_tg_history_receipt_t *receipt = &s_receipts[i];

        if (receipt->request_id != request_id || receipt->expires_ms <= now ||
                strcmp(receipt->session, public_id) != 0) continue;
        if (!receipt->token) {
            /* Avoid reuse among the bounded live receipts, including zero. */
            bool duplicate;
            do {
                if (!candidate) candidate++;
                duplicate = false;
                for (size_t j = 0; j < CAP_IM_TG_HISTORY_SLOTS; j++) {
                    if (s_receipts[j].token == candidate) { candidate++; duplicate = true; break; }
                }
            } while (duplicate);
            receipt->token = candidate;
        }
        value = receipt->token;
        break;
    }
    portEXIT_CRITICAL(&s_receipt_lock);
    if (!value) return ESP_ERR_NOT_FOUND;
    snprintf(token, token_size, "%08" PRIx32, value);
    return ESP_OK;
}

static bool history_take(const char *token, cap_im_tg_history_receipt_t *out)
{
    uint32_t value = 0;

    if (!token || strlen(token) != 8) return false;
    for (const char *p = token; *p; p++) {
        unsigned digit = *p >= '0' && *p <= '9' ? (unsigned)(*p - '0')
                       : *p >= 'a' && *p <= 'f' ? (unsigned)(*p - 'a' + 10) : 16;
        if (digit > 15) return false;
        value = (value << 4) | digit;
    }
    if (!value) return false;
    bool found = false;
    int64_t now = esp_timer_get_time() / 1000LL;

    portENTER_CRITICAL(&s_receipt_lock);
    for (size_t i = 0; i < CAP_IM_TG_HISTORY_SLOTS; i++) {
        if (s_receipts[i].request_id && s_receipts[i].token == value &&
                s_receipts[i].expires_ms > now) {
            *out = s_receipts[i];
            memset(&s_receipts[i], 0, sizeof(s_receipts[i]));
            found = true;
            break;
        }
    }
    portEXIT_CRITICAL(&s_receipt_lock);
    return found;
}

static esp_err_t history_read_exact(const claw_session_info_t *info,
                                    uint32_t seq,
                                    const char *role,
                                    uint32_t hash,
                                    char **out_text)
{
    cJSON *page = NULL;
    *out_text = NULL;
    if (!seq) return ESP_ERR_NOT_FOUND;
    esp_err_t err = claw_memory_read_session_messages(info->session_id, seq, 1, &page);

    if (err != ESP_OK) return err;
    cJSON *message = cJSON_GetArrayItem(cJSON_GetObjectItem(page, "messages"), 0);
    const char *text = history_text(message, role);

    /* before >= total may return the current tail: verify the exact ordinal. */
    if (history_seq(message) != seq || !text || history_hash(text) != hash) err = ESP_ERR_NOT_FOUND;
    else {
        *out_text = history_take_text(message);
        if (!*out_text) err = ESP_ERR_INVALID_RESPONSE;
    }
    cJSON_Delete(page);
    return err;
}

static esp_err_t history_session_ready(const cap_im_tg_cmd_ctx_t *ctx,
                                       const claw_session_info_t *info)
{
    claw_core_handle_t core = claw_agent_mgr_get_root_core();

    if (!core) {
        (void)cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_NO_CORE));
        return ESP_ERR_INVALID_STATE;
    }
    if (strcmp(claw_core_session_state(core, info->session_id), "idle") != 0) {
        (void)cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_HISTORY_ACTION_BUSY));
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

static esp_err_t history_unavailable(const cap_im_tg_cmd_ctx_t *ctx, esp_err_t err)
{
    return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang,
                           err == ESP_ERR_NOT_FOUND ? CAP_IM_TG_STR_HISTORY_ACTION_EXPIRED : CAP_IM_TG_STR_HISTORY_FAILED));
}

static bool history_parse_confirmation(const char *args, cap_im_tg_history_receipt_t *receipt)
{
    int used = 0;

    memset(receipt, 0, sizeof(*receipt));
    if (!args || sscanf(args, "%32[0123456789abcdef]:%" SCNu32 ":%" SCNx32 "%n",
                        receipt->session, &receipt->user_seq, &receipt->user_hash, &used) != 3 ||
            args[used] || !receipt->user_seq || strlen(receipt->session) != 32) return false;
    return true;
}

static esp_err_t history_confirm_retry(const cap_im_tg_cmd_ctx_t *ctx,
                                        const claw_session_info_t *info,
                                        const cap_im_tg_history_receipt_t *receipt,
                                        const char *text)
{
    char args[96], token[16], data[32];
    cJSON *kb = cap_im_tg_kb_new();

    if (!kb) return ESP_ERR_NO_MEM;
    snprintf(args, sizeof(args), "%s:%" PRIu32 ":%08" PRIx32,
             receipt->session, receipt->user_seq, receipt->user_hash);
    esp_err_t err = cap_im_tg_confirm_create("retry", args, token, sizeof(token));
    if (err != ESP_OK) { cJSON_Delete(kb); return err; }
    snprintf(data, sizeof(data), "cfm:%s", token);
    err = cap_im_tg_kb_add(kb, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_BTN_CONFIRM), data);
    if (err == ESP_OK) err = cap_im_tg_kb_add(kb, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_BTN_CANCEL), "dlg:cancel");
    if (err != ESP_OK) { cJSON_Delete(kb); return err; }
    char *keyboard = cap_im_tg_kb_finish(kb);
    if (!keyboard) return ESP_ERR_NO_MEM;
    size_t preview_len = claw_utils_utf8_prefix_len(text, CAP_IM_TG_HISTORY_PREVIEW);
    size_t preview_size = preview_len + (text[preview_len] ? sizeof("…") : 1);
    char *preview = history_alloc(preview_size);
    if (!preview) { free(keyboard); return ESP_ERR_NO_MEM; }
    memcpy(preview, text, preview_len);
    strlcpy(preview + preview_len, text[preview_len] ? "…" : "", preview_size - preview_len);
    const char *title = info->title[0] ? info->title : info->alias;
    const char *format = cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_RETRY_BOUND_CONFIRM);
    size_t size = strlen(format) + strlen(title) + strlen(preview) + 1;
    char *message = history_alloc(size);
    if (!message) { free(preview); free(keyboard); return ESP_ERR_NO_MEM; }
    cap_im_tg_fmt(message, size, ctx->lang, CAP_IM_TG_STR_RETRY_BOUND_CONFIRM, title, preview);
    free(preview);
    /* The source may be an answer's keyboard; never replace the answer itself. */
    cap_im_tg_cmd_ctx_t menu = *ctx;
    menu.from_callback = false;
    menu.message_id = "";
    err = cap_im_tg_ui_open(&menu, CAP_IM_TG_UI_CONFIRM, message, keyboard);
    free(message);
    free(keyboard);
    return err;
}

esp_err_t cap_im_tg_history_retry(const cap_im_tg_cmd_ctx_t *ctx, const char *token)
{
    cap_im_tg_history_receipt_t receipt;
    char *text = NULL;
    esp_err_t err;

    if (!ctx || !ctx->chat_id) return ESP_ERR_INVALID_ARG;
    claw_session_info_t *info = history_alloc(sizeof(*info));

    if (!info) return history_unavailable(ctx, ESP_ERR_NO_MEM);
    if (token) {
        if (!history_take(token, &receipt)) {
            err = history_unavailable(ctx, ESP_ERR_NOT_FOUND);
            goto cleanup;
        }
        err = history_resolve(ctx, &receipt, info);
    } else if (ctx->confirmed) {
        if (!history_parse_confirmation(ctx->args, &receipt)) {
            err = history_unavailable(ctx, ESP_ERR_NOT_FOUND);
            goto cleanup;
        }
        err = history_resolve(ctx, &receipt, info);
    } else {
        err = history_current(ctx, info);
        if (err == ESP_OK) err = history_capture(info, NULL, &receipt);
        if (err == ESP_ERR_NOT_FOUND) {
            err = cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_RETRY_NONE));
            goto cleanup;
        }
    }
    if (err != ESP_OK) { err = history_unavailable(ctx, err); goto cleanup; }
    if (history_session_ready(ctx, info) != ESP_OK) { err = ESP_OK; goto cleanup; }
    err = history_read_exact(info, receipt.user_seq, "user", receipt.user_hash, &text);
    if (err != ESP_OK) { err = history_unavailable(ctx, err); goto cleanup; }
    if (!ctx->confirmed) {
        err = history_confirm_retry(ctx, info, &receipt, text);
        goto cleanup;
    }
    uint32_t generation = cap_im_tg_progress_begin_session(ctx->chat_id, info->session_id);
    err = cap_im_tg_publish_text_session(ctx->chat_id, ctx->user_id, "", text,
                                         info->session_id, info->id);
    if (err != ESP_OK) {
        cap_im_tg_progress_finish_generation(generation);
        err = cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_GENERIC));
        goto cleanup;
    }
    const char *title = info->title[0] ? info->title : info->alias;
    size_t size = strlen(cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_RETRY_BOUND_SENT)) + strlen(title) + 1;
    char *message = history_alloc(size);
    if (message) {
        cap_im_tg_fmt(message, size, ctx->lang, CAP_IM_TG_STR_RETRY_BOUND_SENT, title);
        err = ctx->from_callback ? cap_im_tg_ui_close(ctx, message) : cap_im_tg_reply(ctx, message);
        free(message);
    } /* The request was accepted even if its optional acknowledgement could not allocate. */
cleanup:
    cJSON_free(text);
    free(info);
    return err;
}

esp_err_t cap_im_tg_history_continue(const cap_im_tg_cmd_ctx_t *ctx, const char *token)
{
    cap_im_tg_history_receipt_t receipt;
    cJSON *page = NULL;

    if (!ctx || !ctx->chat_id) return ESP_ERR_INVALID_ARG;
    if (!history_take(token, &receipt)) return history_unavailable(ctx, ESP_ERR_NOT_FOUND);
    claw_session_info_t *info = history_alloc(sizeof(*info));

    if (!info) return history_unavailable(ctx, ESP_ERR_NO_MEM);
    esp_err_t err = history_resolve(ctx, &receipt, info);
    if (err != ESP_OK) { err = history_unavailable(ctx, err); goto cleanup; }
    if (history_session_ready(ctx, info) != ESP_OK) { err = ESP_OK; goto cleanup; }
    err = claw_memory_read_session_messages(info->session_id, 0, 1, &page);
    if (err != ESP_OK) { err = history_unavailable(ctx, err); goto cleanup; }
    const cJSON *last = cJSON_GetArrayItem(cJSON_GetObjectItem(page, "messages"), 0);
    const char *text = history_text(last, "assistant");
    bool unchanged = text && history_seq(last) == receipt.assistant_seq &&
                     history_hash(text) == receipt.assistant_hash;
    if (!unchanged) { err = cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_HISTORY_ACTION_STALE)); goto cleanup; }
    cJSON_Delete(page);
    page = NULL;
    uint32_t generation = cap_im_tg_progress_begin_session(ctx->chat_id, info->session_id);
    err = cap_im_tg_publish_text_session(ctx->chat_id, ctx->user_id, "", "Continue",
                                         info->session_id, info->id);
    if (err != ESP_OK) {
        cap_im_tg_progress_finish_generation(generation);
        err = cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_GENERIC));
    }
cleanup:
    cJSON_Delete(page);
    free(info);
    return err;
}

esp_err_t cap_im_tg_cmd_resend(const cap_im_tg_cmd_ctx_t *ctx)
{
    cJSON *page = NULL;
    char *text = NULL;

    if (!ctx || !ctx->chat_id) return ESP_ERR_INVALID_ARG;
    claw_session_info_t *info = history_alloc(sizeof(*info));

    if (!info) return history_unavailable(ctx, ESP_ERR_NO_MEM);
    esp_err_t err = history_current(ctx, info);
    if (err != ESP_OK) { err = history_unavailable(ctx, err); goto cleanup; }
    if (history_session_ready(ctx, info) != ESP_OK) { err = ESP_OK; goto cleanup; }
    /* Read just the latest answer when possible; a failed later request may
     * leave user messages at the tail, so allow one small backwards page. */
    err = claw_memory_read_session_messages(info->session_id, 0, 1, &page);
    for (unsigned pass = 0; err == ESP_OK && pass < 2; pass++) {
        cJSON *messages = cJSON_GetObjectItem(page, "messages");
        int count = cJSON_GetArraySize(messages);
        for (int i = count - 1; i >= 0; i--) {
            cJSON *message = cJSON_GetArrayItem(messages, i);
            const char *saved = history_text(message, "assistant");
            if (!saved) continue;
            text = history_take_text(message);
            if (!text) err = ESP_ERR_INVALID_RESPONSE;
            break;
        }
        uint32_t oldest = history_seq(cJSON_GetArrayItem(messages, 0));
        cJSON_Delete(page);
        page = NULL;
        if (text || err != ESP_OK || pass || oldest <= 1) break;
        err = claw_memory_read_session_messages(info->session_id, oldest - 1,
                                                CAP_IM_TG_HISTORY_SCAN, &page);
    }
    if (err != ESP_OK) { err = history_unavailable(ctx, err); goto cleanup; }
    if (!text) { err = cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_RESEND_NONE)); goto cleanup; }
    (void)claw_session_mgr_set_delivery(info->session_id, "pending");
    err = cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_RESEND_HEADER));
    if (err == ESP_OK) err = cap_im_tg_send_answer(ctx->chat_id, text, false);
    (void)claw_session_mgr_set_delivery(info->session_id, err == ESP_OK ? "submitted" : "failed");
    if (err != ESP_OK) (void)cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_RESEND_FAILED));
cleanup:
    cJSON_Delete(page);
    cJSON_free(text);
    free(info);
    return err;
}
