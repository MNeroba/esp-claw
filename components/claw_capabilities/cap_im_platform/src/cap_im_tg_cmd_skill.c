/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Skill commands: /skills, /skill and the underscore variants that make each
 * action reachable from the native Telegram command menu.
 *
 * Drafts are still created by the agent through skill_creator; this module
 * keeps the administrator-approved publication path and never overwrites an
 * existing skill.
 */
#include "cap_im_tg_internal.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "cap_skill_mgr.h"
#include "claw_paths.h"
#include "claw_skill.h"
#include "esp_log.h"

static const char *TAG = "cap_im_tg_skill";

#define CAP_IM_TG_SKILL_PATH_SIZE  512
#define CAP_IM_TG_SKILL_MAX_BYTES  (32 * 1024)
#define CAP_IM_TG_SKILL_DOC_TEXT   3500
#define CAP_IM_TG_SKILLS_MAX       24

typedef struct {
    char *buf;
    size_t size;
    size_t used;
    size_t count;
} cap_im_tg_skills_text_t;

static esp_err_t cap_im_tg_skills_collect(const claw_skill_catalog_entry_t *entry,
                                          void *user_ctx)
{
    cap_im_tg_skills_text_t *out = user_ctx;
    char line[192];

    if (!entry || !entry->id || !out) {
        return ESP_OK;
    }
    snprintf(line, sizeof(line), "\n• %s — %s", entry->id,
             entry->summary ? entry->summary : "");
    if (out->used + strlen(line) + 8 < out->size) {
        snprintf(out->buf + out->used, out->size - out->used, "%s", line);
        out->used = strlen(out->buf);
    }
    out->count++;
    return ESP_OK;
}

esp_err_t cap_im_tg_cmd_skills(const cap_im_tg_cmd_ctx_t *ctx)
{
    char *text = calloc(1, CAP_IM_TG_SKILLS_MAX * 224 + 256);
    cap_im_tg_skills_text_t collect = {0};

    if (!text) {
        return ESP_ERR_NO_MEM;
    }
    collect.buf = text;
    collect.size = CAP_IM_TG_SKILLS_MAX * 224 + 256;
    esp_err_t err = claw_skill_foreach_catalog_entry(cap_im_tg_skills_collect, &collect);

    if (err != ESP_OK) {
        free(text);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILLS_FAILED));
    }
    if (collect.count == 0) {
        free(text);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILLS_EMPTY));
    }
    /* Replace the leading per-item marker with a clean bullet list header. */
    char header[96];

    cap_im_tg_fmt(header, sizeof(header), ctx->lang, CAP_IM_TG_STR_SKILLS_TITLE, (int)collect.count);
    char *document = calloc(1, strlen(text) + 160);

    if (!document) {
        free(text);
        return ESP_ERR_NO_MEM;
    }
    snprintf(document, strlen(text) + 160, "%s%s", header, text);
    err = cap_im_tg_reply(ctx, document);
    free(document);
    free(text);
    return err;
}

