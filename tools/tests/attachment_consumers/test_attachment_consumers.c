/*
 * Host regression for durable attachment consumers (STO-03 follow-up).
 *
 * Exercises the real process-wide attachment store, the real durable
 * manifest, the real core media pipeline, the shared mutation fence and the
 * read-time session-history annotator. No ESP-IDF build, board or real DATA is
 * involved.
 */
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "llm/media/claw_media_pipeline.h"
#include "claw_utils_attachment_store.h"
#include "http_server_attachment_history.h"

const char *esp_err_to_name(esp_err_t err)
{
    (void)err;
    return "host-error";
}

#define TEST_NOW_MS 1000000LL

static const uint8_t TEST_PNG[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
};

typedef struct {
    const char *relative;
    http_attachment_history_status_t status;
    int calls;
} history_expect_t;

static history_expect_t *s_expectations;
static size_t s_expectation_count;

static void history_test_reset(history_expect_t *expectations, size_t count)
{
    s_expectations = expectations;
    s_expectation_count = count;
    for (size_t i = 0; i < count; i++) expectations[i].calls = 0;
}

static http_attachment_history_status_t history_test_verify(
    const char *relative_path, void *ctx)
{
    (void)ctx;
    for (size_t i = 0; i < s_expectation_count; i++) {
        if (strcmp(s_expectations[i].relative, relative_path) == 0) {
            s_expectations[i].calls++;
            return s_expectations[i].status;
        }
    }
    fprintf(stderr, "unexpected history reference %s\n", relative_path);
    assert(false);
    return HTTP_ATTACHMENT_HISTORY_INVALID;
}

static int history_test_calls(const char *relative)
{
    for (size_t i = 0; i < s_expectation_count; i++) {
        if (strcmp(s_expectations[i].relative, relative) == 0) {
            return s_expectations[i].calls;
        }
    }
    return -1;
}

static void fail(const char *message)
{
    fprintf(stderr, "FAIL: %s (errno=%d)\n", message, errno);
    assert(false);
}

static void make_dir(const char *path)
{
    if (mkdir(path, 0700) != 0) fail(path);
}

static void make_child_dir(const char *root, const char *relative)
{
    char path[384];
    int written = snprintf(path, sizeof(path), "%s%s", root, relative);

    if (written < 0 || (size_t)written >= sizeof(path)) fail("child dir");
    make_dir(path);
}

static void write_file(const char *path, const void *bytes, size_t size)
{
    FILE *file = fopen(path, "wb");

    if (!file) fail(path);
    if (size && fwrite(bytes, 1, size, file) != size) fail(path);
    if (fclose(file) != 0) fail(path);
}

