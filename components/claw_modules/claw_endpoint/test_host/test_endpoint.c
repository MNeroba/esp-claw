/* Host regression tests execute the production endpoint, HTTP and LLM backends. */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "claw_endpoint.h"
#include "claw_http.h"
#include "claw_llm_registry.h"
#include "llm/claw_llm_runtime.h"
#include "llm/claw_llm_http_transport.h"
#include "llm/claw_llm_reservation.h"
#include "llm/media/claw_media_pipeline.h"
#include "claw_paths.h"

static int64_t now_ms;
static int64_t cancel_at;
static bool cancelled;
static unsigned http_attempts;
static unsigned acquires;
static int64_t acquire_deadline;
static bool reject_once, reject_always, fail_acquire, cancel_in_acquire;
static bool redirect_once, redirect_always, stall_retry_read;
static unsigned first_attempt_ms;
static const char *reply;
static char last_url[256], last_auth[128], last_key[128], last_version[64];
static bool capture_body;
static char *last_body;
static size_t json_allocations, json_fail_at, json_request_allocations;
static size_t image_string_allocation_size, image_string_allocations;
static bool track_json_ownership;
static void *json_owned[512];
static size_t json_owned_count;
static enum { NORMAL, STALL_OPEN, STALL_WRITE, STALL_HEADERS, STALL_READ } stall;

struct mock_http_client {
    char *url;
    char auth[128], key[128], version[64];
    const char *reply;
    size_t read;
    int status;
    int timeout;
    char *body;
    size_t body_size, body_written;
};

static bool json_forget_owned(const void *pointer)
{
    for (size_t i = 0; pointer && i < json_owned_count; i++) {
        if (json_owned[i] == pointer) {
            json_owned[i] = json_owned[--json_owned_count];
            return true;
        }
    }
    return false;
}

static void json_test_free(void *pointer)
{
    (void)json_forget_owned(pointer);
    free(pointer);
}

static void *json_test_allocate(size_t size)
{
    json_allocations++;
    if (size == image_string_allocation_size) image_string_allocations++;
    if (json_fail_at && json_allocations == json_fail_at) return NULL;
    void *pointer = malloc(size);
    if (pointer && track_json_ownership) {
        assert(json_owned_count < sizeof(json_owned) / sizeof(json_owned[0]));
        json_owned[json_owned_count++] = pointer;
    }
    return pointer;
}

int64_t esp_timer_get_time(void) { return now_ms * 1000; }
const char *esp_err_to_name(esp_err_t err) { return "mock-error"; }
esp_err_t esp_crt_bundle_attach(void *ctx) { return ESP_OK; }
void vTaskDelay(uint32_t ticks)
{
    now_ms += ticks;
    if (cancel_at && now_ms >= cancel_at) cancelled = true;
}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    assert(config->is_async && !config->keep_alive_enable);
    struct mock_http_client *client = calloc(1, sizeof(*client));
    assert(client);
    client->url = strdup(config->url);
    client->timeout = config->timeout_ms;
    return client;
}
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client)
{
    strlcpy(last_url, client->url, sizeof(last_url));
    strlcpy(last_auth, client->auth, sizeof(last_auth));
    strlcpy(last_key, client->key, sizeof(last_key));
    strlcpy(last_version, client->version, sizeof(last_version));
    if (client->body) {
        free(last_body);
        last_body = client->body;
    }
    free(client->url);
    free(client);
    return ESP_OK;
}
esp_err_t esp_http_client_set_method(esp_http_client_handle_t c, int m) { return ESP_OK; }
esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t c, int timeout)
{
    assert(timeout > 0);
    c->timeout = timeout;
    return ESP_OK;
}
esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *name, const char *value)
{
    if (!strcasecmp(name, "Authorization")) strlcpy(c->auth, value, sizeof(c->auth));
    if (!strcasecmp(name, "x-api-key")) strlcpy(c->key, value, sizeof(c->key));
    if (!strcasecmp(name, "anthropic-version")) strlcpy(c->version, value, sizeof(c->version));
    return ESP_OK;
}
esp_err_t esp_http_client_open(esp_http_client_handle_t c, int size)
{
    if (stall == STALL_OPEN) return ESP_ERR_HTTP_EAGAIN;
    json_request_allocations = json_allocations;
    if (capture_body) {
        assert(size >= 0);
        free(c->body);
        c->body_size = (size_t)size;
        c->body_written = 0;
        c->body = calloc(1, c->body_size + 1);
        assert(c->body);
    }
    http_attempts++;
    if (http_attempts == 1) vTaskDelay(first_attempt_ms);
    c->status = reject_always || (reject_once && http_attempts == 1) ? 401 : 200;
    if (redirect_always || (redirect_once && http_attempts == 1)) c->status = 302;
    c->reply = c->status == 401 ? "{\"error\":{\"message\":\"rejected\"}}" : reply;
    if (c->status == 302) c->reply = "redirect response body";
    return ESP_OK;
}
esp_err_t esp_http_client_set_redirection(esp_http_client_handle_t c)
{
    free(c->url); c->url = strdup("https://redirect.test/v1/chat/completions"); return ESP_OK;
}
esp_err_t esp_http_client_close(esp_http_client_handle_t c)
{
    c->read = 0; c->status = 0; return ESP_OK;
}
int esp_http_client_write(esp_http_client_handle_t c, const char *data, int size)
{
    /* A serialized request is deliberately handed to the transport and freed
     * by its caller with free(), outside cJSON's hooks. Track that transfer
     * separately from tree nodes, which must already have been deleted. */
    if (track_json_ownership) (void)json_forget_owned(data);
    int written = stall == STALL_WRITE ? 0 : (size > 13 ? 13 : size);
    if (c->body) {
        assert(written >= 0 && c->body_written + (size_t)written <= c->body_size);
        memcpy(c->body + c->body_written, data, (size_t)written);
        c->body_written += (size_t)written;
    }
    return written;
}
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t c)
{
    return stall == STALL_HEADERS ? -ESP_ERR_HTTP_EAGAIN : (int64_t)strlen(c->reply);
}
int esp_http_client_read(esp_http_client_handle_t c, char *data, int size)
{
    if (stall == STALL_READ || (stall_retry_read && http_attempts > 1)) return -ESP_ERR_HTTP_EAGAIN;
    size_t count = strlen(c->reply) - c->read;
    if (count > (size_t)size) count = size;
    memcpy(data, c->reply + c->read, count);
    c->read += count;
    return count;
}
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t c)
{
    /* Simulate fetch_headers reading the complete response into the SDK cache.
     * The transport must still drain it, even though this predicate is true. */
    return stall != STALL_READ && !(stall_retry_read && http_attempts > 1);
}
int esp_http_client_get_status_code(esp_http_client_handle_t c) { return c->status; }