static esp_err_t cap_im_tg_skill_draft_dir(const char *skill_id,
                                           char *out,
                                           size_t size)
{
    char root[CAP_IM_TG_SKILL_PATH_SIZE];

    if (!skill_id || !claw_skill_id_is_valid(skill_id) || !out || size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (claw_paths_join(CLAW_PATH_DATA, "skill-drafts", root, sizeof(root)) != ESP_OK) {
        return ESP_FAIL;
    }
    int written = snprintf(out, size, "%s/%s", root, skill_id);

    return written >= 0 && (size_t)written < size ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

static esp_err_t cap_im_tg_skill_validate_draft(const char *draft_dir)
{
    DIR *dir = opendir(draft_dir);
    struct dirent *entry;
    bool saw_skill_md = false;
    esp_err_t err = ESP_OK;

    if (!dir) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    while ((entry = readdir(dir)) != NULL) {
        char file_path[CAP_IM_TG_SKILL_PATH_SIZE];
        struct stat st = {0};
        int written;

        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        if (strcmp(entry->d_name, "SKILL.md") != 0 || saw_skill_md) {
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        written = snprintf(file_path, sizeof(file_path), "%s/SKILL.md", draft_dir);
        if (written < 0 || (size_t)written >= sizeof(file_path) ||
                stat(file_path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
                (size_t)st.st_size > CAP_IM_TG_SKILL_MAX_BYTES) {
            err = ESP_ERR_INVALID_SIZE;
            break;
        }
        saw_skill_md = true;
    }
    closedir(dir);
    return err != ESP_OK ? err : (saw_skill_md ? ESP_OK : ESP_ERR_NOT_FOUND);
}

static esp_err_t cap_im_tg_skill_ensure_dir(const char *path)
{
    struct stat st = {0};

    if (!path || !path[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    if (mkdir(path, 0775) == 0) {
        return ESP_OK;
    }
    if (errno != EEXIST || stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

typedef struct {
    const char *skill_id;
    bool found;
} cap_im_tg_skill_lookup_t;

static esp_err_t cap_im_tg_skill_find_cb(const claw_skill_catalog_entry_t *entry,
                                         void *user_ctx)
{
    cap_im_tg_skill_lookup_t *lookup = user_ctx;

    if (entry && lookup && entry->id && strcmp(entry->id, lookup->skill_id) == 0) {
        lookup->found = true;
    }
    return ESP_OK;
}

static esp_err_t cap_im_tg_skill_exists(const char *skill_id, bool *out_exists)
{
    cap_im_tg_skill_lookup_t lookup = { .skill_id = skill_id, .found = false };
    esp_err_t err = claw_skill_foreach_catalog_entry(cap_im_tg_skill_find_cb, &lookup);

    if (err == ESP_OK && out_exists) {
        *out_exists = lookup.found;
    }
    return err;
}

esp_err_t cap_im_tg_cmd_skill_save(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *skill_id = cap_im_tg_trim(ctx->args);
    char draft_dir[CAP_IM_TG_SKILL_PATH_SIZE];
    char reply[320];
    struct stat st = {0};
    bool exists = false;
    esp_err_t err;

    if (!skill_id[0]) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_SAVE_USAGE));
    }
    if (!claw_skill_id_is_valid(skill_id)) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_SAVE_INVALID));
    }
    err = cap_im_tg_skill_exists(skill_id, &exists);
    if (err != ESP_OK) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_CATALOG_UNAVAILABLE));
    }
    if (exists) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_SAVE_EXISTS));
    }
    err = cap_im_tg_skill_draft_dir(skill_id, draft_dir, sizeof(draft_dir));
    if (err != ESP_OK) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_SAVE_FAILED));
    }
    if (stat(draft_dir, &st) == 0) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_SAVE_DRAFT_EXISTS));
    }

    static const char *prompt_format =
        "The administrator asks you to save a repeatable process from this dialog as a DRAFT runtime skill "
        "with id `%s`. Activate the skill_creator skill and follow its format. Write a single SKILL.md into "
        "`<DATA_ROOT>/skill-drafts/%s/` and use resolve_draft_root.lua to obtain DATA_ROOT. "
        "Make it an instruction-only skill: no scripts and no extra files. Do not write it into the skills "
        "directory, do not call publish_skill or remove_skill, and do not activate the draft. After writing, "
        "show the full SKILL.md, state the id, and tell the administrator to review it with /skill show %s "
        "and publish it with /skill approve %s.";
    int needed = snprintf(NULL, 0, prompt_format, skill_id, skill_id, skill_id, skill_id);
    char *prompt = needed > 0 ? calloc(1, (size_t)needed + 1) : NULL;

    if (!prompt) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_GENERIC));
    }
    snprintf(prompt, (size_t)needed + 1, prompt_format, skill_id, skill_id, skill_id, skill_id);
    cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, CAP_IM_TG_STR_SKILL_SAVE_PROMPT, skill_id);
    esp_err_t reply_err = cap_im_tg_reply(ctx, reply);

    cap_im_tg_progress_begin(ctx->chat_id);
    err = cap_im_tg_publish_text(ctx->chat_id, ctx->user_id, ctx->message_id, prompt);
    free(prompt);
    if (err != ESP_OK) {
        cap_im_tg_progress_finish(ctx->chat_id, true, true);
        cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, CAP_IM_TG_STR_SKILL_SAVE_BUSY, esp_err_to_name(err));
        return cap_im_tg_reply(ctx, reply);
    }
    return reply_err;
}