static bool file_exists(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static void root_path(char *out, size_t out_size, const char *base,
                      const char *name)
{
    int written = snprintf(out, out_size, "%s/%s", base, name);

    if (written < 0 || (size_t)written >= out_size) fail("root path");
    make_dir(out);
}

static void data_path(char *out, size_t out_size, const char *root,
                      const char *relative)
{
    int written = snprintf(out, out_size, "%s%s", root, relative);

    if (written < 0 || (size_t)written >= out_size) fail("data path");
}

static esp_err_t prepare_local(const char *path, const char *mime,
                               claw_media_prepared_t *prepared,
                               char **error)
{
    claw_media_asset_t asset = {
        .kind = CLAW_MEDIA_ASSET_KIND_LOCAL_PATH,
        .path = path,
        .mime_type = mime,
    };
    claw_llm_model_profile_t profile = {0};

    return claw_media_prepare_asset(&asset, &profile, 512 * 1024, prepared,
                                    error);
}

static void remove_tree(const char *path)
{
    DIR *directory = opendir(path);
    struct dirent *entry;

    if (!directory) {
        (void)unlink(path);
        return;
    }
    while ((entry = readdir(directory)) != NULL) {
        char child[512];

        if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        if (snprintf(child, sizeof(child), "%s/%s", path, entry->d_name) >=
                (int)sizeof(child)) {
            continue;
        }
        remove_tree(child);
    }
    (void)closedir(directory);
    (void)rmdir(path);
}

static void test_media_identity(const char *base)
{
    char root[256], file[320], untracked[320], manifest[400];
    char *error = NULL;
    claw_media_prepared_t prepared = {0};
    claw_utils_file_identity_t identity = {0};
    claw_attachment_manifest_status_t status;
    esp_err_t err;

    root_path(root, sizeof(root), base, "media");
    data_path(file, sizeof(file), root, "/inbox/webim/a.png");
    data_path(untracked, sizeof(untracked), root, "/inbox/webim/legacy.png");
    data_path(manifest, sizeof(manifest), root, "/attachment_manifest.txt");
    make_child_dir(root, "/inbox");
    make_child_dir(root, "/inbox/webim");
    assert(!file_exists(manifest));

    err = claw_attachment_store_open(root);
    assert(err == ESP_OK);
    assert(claw_attachment_store_count() == 0);
    assert(!claw_attachment_store_is_degraded());

    /* Untracked local media keeps the legacy path and still succeeds. */
    write_file(file, TEST_PNG, sizeof(TEST_PNG));
    err = claw_attachment_store_verify_bytes_absolute(
        file, TEST_PNG, sizeof(TEST_PNG), &status);
    assert(err == ESP_OK && status == CLAW_ATTACHMENT_MANIFEST_NOT_TRACKED);
    err = prepare_local(file, "image/png", &prepared, &error);
    assert(err == ESP_OK);
    assert(prepared.kind == CLAW_MEDIA_PREPARED_KIND_DATA_URL);
    assert(!strncmp(prepared.payload, "data:image/png;base64,", 22));
    claw_media_prepared_free(&prepared);
    free(error);
    error = NULL;

    /* A tracked file with the accepted bytes is consumable. */
    err = claw_attachment_store_track_file_absolute(
        file, CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, "session-one", "message-one",
        false, true, TEST_NOW_MS, &identity);
    assert(err == ESP_OK);
    assert(identity.size == sizeof(TEST_PNG));
    assert(claw_attachment_store_count() == 1);
    assert(file_exists(manifest));
    err = claw_attachment_store_verify_bytes_absolute(
        file, TEST_PNG, sizeof(TEST_PNG), &status);
    assert(err == ESP_OK && status == CLAW_ATTACHMENT_MANIFEST_OK);
    err = claw_attachment_store_check_identity_absolute(
        file, identity.size, identity.sha256, &status);
    assert(err == ESP_OK && status == CLAW_ATTACHMENT_MANIFEST_OK);
    {
        uint8_t wrong_sha[32];
        memcpy(wrong_sha, identity.sha256, sizeof(wrong_sha));
        wrong_sha[0] ^= 0xff;
        err = claw_attachment_store_check_identity_absolute(
            file, identity.size, wrong_sha, &status);
        assert(err == ESP_OK && status == CLAW_ATTACHMENT_MANIFEST_CHANGED);
    }
    err = prepare_local(file, "image/png", &prepared, &error);
    assert(err == ESP_OK);
    claw_media_prepared_free(&prepared);
    free(error);
    error = NULL;

    /* Same-size replacement is a CHANGED conflict before any Base64. */
    {
        uint8_t changed[sizeof(TEST_PNG)];
        memcpy(changed, TEST_PNG, sizeof(TEST_PNG));
        changed[sizeof(changed) - 1] ^= 0x01;
        write_file(file, changed, sizeof(changed));
        err = claw_attachment_store_verify_bytes_absolute(
            file, changed, sizeof(changed), &status);
        assert(err == ESP_OK && status == CLAW_ATTACHMENT_MANIFEST_CHANGED);
        err = claw_attachment_store_verify_absolute(file, &status);
        assert(err == ESP_OK && status == CLAW_ATTACHMENT_MANIFEST_CHANGED);
        err = prepare_local(file, "image/png", &prepared, &error);
        assert(err == ESP_ERR_INVALID_STATE);
        assert(prepared.payload == NULL);
        assert(error && strstr(error, "changed"));
        free(error);
        error = NULL;
    }

    /* A size change is also rejected, never encoded as replacement bytes. */
    {
        uint8_t changed[sizeof(TEST_PNG) + 1];
        memcpy(changed, TEST_PNG, sizeof(TEST_PNG));
        changed[sizeof(TEST_PNG)] = 0x00;
        write_file(file, changed, sizeof(changed));
        err = prepare_local(file, "image/png", &prepared, &error);
        assert(err == ESP_ERR_INVALID_STATE);
        assert(prepared.payload == NULL);
        assert(error && strstr(error, "changed"));
        free(error);
        error = NULL;
    }

    /* Missing tracked bytes report unavailability, not the untracked error. */
    assert(remove(file) == 0);
    err = claw_attachment_store_verify_absolute(file, &status);
    assert(err == ESP_OK && status == CLAW_ATTACHMENT_MANIFEST_MISSING);
    err = prepare_local(file, "image/png", &prepared, &error);
    assert(err == ESP_ERR_NOT_FOUND);
    assert(prepared.payload == NULL);
    assert(error && strstr(error, "no longer available"));
    free(error);
    error = NULL;

    /* An untracked missing path keeps the legacy generic result. */
    err = prepare_local(untracked, "image/png", &prepared, &error);
    assert(err == ESP_ERR_NOT_FOUND);
    assert(error && strstr(error, "not found"));
    free(error);
    error = NULL;

    claw_attachment_store_close();
    assert(!claw_attachment_store_is_open());
    puts("PASS: tracked/untracked/changed/missing media identity");
}

static void test_history_annotation(void)
{
    cJSON *messages = cJSON_CreateArray();
    cJSON *user_one = cJSON_CreateObject();
    cJSON *user_two = cJSON_CreateObject();
    cJSON *assistant = cJSON_CreateObject();
    cJSON *user_bad = cJSON_CreateObject();
    cJSON *attachments;
    cJSON *entry;
    const char *text_one =
        "hello\n/files/inbox/webim/a.png\n/files/inbox/webim/b.png\n"
        "/files/inbox/webim/c.png\n/files/inbox/webim/d.png\n"
        "/files/inbox/webim/e.png";
    const char *text_two = "again /files/inbox/webim/a.png";
    const char *text_bad =
        "bad /files/inbox/webim/../x and /files/inbox/webim/a.png";
    history_expect_t expectations[] = {
        { "/inbox/webim/a.png", HTTP_ATTACHMENT_HISTORY_AVAILABLE, 0 },
        { "/inbox/webim/b.png", HTTP_ATTACHMENT_HISTORY_MISSING, 0 },
        { "/inbox/webim/c.png", HTTP_ATTACHMENT_HISTORY_UNTRACKED, 0 },
        { "/inbox/webim/d.png", HTTP_ATTACHMENT_HISTORY_CHANGED, 0 },
        { "/inbox/webim/e.png", HTTP_ATTACHMENT_HISTORY_INVALID, 0 },
    };

    assert(messages && user_one && user_two && assistant && user_bad);
    assert(cJSON_AddStringToObject(user_one, "role", "user"));
    assert(cJSON_AddStringToObject(user_one, "text", text_one));
    assert(cJSON_AddStringToObject(user_two, "role", "user"));
    assert(cJSON_AddStringToObject(user_two, "text", text_two));
    assert(cJSON_AddStringToObject(assistant, "role", "assistant"));
    assert(cJSON_AddStringToObject(assistant, "text", text_two));
    assert(cJSON_AddStringToObject(user_bad, "role", "user"));
    assert(cJSON_AddStringToObject(user_bad, "text", text_bad));
    assert(cJSON_AddItemToArray(messages, user_one));
    assert(cJSON_AddItemToArray(messages, user_two));
    assert(cJSON_AddItemToArray(messages, assistant));
    assert(cJSON_AddItemToArray(messages, user_bad));

    history_test_reset(expectations, 5);
    http_server_attachment_annotate_history(messages, history_test_verify, NULL);

    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(user_one, "text")),
                   text_one));
    attachments = cJSON_GetObjectItem(user_one, "attachments");
    assert(cJSON_IsArray(attachments) && cJSON_GetArraySize(attachments) == 5);
    entry = cJSON_GetArrayItem(attachments, 0);
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(entry, "path")),
                   "/files/inbox/webim/a.png"));
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(entry, "status")),
                   "available"));
    entry = cJSON_GetArrayItem(attachments, 1);
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(entry, "status")),
                   "missing"));
    entry = cJSON_GetArrayItem(attachments, 2);
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(entry, "status")),
                   "untracked"));
    entry = cJSON_GetArrayItem(attachments, 3);
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(entry, "status")),
                   "changed"));
    entry = cJSON_GetArrayItem(attachments, 4);
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(entry, "status")),
                   "invalid"));

    attachments = cJSON_GetObjectItem(user_two, "attachments");
    assert(cJSON_IsArray(attachments) && cJSON_GetArraySize(attachments) == 1);
    assert(!cJSON_GetObjectItem(assistant, "attachments"));
    attachments = cJSON_GetObjectItem(user_bad, "attachments");
    assert(cJSON_IsArray(attachments) && cJSON_GetArraySize(attachments) == 1);
    assert(history_test_calls("/inbox/webim/a.png") == 1);
    assert(history_test_calls("/inbox/webim/b.png") == 1);
    assert(history_test_calls("/inbox/webim/c.png") == 1);
    assert(history_test_calls("/inbox/webim/d.png") == 1);
    assert(history_test_calls("/inbox/webim/e.png") == 1);

    cJSON_Delete(messages);
    puts("PASS: history annotation reports tracked/missing/untracked and preserves text");
}

