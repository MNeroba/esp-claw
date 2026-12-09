/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * File commands: /files and /download.
 *
 * Only the writable DATA root is reachable, and a small deny list keeps
 * router/scheduler configuration out of the chat even for the administrator.
 */
#include "cap_im_tg_internal.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "claw_paths.h"
#include "esp_log.h"

static const char *TAG = "cap_im_tg_files";

#define CAP_IM_TG_FILES_PAGE       8
#define CAP_IM_TG_FILES_MAX_ENTRIES 96
#define CAP_IM_TG_FILES_PATH_MAX   256
#define CAP_IM_TG_FILES_NAME_MAX   64
#define CAP_IM_TG_FILES_TEXT_MAX   2048
#define CAP_IM_TG_DOWNLOAD_MAX     (20 * 1024 * 1024)

typedef struct {
    char name[CAP_IM_TG_FILES_NAME_MAX];
    size_t size;
    bool is_dir;
} cap_im_tg_file_entry_t;

static const char *const s_denied_names[] = {
    "router_rules",
    "scheduler",
    "nvs",
    "config",
    "secrets",
    "credentials",
    ".recovery",
};

static bool cap_im_tg_files_name_is_denied(const char *name)
{
    if (!name || !name[0]) {
        return true;
    }
    if (strstr(name, "..") != NULL) {
        return true;
    }
    for (size_t i = 0; i < sizeof(s_denied_names) / sizeof(s_denied_names[0]); i++) {
        if (strcmp(name, s_denied_names[i]) == 0) {
            return true;
        }
    }
    return false;
}

static bool cap_im_tg_files_path_is_denied(const char *relative)
{
    char segment[CAP_IM_TG_FILES_NAME_MAX];

    if (!relative || !relative[0]) {
        return false;
    }
    const char *cursor = relative;

    while (*cursor) {
        while (*cursor == '/') {
            cursor++;
        }
        size_t len = 0;

        while (cursor[len] && cursor[len] != '/' && len + 1 < sizeof(segment)) {
            len++;
        }
        memcpy(segment, cursor, len);
        segment[len] = '\0';
        if (cap_im_tg_files_name_is_denied(segment)) {
            return true;
        }
        cursor += len;
    }
    return false;
}