esp_err_t cap_im_tg_cmd_skill_list(const cap_im_tg_cmd_ctx_t *ctx)
{
    char root[CAP_IM_TG_SKILL_PATH_SIZE];
    DIR *dir;
    struct dirent *entry;
    char *text;
    size_t used = 0;
    size_t count = 0;

    if (claw_paths_join(CLAW_PATH_DATA, "skill-drafts", root, sizeof(root)) != ESP_OK) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_LIST_FAILED));
    }
    dir = opendir(root);
    if (!dir) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_LIST_EMPTY));
    }
    text = calloc(1, CAP_IM_TG_SKILLS_MAX * 88 + 192);
    if (!text) {
        closedir(dir);
        return ESP_ERR_NO_MEM;
    }
    while ((entry = readdir(dir)) != NULL && count < CAP_IM_TG_SKILLS_MAX) {
        char child[CAP_IM_TG_SKILL_PATH_SIZE];
        struct stat st = {0};

        if (entry->d_name[0] == '.' || !claw_skill_id_is_valid(entry->d_name)) {
            continue;
        }
        int written = snprintf(child, sizeof(child), "%s/%s", root, entry->d_name);

        if (written < 0 || (size_t)written >= sizeof(child) ||
                stat(child, &st) != 0 || !S_ISDIR(st.st_mode)) {
            continue;
        }
        if (used + 96 < CAP_IM_TG_SKILLS_MAX * 88 + 192) {
            snprintf(text + used, CAP_IM_TG_SKILLS_MAX * 88 + 192 - used,
                     "\n• %s", entry->d_name);
            used = strlen(text);
        }
        count++;
    }
    closedir(dir);
    if (count == 0) {
        free(text);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_LIST_EMPTY));
    }
    char header[96];

    cap_im_tg_fmt(header, sizeof(header), ctx->lang, CAP_IM_TG_STR_SKILL_LIST_TITLE, (int)count);
    char *document = calloc(1, strlen(text) + 160);

    if (!document) {
        free(text);
        return ESP_ERR_NO_MEM;
    }
    snprintf(document, strlen(text) + 160, "%s%s", header, text);
    esp_err_t err = cap_im_tg_reply(ctx, document);
    free(document);
    free(text);
    return err;
}

esp_err_t cap_im_tg_cmd_skill_show(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *skill_id = cap_im_tg_trim(ctx->args);
    char draft_dir[CAP_IM_TG_SKILL_PATH_SIZE];
    char path[CAP_IM_TG_SKILL_PATH_SIZE];
    struct stat st = {0};
    FILE *file;
    char *contents;
    esp_err_t err;

    if (!skill_id[0]) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_SHOW_USAGE));
    }
    if (cap_im_tg_skill_draft_dir(skill_id, draft_dir, sizeof(draft_dir)) != ESP_OK) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_SAVE_INVALID));
    }
    int written = snprintf(path, sizeof(path), "%s/SKILL.md", draft_dir);

    if (written < 0 || (size_t)written >= sizeof(path) ||
            stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
            (size_t)st.st_size > CAP_IM_TG_SKILL_MAX_BYTES) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_SHOW_MISSING));
    }
    contents = calloc(1, (size_t)st.st_size + 1);
    if (!contents) {
        return ESP_ERR_NO_MEM;
    }
    file = fopen(path, "rb");
    if (!file || fread(contents, 1, (size_t)st.st_size, file) != (size_t)st.st_size) {
        if (file) {
            fclose(file);
        }
        free(contents);
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_SHOW_MISSING));
    }
    fclose(file);

    char caption[96];
    char filename[80];

    cap_im_tg_fmt(caption, sizeof(caption), ctx->lang, CAP_IM_TG_STR_SKILL_SHOW_TITLE, skill_id);
    snprintf(filename, sizeof(filename), "%s.md", skill_id);
    if (strlen(contents) > CAP_IM_TG_SKILL_DOC_TEXT) {
        err = cap_im_tg_api_send_text_document(ctx->chat_id, filename, contents, caption);
        if (err != ESP_OK) {
            err = cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_GENERIC));
        }
    } else {
        char *document = calloc(1, strlen(contents) + strlen(caption) + 8);

        if (!document) {
            free(contents);
            return ESP_ERR_NO_MEM;
        }
        snprintf(document, strlen(contents) + strlen(caption) + 8, "%s\n\n%s", caption, contents);
        err = cap_im_tg_reply(ctx, document);
        free(document);
    }
    free(contents);
    return err;
}