typedef struct { uint32_t generation; } dynamic_t;
static bool dynamic_configured(const claw_endpoint_config_t *config) { return true; }
static esp_err_t dynamic_create(const claw_endpoint_config_t *config, void **out)
{
    dynamic_t *ctx = calloc(1, sizeof(*ctx));
    assert(ctx);
    ctx->generation = 1;
    *out = ctx;
    return ESP_OK;
}
static esp_err_t dynamic_acquire(void *ctx, const claw_endpoint_request_t *request, claw_endpoint_resolved_t *out)
{
    dynamic_t *state = ctx;
    if (acquires++) assert(request->deadline_ms == acquire_deadline);
    else acquire_deadline = request->deadline_ms;
    char key[32];
    snprintf(key, sizeof(key), "dynamic-%u", state->generation);
    assert(claw_endpoint_resolved_set_url(out, "https://dynamic.test/v1") == ESP_OK);
    assert(claw_endpoint_resolved_add_header(out, "X-API-Key", key) == ESP_OK);
    out->credential_id = state->generation;
    if (cancel_in_acquire) cancelled = true;
    return fail_acquire ? ESP_FAIL : ESP_OK;
}
static bool dynamic_report(void *ctx, const claw_endpoint_resolved_t *resolved, claw_endpoint_outcome_t outcome)
{
    dynamic_t *state = ctx;
    if (outcome != CLAW_ENDPOINT_OUTCOME_REJECTED) return false;
    if (state->generation == resolved->credential_id) state->generation++;
    return true;
}
static const claw_endpoint_provider_ops_t dynamic_ops = {
    .is_configured = dynamic_configured, .create = dynamic_create,
    .acquire = dynamic_acquire, .report = dynamic_report, .destroy = free,
};
static void reset(void)
{
    now_ms = cancel_at = acquire_deadline = 0;
    cancelled = reject_once = reject_always = fail_acquire = cancel_in_acquire = false;
    redirect_once = redirect_always = stall_retry_read = false;
    first_attempt_ms = 0;
    http_attempts = acquires = 0;
    stall = NORMAL;
    reply = "{\"ok\":true}";
    last_url[0] = last_auth[0] = last_key[0] = last_version[0] = 0;
    capture_body = false;
    free(last_body);
    last_body = NULL;
    json_allocations = json_fail_at = json_request_allocations = 0;
    image_string_allocation_size = image_string_allocations = 0;
    assert(!claw_llm_heavy_owned_by_current_task());
}
static claw_endpoint_handle_t dynamic_endpoint(void)
{
    claw_endpoint_handle_t endpoint = NULL;
    assert(claw_endpoint_create("test-dynamic", &(claw_endpoint_config_t){0}, &endpoint) == ESP_OK);
    return endpoint;
}
static esp_err_t post(claw_endpoint_handle_t endpoint, const claw_llm_http_header_t *headers, size_t count)
{
    claw_llm_http_json_request_t request = {
        .body = "{}", .timeout_ms = 20, .abort_flag = &cancelled,
        .headers = headers, .header_count = count,
    };
    claw_llm_http_response_t response = {0};
    char *error = NULL;
    esp_err_t err = claw_llm_http_post_endpoint(endpoint, "/chat/completions", &request, &response, &error);
    if (err == ESP_OK) assert(!strcmp(response.body, reply));
    claw_llm_http_response_free(&response);
    free(error);
    return err;
}
static void test_static_auth(void)
{
    const char *schemes[] = { "bearer", "api-key", "none" };
    for (size_t i = 0; i < 3; i++) {
        reset();
        char key[] = "secret";
        char url[] = "https://static.test/v1";
        claw_endpoint_config_t config = {.base_url = url, .api_key = i == 2 ? NULL : key, .auth_type = schemes[i]};
        claw_endpoint_handle_t endpoint = NULL;
        assert(claw_endpoint_is_configured(NULL, &config));
        assert(claw_endpoint_create(NULL, &config, &endpoint) == ESP_OK);
        key[0] = url[0] = 'X';
        assert(post(endpoint, NULL, 0) == ESP_OK);
        assert(!strcmp(last_url, "https://static.test/v1/chat/completions"));
        assert(!strcmp(last_auth, i == 0 ? "Bearer secret" : ""));
        assert(!strcmp(last_key, i == 1 ? "secret" : ""));
        claw_endpoint_delete(endpoint);
    }
    claw_endpoint_config_t invalid = {.base_url = "https://test", .api_key = "key", .auth_type = "invalid"};
    claw_endpoint_handle_t endpoint = NULL;
    assert(!claw_endpoint_is_configured(NULL, &invalid));
    assert(claw_endpoint_create(NULL, &invalid, &endpoint) == ESP_ERR_INVALID_ARG);
    assert(endpoint == NULL);
}
static void test_unknown_registry_ids_fail_runtime(void)
{
    claw_llm_runtime_config_t config = {
        .backend_type = "not_registered",
        .model = "test",
        .base_url = "https://example.test",
        .api_key = "test-key",
    };
    claw_llm_runtime_t *runtime = NULL;
    char *error = NULL;

    assert(claw_llm_runtime_init(&runtime, &config, &error) == ESP_ERR_NOT_SUPPORTED);
    assert(runtime == NULL);
    assert(error && strstr(error, "Unknown LLM backend type"));
    free(error);

    config.backend_type = "openai_compatible";
    config.endpoint_provider = "not_registered";
    error = NULL;
    assert(claw_llm_runtime_init(&runtime, &config, &error) == ESP_ERR_NOT_FOUND);
    assert(runtime == NULL);
    assert(error && strstr(error, "Unknown LLM endpoint provider"));
    free(error);
}