static void test_history_cap(void)
{
    cJSON *messages = cJSON_CreateArray();
    char text[160];
    history_expect_t expectations[HTTP_ATTACHMENT_HISTORY_MAX_REFS];

    assert(messages);
    for (size_t i = 0; i < HTTP_ATTACHMENT_HISTORY_MAX_REFS; i++) {
        static char paths[HTTP_ATTACHMENT_HISTORY_MAX_REFS][32];

        snprintf(paths[i], sizeof(paths[i]), "/inbox/webim/f%u.png",
                 (unsigned)i);
        expectations[i] = (history_expect_t) {
            .relative = paths[i],
            .status = HTTP_ATTACHMENT_HISTORY_UNTRACKED,
            .calls = 0,
        };
    }
    for (int i = 0; i < 10; i++) {
        cJSON *message = cJSON_CreateObject();
        assert(message);
        snprintf(text, sizeof(text), "image /files/inbox/webim/f%d.png", i);
        assert(cJSON_AddStringToObject(message, "role", "user"));
        assert(cJSON_AddStringToObject(message, "text", text));
        assert(cJSON_AddItemToArray(messages, message));
    }
    history_test_reset(expectations, HTTP_ATTACHMENT_HISTORY_MAX_REFS);
    http_server_attachment_annotate_history(messages, history_test_verify, NULL);
    assert(history_test_calls("/inbox/webim/f0.png") == 1);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetArrayItem(messages, 8),
                                            "attachments_truncated")));
    assert(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetArrayItem(messages, 9),
                                            "attachments_truncated")));
    cJSON_Delete(messages);
    puts("PASS: history annotation is deduplicated and bounded");
}