esp_err_t cap_im_tg_cmd_skill_approve(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *skill_id = cap_im_tg_trim(ctx->args);
    char draft_dir[CAP_IM_TG_SKILL_PATH_SIZE];
    char skills_root[CAP_IM_TG_SKILL_PATH_SIZE];
    char published[CAP_IM_TG_SKILL_PATH_SIZE];
    char reply[256];
    struct stat st = {0};
    bool exists = false;
    esp_err_t err;

    if (!skill_id[0]) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_APPROVE_USAGE));
    }
    if (!claw_skill_id_is_valid(skill_id)) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_SAVE_INVALID));
    }
    if (cap_im_tg_skill_draft_dir(skill_id, draft_dir, sizeof(draft_dir)) != ESP_OK) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_GENERIC));
    }

    if (!ctx->confirmed) {
        char token[16];
        char data[32];
        cJSON *keyboard = cap_im_tg_kb_new();

        if (!keyboard ||
                cap_im_tg_confirm_create("skill_approve", skill_id, token, sizeof(token)) != ESP_OK) {
            cJSON_Delete(keyboard);
            return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_GENERIC));
        }
        snprintf(data, sizeof(data), "cfm:%s", token);
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_BTN_CONFIRM), data);
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_BTN_CANCEL), "dlg:cancel");
        char *markup = cap_im_tg_kb_finish(keyboard);
        char question[256];

        cap_im_tg_fmt(question, sizeof(question), ctx->lang, CAP_IM_TG_STR_SKILL_APPROVE_CONFIRM, skill_id);
        err = cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_CONFIRM, question, markup);
        free(markup);
        return err;
    }

    err = cap_im_tg_skill_validate_draft(draft_dir);
    if (err != ESP_OK) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_APPROVE_LAYOUT));
    }
    err = cap_im_tg_skill_exists(skill_id, &exists);
    if (err != ESP_OK) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_CATALOG_UNAVAILABLE));
    }
    if (exists) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_APPROVE_EXISTS));
    }
    if (claw_paths_join(CLAW_PATH_DATA, "skills", skills_root, sizeof(skills_root)) != ESP_OK ||
            cap_im_tg_skill_ensure_dir(skills_root) != ESP_OK ||
            snprintf(published, sizeof(published), "%s/%s", skills_root, skill_id) < 0) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_APPROVE_PUBLISH_PATH));
    }
    if (stat(published, &st) == 0) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_APPROVE_EXISTS));
    }
    if (rename(draft_dir, published) != 0) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_APPROVE_MOVE));
    }
    err = cap_skill_mgr_publish_admin_approved(skill_id);
    if (err != ESP_OK) {
        if (rename(published, draft_dir) != 0) {
            ESP_LOGE(TAG, "Skill draft rollback failed: id=%s", skill_id);
        }
        (void)claw_skill_reload_registry();
        return cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_APPROVE_FAILED));
    }
    cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, CAP_IM_TG_STR_SKILL_APPROVE_OK, skill_id);
    return cap_im_tg_ui_close(ctx, reply);
}