static void test_runtime_protocols(void)
{
    const char *backends[] = {"openai_compatible", "openai_responses", "anthropic_compatible"};
    const char *replies[] = {
        "{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"hello\"}}]}",
        "{\"output\":[{\"type\":\"message\",\"content\":[{\"type\":\"output_text\",\"text\":\"hello\"}]}]}",
        "{\"content\":[{\"type\":\"text\",\"text\":\"hello\"}]}",
    };
    for (size_t i = 0; i < 3; i++) {
        reset();
        reply = replies[i];
        claw_llm_runtime_config_t config = {
            .backend_type = backends[i], .endpoint_provider = "test-dynamic",
            .model = "test", .timeout_ms = 100,
        };
        assert(claw_llm_runtime_endpoint_is_configured(&config));
        claw_llm_runtime_t *runtime = NULL;
        char *error = NULL;
        assert(claw_llm_runtime_init(&runtime, &config, &error) == ESP_OK);
        claw_llm_chat_request_t request = {.system_prompt = "test", .messages = cJSON_Parse("[{\"role\":\"user\",\"content\":\"Hi\"}]")};
        claw_llm_response_t response = {0};
        esp_err_t result = claw_llm_runtime_chat(runtime, &request, &response, &error);
        if (result != ESP_OK) fprintf(stderr, "%s: %s (%d)\n", backends[i], error ? error : "no detail", result);
        assert(result == ESP_OK);
        assert(!strcmp(response.text, "hello"));
        assert(!strcmp(last_key, "dynamic-1"));
        assert(!last_auth[0]);
        if (i == 2) assert(!strcmp(last_version, "2023-06-01"));
        claw_llm_response_free(&response);
        cJSON_Delete(request.messages);
        free(error);
        claw_llm_runtime_deinit(runtime);
    }
}
static void test_retry_cancel_and_cleanup(void)
{
    reset();
    claw_endpoint_handle_t endpoint = dynamic_endpoint();
    reject_once = true;
    assert(post(endpoint, NULL, 0) == ESP_OK);
    assert(http_attempts == 2 && acquires == 2 && !strcmp(last_key, "dynamic-2"));
    claw_endpoint_delete(endpoint);

    reset(); endpoint = dynamic_endpoint(); reject_once = true;
    first_attempt_ms = 6; stall_retry_read = true;
    assert(post(endpoint, NULL, 0) == ESP_ERR_TIMEOUT);
    assert(http_attempts == 2 && acquires == 2 && now_ms == 20);
    claw_endpoint_delete(endpoint);

    reset(); endpoint = dynamic_endpoint(); redirect_once = true;
    assert(post(endpoint, NULL, 0) == ESP_OK);
    assert(http_attempts == 2 && acquires == 1);
    assert(!strcmp(last_url, "https://redirect.test/v1/chat/completions"));
    claw_endpoint_delete(endpoint);

    reset(); endpoint = dynamic_endpoint(); redirect_always = true;
    assert(post(endpoint, NULL, 0) == ESP_ERR_HTTP_MAX_REDIRECT);
    assert(http_attempts == 11 && acquires == 1);
    claw_endpoint_delete(endpoint);

    reset(); endpoint = dynamic_endpoint(); reject_always = true;
    assert(post(endpoint, NULL, 0) == CLAW_ENDPOINT_ERR_CREDENTIAL_REJECTED);
    assert(http_attempts == 2 && acquires == 2);
    claw_endpoint_delete(endpoint);

    reset(); endpoint = dynamic_endpoint();
    claw_llm_http_header_t conflict = {.name = "x-api-key", .value = "backend-key"};
    assert(post(endpoint, &conflict, 1) == ESP_ERR_INVALID_ARG);
    assert(http_attempts == 0);
    claw_endpoint_delete(endpoint);

    for (int mode = STALL_OPEN; mode <= STALL_READ; mode++) {
        reset(); endpoint = dynamic_endpoint(); stall = mode;
        assert(post(endpoint, NULL, 0) == ESP_ERR_TIMEOUT);
        assert(now_ms == 20 && http_attempts <= 1);
        claw_endpoint_delete(endpoint);
    }
    reset(); endpoint = dynamic_endpoint(); stall = STALL_READ; cancel_at = 7;
    assert(post(endpoint, NULL, 0) == CLAW_ENDPOINT_ERR_CANCELLED);
    assert(now_ms == 7);
    claw_endpoint_delete(endpoint);

    reset(); endpoint = dynamic_endpoint(); cancelled = true;
    assert(post(endpoint, NULL, 0) == CLAW_ENDPOINT_ERR_CANCELLED);
    assert(acquires == 0 && http_attempts == 0);
    claw_endpoint_delete(endpoint);

    reset(); endpoint = dynamic_endpoint(); cancel_in_acquire = true;
    assert(post(endpoint, NULL, 0) == CLAW_ENDPOINT_ERR_CANCELLED);
    assert(http_attempts == 0);
    claw_endpoint_delete(endpoint);

    reset(); endpoint = dynamic_endpoint(); fail_acquire = true;
    claw_endpoint_request_t request;
    claw_endpoint_request_init(&request, 100, NULL, NULL);
    claw_endpoint_resolved_t resolved = {0};
    assert(claw_endpoint_acquire(endpoint, &request, &resolved) == ESP_FAIL);
    assert(!resolved.url && !resolved.header_count);
    claw_endpoint_resolved_free(&resolved);
    claw_endpoint_delete(endpoint);
}