static void test_mutation_predicate(const char *base)
{
    char root[256], file[320], dir[320], manifest[400];
    claw_utils_file_identity_t identity = {0};
    esp_err_t err;

    root_path(root, sizeof(root), base, "mutation");
    data_path(file, sizeof(file), root, "/inbox/webim/pinned.png");
    data_path(manifest, sizeof(manifest), root, "/attachment_manifest.txt");
    snprintf(dir, sizeof(dir), "%s/inbox/webim", root);

    err = claw_attachment_store_open(root);
    assert(err == ESP_OK);
    make_child_dir(root, "/inbox");
    make_child_dir(root, "/inbox/webim");
    /* The manifest self-path is reserved even with zero records. */
    err = claw_attachment_store_check_mutation_absolute(manifest, false);
    assert(err == ESP_ERR_INVALID_STATE);
    err = claw_attachment_store_check_mutation_absolute("relative", false);
    assert(err == ESP_ERR_INVALID_ARG);
    err = claw_attachment_store_check_mutation_absolute("/tmp/unrelated", false);
    assert(err == ESP_OK);

    write_file(file, TEST_PNG, sizeof(TEST_PNG));
    err = claw_attachment_store_track_file_absolute(
        file, CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM, "session", "message",
        false, true, TEST_NOW_MS, &identity);
    assert(err == ESP_OK);
    err = claw_attachment_store_check_mutation_absolute(file, false);
    assert(err == ESP_ERR_INVALID_STATE);
    err = claw_attachment_store_check_mutation_absolute(dir, false);
    assert(err == ESP_OK);
    err = claw_attachment_store_check_mutation_absolute(dir, true);
    assert(err == ESP_ERR_INVALID_STATE);
    err = claw_attachment_store_check_mutation_absolute("/../../escape", false);
    assert(err == ESP_ERR_INVALID_STATE);
    claw_attachment_store_close();
    puts("PASS: manifest-aware mutation predicate covers tracked/self/unrelated paths");
}