esp_err_t cap_im_tg_cmd_skill_discard(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *skill_id = cap_im_tg_trim(ctx->args);
    char draft_dir[CAP_IM_TG_SKILL_PATH_SIZE];
    char path[CAP_IM_TG_SKILL_PATH_SIZE];
    char reply[192];
    esp_err_t err;

    if (!skill_id[0]) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_DISCARD_USAGE));
    }
    if (!claw_skill_id_is_valid(skill_id) ||
            cap_im_tg_skill_draft_dir(skill_id, draft_dir, sizeof(draft_dir)) != ESP_OK) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_SAVE_INVALID));
    }

    if (!ctx->confirmed) {
        char token[16];
        char data[32];
        cJSON *keyboard = cap_im_tg_kb_new();

        if (!keyboard ||
                cap_im_tg_confirm_create("skill_discard", skill_id, token, sizeof(token)) != ESP_OK) {
            cJSON_Delete(keyboard);
            return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_ERR_GENERIC));
        }
        snprintf(data, sizeof(data), "cfm:%s", token);
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_BTN_DELETE), data);
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_BTN_CANCEL), "dlg:cancel");
        char *markup = cap_im_tg_kb_finish(keyboard);
        char question[256];

        cap_im_tg_fmt(question, sizeof(question), ctx->lang, CAP_IM_TG_STR_SKILL_DISCARD_CONFIRM, skill_id);
        err = cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_CONFIRM, question, markup);
        free(markup);
        return err;
    }

    err = cap_im_tg_skill_validate_draft(draft_dir);
    if (err == ESP_OK) {
        int written = snprintf(path, sizeof(path), "%s/SKILL.md", draft_dir);

        err = written >= 0 && (size_t)written < sizeof(path) &&
              unlink(path) == 0 && rmdir(draft_dir) == 0 ? ESP_OK : ESP_FAIL;
    }
    if (err != ESP_OK) {
        return cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_DISCARD_FAILED));
    }
    cap_im_tg_fmt(reply, sizeof(reply), ctx->lang, CAP_IM_TG_STR_SKILL_DISCARD_OK, skill_id);
    return cap_im_tg_ui_close(ctx, reply);
}

static esp_err_t cap_im_tg_skill_route(const cap_im_tg_cmd_ctx_t *ctx, const char *subcommand)
{
    cap_im_tg_cmd_ctx_t sub = *ctx;

    if (strcmp(subcommand, "save") == 0) {
        return cap_im_tg_cmd_skill_save(&sub);
    }
    if (strcmp(subcommand, "list") == 0) {
        return cap_im_tg_cmd_skill_list(&sub);
    }
    if (strcmp(subcommand, "show") == 0) {
        return cap_im_tg_cmd_skill_show(&sub);
    }
    if (strcmp(subcommand, "approve") == 0) {
        return cap_im_tg_cmd_skill_approve(&sub);
    }
    if (strcmp(subcommand, "discard") == 0) {
        return cap_im_tg_cmd_skill_discard(&sub);
    }
    return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_USAGE));
}

esp_err_t cap_im_tg_cmd_skill(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *cursor = cap_im_tg_trim(ctx->args);
    char subcommand[24];
    size_t len = 0;

    while (cursor[len] && cursor[len] != ' ' && cursor[len] != '\t') {
        len++;
    }
    if (len == 0) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_USAGE));
    }
    if (len >= sizeof(subcommand)) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_SKILL_USAGE));
    }
    memcpy(subcommand, cursor, len);
    subcommand[len] = '\0';

    cap_im_tg_cmd_ctx_t sub = *ctx;

    sub.args = cap_im_tg_trim(cursor + len);
    return cap_im_tg_skill_route(&sub, subcommand);
}

void cap_im_tg_cmd_skill_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                  const char *verb,
                                  const char *arg)
{
    if (!ctx || !verb) {
        return;
    }
    if (strcmp(verb, "list") == 0) {
        (void)cap_im_tg_cmd_skill_list(ctx);
        return;
    }
    ESP_LOGW(TAG, "unknown skill callback '%s'", verb);
}