/* --- media pipeline: inline bytes, validation, limits, cleanup --------------- */

static const uint8_t TEST_PNG[] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
static const uint8_t TEST_JPEG[] = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10};

static void prepare_inline(const uint8_t *bytes, size_t count, const char *mime,
                           bool remote_only, size_t limit,
                           claw_media_prepared_t *out, esp_err_t *err_out)
{
    claw_media_asset_t asset = {
        .kind = CLAW_MEDIA_ASSET_KIND_INLINE_BYTES,
        .bytes = bytes,
        .byte_count = count,
        .mime_type = mime,
    };
    claw_llm_model_profile_t profile = {.image_remote_url_only = remote_only};
    char *error = NULL;

    *err_out = claw_media_prepare_asset(&asset, &profile, limit, out, &error);
    free(error);
}

static void test_media_pipeline(void)
{
    claw_media_prepared_t prepared = {0};
    esp_err_t err;

    /* A PNG header becomes a data URL with exactly the expected Base64 payload. */
    prepare_inline(TEST_PNG, sizeof(TEST_PNG), "image/png", false, 1024, &prepared, &err);
    assert(err == ESP_OK);
    assert(prepared.kind == CLAW_MEDIA_PREPARED_KIND_DATA_URL);
    assert(!strcmp(prepared.payload, "data:image/png;base64,iVBORw0KGgo="));
    assert(prepared.original_size == sizeof(TEST_PNG));
    assert(!strcmp(prepared.mime_type, "image/png"));
    claw_media_prepared_free(&prepared);
    assert(prepared.payload == NULL);

    /* The configured image limit is enforced before any encoding. */
    prepare_inline(TEST_PNG, sizeof(TEST_PNG), "image/png", false, 4, &prepared, &err);
    assert(err == ESP_ERR_INVALID_SIZE);
    assert(prepared.payload == NULL);

    /* Declared MIME contradicting the magic bytes is rejected. */
    prepare_inline(TEST_JPEG, sizeof(TEST_JPEG), "image/png", false, 1024, &prepared, &err);
    assert(err == ESP_ERR_INVALID_ARG);
    assert(prepared.payload == NULL);

    /* Unsupported container type. */
    prepare_inline(TEST_PNG, sizeof(TEST_PNG), "image/bmp", false, 1024, &prepared, &err);
    assert(err == ESP_ERR_NOT_SUPPORTED);

    /* Profiles that only accept remote URLs refuse inline data. */
    prepare_inline(TEST_PNG, sizeof(TEST_PNG), "image/png", true, 1024, &prepared, &err);
    assert(err == ESP_ERR_NOT_SUPPORTED);

    /* Empty payload and missing MIME type. */
    prepare_inline(TEST_PNG, 0, "image/png", false, 1024, &prepared, &err);
    assert(err == ESP_ERR_INVALID_ARG);
    prepare_inline(TEST_PNG, sizeof(TEST_PNG), NULL, false, 1024, &prepared, &err);
    assert(err == ESP_ERR_INVALID_ARG);

    /* A local file with the same bytes produces the same data URL. */
    const char *path = "/tmp/claw_media_test.png";
    FILE *file = fopen(path, "wb");
    assert(file);
    assert(fwrite(TEST_PNG, 1, sizeof(TEST_PNG), file) == sizeof(TEST_PNG));
    fclose(file);
    claw_media_asset_t local = {.kind = CLAW_MEDIA_ASSET_KIND_LOCAL_PATH,
                                .path = path, .mime_type = "image/png"};
    claw_llm_model_profile_t profile = {0};
    char *error = NULL;
    err = claw_media_prepare_asset(&local, &profile, 1024, &prepared, &error);
    assert(err == ESP_OK);
    assert(!strcmp(prepared.payload, "data:image/png;base64,iVBORw0KGgo="));
    claw_media_prepared_free(&prepared);
    free(error);
    remove(path);

    /* Remote URLs still pass through untouched. */
    claw_media_asset_t remote = {.kind = CLAW_MEDIA_ASSET_KIND_REMOTE_URL,
                                 .url = "https://example.test/cat.png"};
    err = claw_media_prepare_asset(&remote, &profile, 1024, &prepared, &error);
    assert(err == ESP_OK);
    assert(prepared.kind == CLAW_MEDIA_PREPARED_KIND_REMOTE_URL);
    assert(!strcmp(prepared.payload, "https://example.test/cat.png"));
    claw_media_prepared_free(&prepared);
    free(error);
}