static void test_telegram_and_durability(const char *base)
{
    char root[256], file[320], telegram_dir[320];
    char *error = NULL;
    claw_media_prepared_t prepared = {0};
    claw_utils_file_identity_t identity = {0};
    claw_attachment_manifest_status_t status;
    esp_err_t err;

    root_path(root, sizeof(root), base, "telegram");
    data_path(file, sizeof(file), root,
              "/inbox/telegram/chat/telegram_photo.png");
    snprintf(telegram_dir, sizeof(telegram_dir), "%s/inbox/telegram/chat", root);

    err = claw_attachment_store_open(root);
    assert(err == ESP_OK);
    make_child_dir(root, "/inbox");
    make_child_dir(root, "/inbox/telegram");
    make_child_dir(root, "/inbox/telegram/chat");
    write_file(file, TEST_PNG, sizeof(TEST_PNG));

    err = claw_attachment_store_track_file_absolute(
        file, CLAW_ATTACHMENT_MANIFEST_OWNER_TELEGRAM, "tg-session", "tg-message",
        false, true, TEST_NOW_MS, &identity);
    assert(err == ESP_OK);
    err = claw_attachment_store_verify_absolute(file, &status);
    assert(err == ESP_OK && status == CLAW_ATTACHMENT_MANIFEST_OK);
    err = prepare_local(file, "image/png", &prepared, &error);
    assert(err == ESP_OK);
    claw_media_prepared_free(&prepared);
    free(error);
    error = NULL;

    /* Reopen the store: the record must survive through the durable file. */
    claw_attachment_store_close();
    err = claw_attachment_store_open(root);
    assert(err == ESP_OK);
    assert(claw_attachment_store_count() == 1);
    err = claw_attachment_store_verify_bytes_absolute(
        file, TEST_PNG, sizeof(TEST_PNG), &status);
    assert(err == ESP_OK && status == CLAW_ATTACHMENT_MANIFEST_OK);

    /* A changed Telegram image is rejected before analysis. */
    {
        uint8_t changed[sizeof(TEST_PNG)];
        memcpy(changed, TEST_PNG, sizeof(TEST_PNG));
        changed[0] = 0x00;
        write_file(file, changed, sizeof(changed));
        err = prepare_local(file, "image/png", &prepared, &error);
        assert(err == ESP_ERR_INVALID_STATE);
        assert(error && strstr(error, "changed"));
        free(error);
        error = NULL;
    }

    /* Releasing the disposable photo also releases its metadata. */
    assert(remove(file) == 0);
    err = claw_attachment_store_forget_absolute(file);
    assert(err == ESP_OK);
    assert(claw_attachment_store_count() == 0);
    claw_attachment_store_close();
    puts("PASS: Telegram-owned identity verifies before media and survives reopen");
}

static void test_store_batch_and_limits(const char *base)
{
    char root[256], one[320], two[320];
    claw_utils_file_identity_t identities[2] = {0};
    const char *paths[2];
    claw_attachment_manifest_status_t status;
    esp_err_t err;

    root_path(root, sizeof(root), base, "batch");
    data_path(one, sizeof(one), root, "/inbox/webim/one.png");
    data_path(two, sizeof(two), root, "/inbox/webim/two.png");
    make_child_dir(root, "/inbox");
    make_child_dir(root, "/inbox/webim");
    write_file(one, TEST_PNG, sizeof(TEST_PNG));
    write_file(two, TEST_PNG, sizeof(TEST_PNG));
    err = claw_attachment_store_open(root);
    assert(err == ESP_OK);
    err = claw_attachment_manifest_measure_path(one, &identities[0].size,
                                                identities[0].sha256);
    assert(err == ESP_OK);
    err = claw_attachment_manifest_measure_path(two, &identities[1].size,
                                                identities[1].sha256);
    assert(err == ESP_OK);
    paths[0] = "/inbox/webim/one.png";
    paths[1] = "/inbox/webim/two.png";
    err = claw_attachment_store_track_relative_batch(
        paths, identities, 2, CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM,
        "session", "message", true, true, TEST_NOW_MS);
    assert(err == ESP_OK);
    assert(claw_attachment_store_count() == 2);
    err = claw_attachment_store_mark_accepted_relative_batch(paths, 2,
                                                              TEST_NOW_MS);
    assert(err == ESP_OK);
    err = claw_attachment_store_verify_relative(paths[0], &status);
    assert(err == ESP_OK && status == CLAW_ATTACHMENT_MANIFEST_OK);
    assert(claw_attachment_store_promote_interrupted_webim(
               TEST_NOW_MS + 1, NULL) == ESP_OK);
    claw_attachment_store_close();
    puts("PASS: Web Chat batch acceptance and identity verification");
}

int main(void)
{
    char base[] = "/tmp/claw-attachment-consumers-XXXXXX";
    char *directory = mkdtemp(base);

    assert(directory);
    test_media_identity(base);
    test_history_annotation();
    test_history_cap();
    test_mutation_predicate(base);
    test_telegram_and_durability(base);
    test_store_batch_and_limits(base);
    remove_tree(base);
    puts("PASS: attachment consumers host regression");
    return 0;
}