/* Resolve a chat-supplied path into an absolute path under DATA. */
static esp_err_t cap_im_tg_files_resolve(const char *input,
                                         char *out,
                                         size_t out_size,
                                         char *relative,
                                         size_t relative_size)
{
    const char *root = claw_paths_get(CLAW_PATH_DATA);
    char cleaned[CAP_IM_TG_FILES_PATH_MAX];

    if (!root || !root[0] || !out || out_size == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    input = input ? cap_im_tg_trim(input) : "";
    while (*input == '/') {
        input++;
    }
    strlcpy(cleaned, input, sizeof(cleaned));
    size_t len = strlen(cleaned);

    while (len > 0 && cleaned[len - 1] == '/') {
        cleaned[len - 1] = '\0';
    }
    if (cap_im_tg_files_path_is_denied(cleaned)) {
        return ESP_ERR_INVALID_ARG;
    }
    int written = cleaned[0]
                  ? snprintf(out, out_size, "%s/%s", root, cleaned)
                  : snprintf(out, out_size, "%s", root);

    if (written < 0 || (size_t)written >= out_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (relative && relative_size > 0) {
        strlcpy(relative, cleaned, relative_size);
    }
    return ESP_OK;
}

static int cap_im_tg_files_compare(const void *left, const void *right)
{
    const cap_im_tg_file_entry_t *a = left;
    const cap_im_tg_file_entry_t *b = right;

    if (a->is_dir != b->is_dir) {
        return a->is_dir ? -1 : 1;
    }
    return strcasecmp(a->name, b->name);
}

static esp_err_t cap_im_tg_files_collect(const char *dir,
                                         cap_im_tg_file_entry_t **out_entries,
                                         size_t *out_count)
{
    DIR *handle = opendir(dir);
    struct dirent *entry;
    cap_im_tg_file_entry_t *entries = NULL;
    size_t count = 0;

    *out_entries = NULL;
    *out_count = 0;
    if (!handle) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    entries = calloc(CAP_IM_TG_FILES_MAX_ENTRIES, sizeof(*entries));
    if (!entries) {
        closedir(handle);
        return ESP_ERR_NO_MEM;
    }
    while ((entry = readdir(handle)) != NULL && count < CAP_IM_TG_FILES_MAX_ENTRIES) {
        struct stat st = {0};
        char path[CAP_IM_TG_FILES_PATH_MAX];

        if (entry->d_name[0] == '.' || cap_im_tg_files_name_is_denied(entry->d_name)) {
            continue;
        }
        int written = snprintf(path, sizeof(path), "%s/%s", dir, entry->d_name);

        if (written < 0 || (size_t)written >= sizeof(path) || stat(path, &st) != 0) {
            continue;
        }
        if (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)) {
            continue;
        }
        strlcpy(entries[count].name, entry->d_name, sizeof(entries[count].name));
        entries[count].is_dir = S_ISDIR(st.st_mode);
        entries[count].size = S_ISREG(st.st_mode) ? (size_t)st.st_size : 0;
        count++;
    }
    closedir(handle);
    qsort(entries, count, sizeof(*entries), cap_im_tg_files_compare);
    *out_entries = entries;
    *out_count = count;
    return ESP_OK;
}

static void cap_im_tg_files_send_page(const cap_im_tg_cmd_ctx_t *ctx,
                                      const char *relative,
                                      size_t page)
{
    char dir[CAP_IM_TG_FILES_PATH_MAX];
    cap_im_tg_file_entry_t *entries = NULL;
    size_t count = 0;
    esp_err_t err = cap_im_tg_files_resolve(relative, dir, sizeof(dir), NULL, 0);
    char text[CAP_IM_TG_FILES_TEXT_MAX];
    size_t used = 0;
    cJSON *keyboard = NULL;

    if (err != ESP_OK) {
        (void)cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang,
                                                   err == ESP_ERR_INVALID_ARG ?
                                                   CAP_IM_TG_STR_FILES_DENIED : CAP_IM_TG_STR_ERR_GENERIC));
        return;
    }
    err = cap_im_tg_files_collect(dir, &entries, &count);
    if (err == ESP_ERR_NOT_FOUND) {
        (void)cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DOWNLOAD_MISSING));
        return;
    }
    if (err != ESP_OK) {
        (void)cap_im_tg_ui_close(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_FILES_FAILED));
        return;
    }
    size_t pages = count ? (count + CAP_IM_TG_FILES_PAGE - 1) / CAP_IM_TG_FILES_PAGE : 1;

    if (page >= pages) {
        page = pages - 1;
    }
    char title[96];

    snprintf(title, sizeof(title), "/%s", relative && relative[0] ? relative : "");
    if (pages > 1) {
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_FILES_PAGE,
                      title, (int)(page + 1), (int)pages);
    } else {
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_FILES_TITLE, title);
    }
    used = strlen(text);

    if (count == 0) {
        snprintf(text + used, sizeof(text) - used, "\n%s",
                 cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_FILES_EMPTY));
    }
    size_t start = page * CAP_IM_TG_FILES_PAGE;
    size_t end = start + CAP_IM_TG_FILES_PAGE;

    if (end > count) {
        end = count;
    }
    keyboard = cap_im_tg_kb_new();
    for (size_t i = start; i < end; i++) {
        char label[96];
        char data[40];
        char token[16];
        char child_relative[CAP_IM_TG_FILES_PATH_MAX];

        if (entries[i].is_dir) {
            snprintf(label, sizeof(label), "[dir] %s", entries[i].name);
        } else {
            char size_text[24];

            cap_im_tg_format_bytes(entries[i].size, size_text, sizeof(size_text));
            snprintf(label, sizeof(label), "%s (%s)", entries[i].name, size_text);
        }
        snprintf(child_relative, sizeof(child_relative), "%s%s%s",
                 relative && relative[0] ? relative : "",
                 relative && relative[0] ? "/" : "",
                 entries[i].name);
        if (!keyboard ||
                cap_im_tg_cb_store("path", child_relative, CAP_IM_TG_MENU_TTL_MS, false,
                                   token, sizeof(token)) != ESP_OK) {
            continue;
        }
        snprintf(data, sizeof(data), "fil:%s:%s", entries[i].is_dir ? "o" : "d", token);
        if (cap_im_tg_kb_add(keyboard, label, data) != ESP_OK) {
            ESP_LOGW(TAG, "file button skipped: %s", entries[i].name);
        }
        if (used + 128 < sizeof(text)) {
            snprintf(text + used, sizeof(text) - used, "\n%s",
                     entries[i].is_dir ? label : label);
            used = strlen(text);
        }
    }
    if (keyboard && pages > 1) {
        static const cap_im_tg_i18n_id_t labels[] = { CAP_IM_TG_STR_BTN_PREV, CAP_IM_TG_STR_BTN_NEXT };
        size_t targets[] = { page > 0 ? page - 1 : 0,
                             page + 1 < pages ? page + 1 : page };

        for (size_t i = 0; i < 2; i++) {
            char token[16];
            char data[32];
            char value[CAP_IM_TG_FILES_PATH_MAX + 16];

            snprintf(value, sizeof(value), "%u|%s", (unsigned)targets[i],
                     relative ? relative : "");
            if (cap_im_tg_cb_store("page", value, CAP_IM_TG_MENU_TTL_MS, false,
                                   token, sizeof(token)) != ESP_OK) {
                continue;
            }
            snprintf(data, sizeof(data), "fil:pg:%s", token);
            (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, labels[i]), data);
        }
    }
    if (keyboard) {
        char parent[CAP_IM_TG_FILES_PATH_MAX];
        char token[16];

        /* Parent directory for Back, when not at the root. */
        strlcpy(parent, relative ? relative : "", sizeof(parent));
        char *slash = strrchr(parent, '/');

        if (slash) {
            *slash = '\0';
        } else {
            parent[0] = '\0';
        }
        if (relative && relative[0] &&
                cap_im_tg_cb_store("path", parent, CAP_IM_TG_MENU_TTL_MS, false,
                                   token, sizeof(token)) == ESP_OK) {
            char data[32];

            snprintf(data, sizeof(data), "fil:up:%s", token);
            (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_BTN_BACK), data);
        }
        if (cap_im_tg_cb_store("path", relative ? relative : "", CAP_IM_TG_MENU_TTL_MS,
                               false, token, sizeof(token)) == ESP_OK) {
            char data[32];

            snprintf(data, sizeof(data), "fil:ref:%s", token);
            (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_BTN_REFRESH), data);
        }
        (void)cap_im_tg_kb_add(keyboard, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_BTN_CLOSE), "dlg:close");
        char *markup = cap_im_tg_kb_finish(keyboard);

        (void)cap_im_tg_ui_open(ctx, CAP_IM_TG_UI_MENU, text, markup);
        free(markup);
    } else {
        (void)cap_im_tg_ui_update(ctx, text, NULL);
    }
    free(entries);
}