/* Exercise the actual runtime/backend: the prepared image must survive JSON
 * serialization, all body fields must remain intact, and every failed cJSON
 * allocation before HTTP must clean up rather than send a partial request. */
static void test_media_request_ownership(void)
{
    claw_llm_runtime_config_t config = {
        .backend_type = "openai_compatible", .endpoint_provider = "test-dynamic",
        .model = "test", .timeout_ms = 100, .max_tokens = 512,
        .reasoning_effort = "low", .supports_vision = true,
        .image_max_bytes = 512 * 1024,
    };
    claw_llm_runtime_t *runtime = NULL;
    char *error = NULL;
    assert(claw_llm_runtime_init(&runtime, &config, &error) == ESP_OK);
    claw_media_asset_t asset = {
        .kind = CLAW_MEDIA_ASSET_KIND_INLINE_BYTES, .bytes = TEST_PNG,
        .byte_count = sizeof(TEST_PNG), .mime_type = "image/png",
    };
    claw_llm_media_request_t request = {
        .system_prompt = "System", .user_prompt = "Describe the image",
        .session_id = "test-vision", .media = &asset, .media_count = 1,
    };
    const char *expected = "{\"model\":\"test\",\"max_tokens\":512,\"reasoning_effort\":\"low\","
        "\"messages\":[{\"role\":\"system\",\"content\":\"System\"},"
        "{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"Describe the image\"},"
        "{\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/png;base64,iVBORw0KGgo=\"}}]}]}";
    const char *success_reply = "{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"hello\"}}]}";
    cJSON_Hooks hooks = {.malloc_fn = json_test_allocate, .free_fn = free};
    char *text = NULL;

    reset(); capture_body = true; reply = success_reply;
    cJSON_InitHooks(&hooks);
    assert(claw_llm_runtime_infer_media(runtime, &request, &text, &error) == ESP_OK);
    size_t request_allocations = json_request_allocations;
    cJSON_InitHooks(NULL);
    assert(request_allocations > 0);
    assert(text && !strcmp(text, "hello") && !error);
    assert(last_body && !strcmp(last_body, expected));
    free(text); text = NULL;

    for (size_t fail_at = 1; fail_at <= request_allocations; fail_at++) {
        reset(); reply = success_reply; json_fail_at = fail_at;
        cJSON_InitHooks(&hooks);
        esp_err_t err = claw_llm_runtime_infer_media(runtime, &request, &text, &error);
        cJSON_InitHooks(NULL);
        assert(err == ESP_ERR_NO_MEM && !text && error);
        assert(http_attempts == 0);
        assert(!claw_llm_heavy_owned_by_current_task());
        free(error); error = NULL;
    }

    /* Keep the same payload at production-sized inputs, with no cJSON-owned
     * allocation duplicating the full data URL. These are host scenarios,
     * not device peak-memory or latency measurements. */
    const size_t sizes[] = {128 * 1024, 256 * 1024, 512 * 1024};
    const char *prefix = "data:image/png;base64,";
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        uint8_t *bytes = calloc(1, sizes[i]);
        assert(bytes);
        memcpy(bytes, TEST_PNG, sizeof(TEST_PNG));
        asset.bytes = bytes;
        asset.byte_count = sizes[i];
        size_t encoded = ((sizes[i] + 2) / 3) * 4;
        size_t padding = (3 - sizes[i] % 3) % 3;
        reset(); capture_body = true; reply = success_reply;
        image_string_allocation_size = strlen(prefix) + encoded + 1;
        cJSON_InitHooks(&hooks);
        assert(claw_llm_runtime_infer_media(runtime, &request, &text, &error) == ESP_OK);
        cJSON_InitHooks(NULL);
        assert(!image_string_allocations);
        assert(text && !strcmp(text, "hello") && !error);
        cJSON *body = cJSON_Parse(last_body);
        assert(body);
        cJSON *messages = cJSON_GetObjectItem(body, "messages");
        cJSON *content = cJSON_GetObjectItem(cJSON_GetArrayItem(messages, 1), "content");
        cJSON *image = cJSON_GetObjectItem(cJSON_GetArrayItem(content, 1), "image_url");
        const char *url = cJSON_GetStringValue(cJSON_GetObjectItem(image, "url"));
        assert(url && strlen(url) == strlen(prefix) + encoded);
        assert(!strncmp(url, prefix, strlen(prefix)));
        const char *data = url + strlen(prefix);
        assert(!strncmp(data, "iVBORw0KGgoA", 12));
        for (size_t j = 12; j < encoded - padding; j++) assert(data[j] == 'A');
        for (size_t j = encoded - padding; j < encoded; j++) assert(data[j] == '=');
        cJSON_Delete(body);
        free(bytes); free(text); text = NULL;
    }

    reset(); capture_body = true; reply = success_reply;
    asset = (claw_media_asset_t){.kind = CLAW_MEDIA_ASSET_KIND_REMOTE_URL,
                               .url = "https://example.test/cat.png"};
    assert(claw_llm_runtime_infer_media(runtime, &request, &text, &error) == ESP_OK);
    assert(text && !strcmp(text, "hello") && !error);
    assert(strstr(last_body, "\"url\":\"https://example.test/cat.png\""));
    free(text);
    claw_llm_runtime_deinit(runtime);
    reset();
    printf("PASS: media JSON equivalence, %zu allocation failures, 128/256/512 KiB payload ownership, remote URL\n",
           request_allocations);
}

/* LLM-01: every backend must publish media text only from a completed,
 * tool-free response. Partial (truncated), tool-bearing, empty and malformed
 * payloads are explicit bounded errors, while normal chat still reports a
 * partial answer through claw_llm_response_t::incomplete. */
static void test_media_result_guards(void)
{
    enum { GUARD_COMPATIBLE, GUARD_ANTHROPIC, GUARD_RESPONSES, GUARD_BACKEND_COUNT };
    static const char *const backends[GUARD_BACKEND_COUNT] = {
        "openai_compatible", "anthropic_compatible", "openai_responses",
    };
    static const char *const final_replies[GUARD_BACKEND_COUNT] = {
        "{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"hello\"}}]}",
        "{\"content\":[{\"type\":\"text\",\"text\":\"hello\"}],\"stop_reason\":\"end_turn\"}",
        ("{\"status\":\"completed\",\"output\":[{\"type\":\"message\","
        "\"content\":[{\"type\":\"output_text\",\"text\":\"hello\"}]}]}"),
    };
    static const char *const partial_replies[GUARD_BACKEND_COUNT] = {
        ("{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"partial\"},"
        "\"finish_reason\":\"length\"}]}"),
        "{\"content\":[{\"type\":\"text\",\"text\":\"partial\"}],\"stop_reason\":\"max_tokens\"}",
        ("{\"status\":\"incomplete\",\"incomplete_details\":{\"reason\":\"max_output_tokens\"},"
        "\"output\":[{\"type\":\"message\",\"content\":[{\"type\":\"output_text\","
        "\"text\":\"partial\"}]}]}"),
    };
    static const char *const tool_replies[GUARD_BACKEND_COUNT] = {
        ("{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"hello\","
        "\"tool_calls\":[{\"id\":\"call_1\",\"type\":\"function\","
        "\"function\":{\"name\":\"test_tool\",\"arguments\":\"{}\"}}]},"
        "\"finish_reason\":\"tool_calls\"}]}"),
        "{\"content\":[{\"type\":\"text\",\"text\":\"hello\"},{\"type\":\"tool_use\","
        "\"id\":\"toolu_1\",\"name\":\"test_tool\",\"input\":{}}],"
        "\"stop_reason\":\"tool_use\"}",
        ("{\"status\":\"completed\",\"output\":[{\"type\":\"message\",\"content\":["
        "{\"type\":\"output_text\",\"text\":\"hello\"}]},{\"type\":\"function_call\","
        "\"call_id\":\"call_1\",\"name\":\"test_tool\",\"arguments\":\"{}\"}]}"),
    };
    static const char *const empty_replies[GUARD_BACKEND_COUNT] = {
        "{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"\"}}]}",
        "{\"content\":[{\"type\":\"text\",\"text\":\"\"}],\"stop_reason\":\"end_turn\"}",
        "{\"status\":\"completed\",\"output\":[]}",
    };
    const char *malformed_reply = "{\"unexpected\":true}";

    for (int i = 0; i < GUARD_BACKEND_COUNT; i++) {
        reset();
        claw_llm_runtime_config_t config = {
            .backend_type = backends[i], .endpoint_provider = "test-dynamic",
            .model = "test", .timeout_ms = 100, .supports_vision = true,
            .image_max_bytes = 512 * 1024,
        };
        claw_llm_runtime_t *runtime = NULL;
        char *error = NULL;
        assert(claw_llm_runtime_init(&runtime, &config, &error) == ESP_OK);
        claw_media_asset_t asset = {
            .kind = CLAW_MEDIA_ASSET_KIND_INLINE_BYTES, .bytes = TEST_PNG,
            .byte_count = sizeof(TEST_PNG), .mime_type = "image/png",
        };
        claw_llm_media_request_t media = {
            .system_prompt = "System", .user_prompt = "Describe the image",
            .session_id = "test-vision", .media = &asset, .media_count = 1,
        };
        char *text = NULL;

        /* A completed, tool-free answer is still published verbatim. */
        reset(); reply = final_replies[i];
        assert(claw_llm_runtime_infer_media(runtime, &media, &text, &error) == ESP_OK);
        assert(text && !strcmp(text, "hello") && !error);
        free(text); text = NULL;

        /* Truncated text is not a final observation on any backend. */
        reset(); reply = partial_replies[i];
        assert(claw_llm_runtime_infer_media(runtime, &media, &text, &error) == ESP_FAIL);
        assert(!text && error && error[0]);
        free(error); error = NULL;

        /* Tool-bearing output is not a final observation either. */
        reset(); reply = tool_replies[i];
        assert(claw_llm_runtime_infer_media(runtime, &media, &text, &error) == ESP_FAIL);
        assert(!text && error && error[0]);
        free(error); error = NULL;

        /* Empty and malformed provider payloads remain rejected. */
        reset(); reply = empty_replies[i];
        assert(claw_llm_runtime_infer_media(runtime, &media, &text, &error) == ESP_FAIL);
        assert(!text && error && error[0]);
        free(error); error = NULL;

        reset(); reply = malformed_reply;
        assert(claw_llm_runtime_infer_media(runtime, &media, &text, &error) == ESP_FAIL);
        assert(!text && error && error[0]);
        free(error); error = NULL;

        /* Normal chat still accepts and exposes a partial answer. */
        reset(); reply = partial_replies[i];
        claw_llm_chat_request_t chat = {
            .system_prompt = "test",
            .messages = cJSON_Parse("[{\"role\":\"user\",\"content\":\"Hi\"}]"),
        };
        assert(chat.messages);
        claw_llm_response_t response = {0};
        assert(claw_llm_runtime_chat(runtime, &chat, &response, &error) == ESP_OK);
        assert(response.incomplete && response.text && !strcmp(response.text, "partial"));
        claw_llm_response_free(&response);
        cJSON_Delete(chat.messages);
        free(error); error = NULL;

        /* Normal chat still surfaces tool calls for the agent loop. */
        reset(); reply = tool_replies[i];
        chat.messages = cJSON_Parse("[{\"role\":\"user\",\"content\":\"Hi\"}]");
        assert(chat.messages);
        assert(claw_llm_runtime_chat(runtime, &chat, &response, &error) == ESP_OK);
        assert(response.tool_call_count == 1 && !response.incomplete);
        claw_llm_response_free(&response);
        cJSON_Delete(chat.messages);
        free(error);

        claw_llm_runtime_deinit(runtime);
    }
    reset();
    puts("PASS: media guards reject incomplete/tool-bearing/empty/malformed results on all three backends");
}