esp_err_t cap_im_tg_cmd_files(const cap_im_tg_cmd_ctx_t *ctx)
{
    cap_im_tg_files_send_page(ctx, cap_im_tg_trim(ctx->args), 0);
    return ESP_OK;
}

static esp_err_t cap_im_tg_files_download(const cap_im_tg_cmd_ctx_t *ctx, const char *relative)
{
    char path[CAP_IM_TG_FILES_PATH_MAX];
    struct stat st = {0};
    char text[192];
    esp_err_t err = cap_im_tg_files_resolve(relative, path, sizeof(path), NULL, 0);

    if (err != ESP_OK) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DOWNLOAD_DENIED));
    }
    if (stat(path, &st) != 0) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DOWNLOAD_MISSING));
    }
    if (S_ISDIR(st.st_mode)) {
        char relative_dir[CAP_IM_TG_FILES_PATH_MAX];

        strlcpy(relative_dir, cap_im_tg_trim(relative), sizeof(relative_dir));
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_DOWNLOAD_DIR, relative_dir);
        return cap_im_tg_reply(ctx, text);
    }
    if (!S_ISREG(st.st_mode)) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DOWNLOAD_MISSING));
    }
    if (st.st_size <= 0 || (size_t)st.st_size > CAP_IM_TG_DOWNLOAD_MAX) {
        char size_text[24];

        cap_im_tg_format_bytes((uint64_t)st.st_size, size_text, sizeof(size_text));
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_DOWNLOAD_TOO_LARGE, size_text);
        return cap_im_tg_reply(ctx, text);
    }
    err = cap_im_tg_send_file(ctx->chat_id, path, NULL);
    if (err != ESP_OK) {
        cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_DOWNLOAD_FAILED, esp_err_to_name(err));
        return cap_im_tg_reply(ctx, text);
    }
    return ESP_OK;
}