/* Ordinary and Web Chat requests share one body builder. A failed field or
 * ownership transfer must never send a partial request or leak its JSON tree. */
static void test_chat_request_ownership(void)
{
    const char *success_reply = "{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"hello\"}}]}";
    const char *tools = "[{\"type\":\"function\",\"function\":{\"name\":\"test_tool\",\"parameters\":{\"type\":\"object\"}}}]";
    const char *expected_plain = "{\"model\":\"test\",\"max_tokens\":128,\"reasoning_effort\":\"low\","
        "\"messages\":[{\"role\":\"system\",\"content\":\"System\"},{\"role\":\"user\",\"content\":\"Hello\"}],"
        "\"tools\":[{\"type\":\"function\",\"function\":{\"name\":\"test_tool\",\"parameters\":{\"type\":\"object\"}}}]}";
    const char *expected_image = "{\"model\":\"test\",\"max_tokens\":128,\"reasoning_effort\":\"low\","
        "\"messages\":[{\"role\":\"system\",\"content\":\"System\"},{\"role\":\"user\",\"content\":["
        "{\"type\":\"text\",\"text\":\"Describe the image\"},{\"type\":\"image_url\",\"image_url\":{"
        "\"url\":\"data:image/png;base64,iVBORw0KGgo=\"}}]}],"
        "\"tools\":[{\"type\":\"function\",\"function\":{\"name\":\"test_tool\",\"parameters\":{\"type\":\"object\"}}}]}";
    claw_llm_runtime_config_t config = {
        .backend_type = "openai_compatible", .endpoint_provider = "test-dynamic",
        .model = "test", .timeout_ms = 100, .max_tokens = 512,
        .reasoning_effort = "low", .supports_tools = true, .supports_vision = true,
        .image_max_bytes = 512 * 1024,
    };
    claw_llm_runtime_t *runtime = NULL;
    char *error = NULL;
    assert(claw_llm_runtime_init(&runtime, &config, &error) == ESP_OK);
    char directory[] = "/tmp/claw-chat-XXXXXX";
    assert(mkdtemp(directory));
    assert(claw_paths_set(CLAW_PATH_DATA, directory) == ESP_OK);
    char inbox[96], images[96], path[128];
    snprintf(inbox, sizeof(inbox), "%s/inbox", directory);
    snprintf(images, sizeof(images), "%s/inbox/webim", directory);
    snprintf(path, sizeof(path), "%s/test.png", images);
    assert(mkdir(inbox, 0700) == 0 && mkdir(images, 0700) == 0);
    FILE *file = fopen(path, "wb");
    assert(file && fwrite(TEST_PNG, 1, sizeof(TEST_PNG), file) == sizeof(TEST_PNG));
    assert(fclose(file) == 0);
    cJSON *image_input = cJSON_CreateObject();
    cJSON *paths = cJSON_AddArrayToObject(image_input, "paths");
    assert(paths && cJSON_AddItemToArray(paths, cJSON_CreateString(path)));
    assert(cJSON_AddStringToObject(image_input, "prompt", "Describe the image"));
    claw_llm_chat_request_t request = {
        .system_prompt = "System", .messages = cJSON_Parse("[{\"role\":\"user\",\"content\":\"Hello\"}]"),
        .session_id = "test-chat", .max_output_tokens = 128, .tools_json = tools,
        .image_message_index = 0,
    };
    assert(request.messages);
    cJSON_Hooks hooks = {.malloc_fn = json_test_allocate, .free_fn = json_test_free};
    size_t positions[2] = {0};

    for (unsigned with_image = 0; with_image < 2; with_image++) {
        request.image_input = with_image ? image_input : NULL;
        reset(); capture_body = true; reply = success_reply;
        track_json_ownership = true;
        cJSON_InitHooks(&hooks);
        claw_llm_response_t response = {0};
        assert(claw_llm_runtime_chat(runtime, &request, &response, &error) == ESP_OK);
        positions[with_image] = json_request_allocations;
        assert(last_body && !strcmp(last_body, with_image ? expected_image : expected_plain));
        assert(response.text && !strcmp(response.text, "hello") && !error);
        /* raw_message_json is the other documented cJSON string handoff. */
        if (response.raw_message_json) assert(json_forget_owned(response.raw_message_json));
        claw_llm_response_free(&response);
        assert(json_owned_count == 0);
        cJSON_InitHooks(NULL);
        track_json_ownership = false;

        for (size_t fail_at = 1; fail_at <= positions[with_image]; fail_at++) {
            reset(); reply = success_reply; json_fail_at = fail_at;
            track_json_ownership = true;
            cJSON_InitHooks(&hooks);
            esp_err_t err = claw_llm_runtime_chat(runtime, &request, &response, &error);
            if (err == ESP_OK || http_attempts || json_owned_count) {
                fprintf(stderr, "Chat image=%u allocation=%zu: err=%d HTTP=%u JSON live=%zu\n",
                        with_image, fail_at, err, http_attempts, json_owned_count);
            }
            assert(err != ESP_OK && !response.text && error);
            assert(http_attempts == 0 && json_owned_count == 0);
            assert(!claw_llm_heavy_owned_by_current_task());
            cJSON_InitHooks(NULL);
            track_json_ownership = false;
            free(error); error = NULL;
        }
    }
    cJSON_Delete(request.messages);
    cJSON_Delete(image_input);
    claw_llm_runtime_deinit(runtime);
    reset();
    assert(unlink(path) == 0 && rmdir(images) == 0 && rmdir(inbox) == 0 && rmdir(directory) == 0);
    printf("PASS: plain/Web Chat JSON parity, %zu/%zu allocation failures, no partial HTTP and balanced tree ownership\n",
           positions[0], positions[1]);
}