esp_err_t cap_im_tg_cmd_download(const cap_im_tg_cmd_ctx_t *ctx)
{
    const char *relative = cap_im_tg_trim(ctx->args);

    if (!relative[0]) {
        return cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_DOWNLOAD_USAGE));
    }
    return cap_im_tg_files_download(ctx, relative);
}

void cap_im_tg_cmd_files_callback(const cap_im_tg_cmd_ctx_t *ctx,
                                  const char *verb,
                                  const char *arg)
{
    char relative[CAP_IM_TG_FILES_PATH_MAX];
    char text[192];

    if (!ctx || !verb || !arg) {
        return;
    }
    if (strcmp(verb, "pg") == 0) {
        char value[CAP_IM_TG_FILES_PATH_MAX + 16];
        char *separator;

        if (cap_im_tg_cb_lookup("page", arg, value, sizeof(value)) != CAP_IM_TG_CB_OK) {
            (void)cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_PENDING_EXPIRED));
            return;
        }
        separator = strchr(value, '|');
        if (!separator) {
            return;
        }
        *separator = '\0';
        uint32_t page = 0;

        (void)cap_im_tg_parse_u32(value, 0, 64, &page);
        cap_im_tg_files_send_page(ctx, separator + 1, page);
        return;
    }
    if (cap_im_tg_cb_lookup("path", arg, relative, sizeof(relative)) != CAP_IM_TG_CB_OK) {
        (void)cap_im_tg_reply(ctx, cap_im_tg_tr(ctx->lang, CAP_IM_TG_STR_PENDING_EXPIRED));
        return;
    }
    if (strcmp(verb, "o") == 0 || strcmp(verb, "ref") == 0) {
        cap_im_tg_files_send_page(ctx, relative, 0);
        return;
    }
    if (strcmp(verb, "up") == 0) {
        cap_im_tg_files_send_page(ctx, relative, 0);
        return;
    }
    if (strcmp(verb, "d") == 0) {
        esp_err_t err = cap_im_tg_files_download(ctx, relative);

        if (err != ESP_OK) {
            cap_im_tg_fmt(text, sizeof(text), ctx->lang, CAP_IM_TG_STR_DOWNLOAD_FAILED, esp_err_to_name(err));
            (void)cap_im_tg_reply(ctx, text);
        }
        return;
    }
    ESP_LOGW(TAG, "unknown files callback '%s'", verb);
}