/* --- response ownership: every nested allocation is released ---------------- */

static void test_response_lifecycle(void)
{
    claw_llm_response_t response = {0};

    response.text = strdup("answer");
    response.reasoning_content = strdup("because");
    response.raw_message_json = strdup("{\"role\":\"assistant\"}");
    response.finish_reason = strdup("stop");
    response.tool_call_count = 2;
    response.tool_calls = calloc(response.tool_call_count, sizeof(*response.tool_calls));
    assert(response.tool_calls);
    for (size_t i = 0; i < response.tool_call_count; i++) {
        response.tool_calls[i].id = strdup("call-1");
        response.tool_calls[i].name = strdup("esp_claw_test");
        response.tool_calls[i].arguments_json = strdup("{\"ok\":true}");
    }
    claw_llm_response_free(&response);
    /* With LeakSanitizer enabled, surviving nested fields are reported as leaks.
     * The struct must also be reset independently of sanitizer availability. */
    static const claw_llm_response_t zero = {0};
    assert(memcmp(&response, &zero, sizeof(response)) == 0);
    /* Freeing twice must stay a no-op. */
    claw_llm_response_free(&response);
}

int main(void)
{
    /* The real backend registrations are linked in this harness, unlike the
     * focused registry-validation test that substitutes registration getters. */
    assert(claw_llm_backend_registry_count() == 3);
    assert(claw_llm_backend_registry_contains("openai_compatible"));
    assert(claw_llm_backend_registry_contains("openai_responses"));
    assert(claw_llm_backend_registry_contains("anthropic_compatible"));
    assert(!claw_llm_backend_registry_contains("test-dynamic"));
    assert(claw_endpoint_provider_registry_count() == 1);
    assert(claw_endpoint_provider_registry_contains(CLAW_ENDPOINT_PROVIDER_STATIC));

    assert(claw_endpoint_register_provider("test-dynamic", &dynamic_ops) == ESP_OK);
    assert(claw_endpoint_provider_registry_count() == 2);
    assert(claw_endpoint_provider_registry_contains("test-dynamic"));
    assert(strcmp(claw_endpoint_provider_registry_id_at(1), "test-dynamic") == 0);
    assert(claw_endpoint_provider_registry_id_at(2) == NULL);
    test_static_auth();
    test_unknown_registry_ids_fail_runtime();
    test_runtime_protocols();
    test_retry_cancel_and_cleanup();
    test_media_pipeline();
    test_media_request_ownership();
    test_media_result_guards();
    test_chat_request_ownership();
    test_response_lifecycle();
    puts("PASS: static auth, all three protocols with dynamic credentials, bounded retry/redirects, cancellation, shared deadline, ownership, media pipeline, response lifecycle");
    return 0;
}
