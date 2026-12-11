/* SPDX-License-Identifier: Apache-2.0 */
/* Host regression for SEC-02 residual: LLM backend and endpoint-provider IDs
 * are checked against the live registries before a configuration save, while
 * boot-time loading and late custom registration stay usable.
 *
 * The production backend registry, endpoint registry, configuration field
 * table and atomic POST helper are compiled. The backend implementations are
 * represented only by their registration getters (the IDs come from the
 * production headers), so no HTTP transport or device is involved. */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_config.h"
#include "claw_endpoint.h"
#include "claw_llm_registry.h"
#include "http_server_config_patch.h"
#include "llm/backends/claw_llm_backend_anthropic.h"
#include "llm/backends/claw_llm_backend_openai_compatible.h"
#include "llm/backends/claw_llm_backend_openai_responses.h"

/* The runner compiles this project with -Dstrlcpy=host_strlcpy. */
size_t host_strlcpy(char *dst, const char *src, size_t size)
{
    size_t length = strlen(src);

    if (size != 0) {
        size_t copied = length < size - 1 ? length : size - 1;
        memcpy(dst, src, copied);
        dst[copied] = '\0';
    }
    return length;
}

/* app_config_validate.c links this symbol in the firmware. The registry test
 * does not exercise MCP policy, so any syntactically bounded text is fine. */
bool app_capabilities_mcp_policy_valid(const char *policy)
{
    return policy != NULL;
}

/* claw_endpoint.c uses these ESP-IDF platform symbols. */
int64_t esp_timer_get_time(void)
{
    return 0;
}

const char *esp_err_to_name(esp_err_t err)
{
    (void)err;
    return "host-error";
}

/* ── Backend registration getters ───────────────────────────────────── */
/* The three production backend implementations are not linked on the host.
 * These getters expose the same IDs and a non-NULL vtable so the production
 * registry logic is exercised without an HTTP transport. */

static const claw_llm_backend_vtable_t s_builtin_vtable = {0};
static const claw_llm_backend_registration_t s_openai_compatible = {
    .id = CLAW_LLM_BACKEND_OPENAI_COMPATIBLE_ID,
    .vtable = &s_builtin_vtable,
};
static const claw_llm_backend_registration_t s_openai_responses = {
    .id = CLAW_LLM_BACKEND_OPENAI_RESPONSES_ID,
    .vtable = &s_builtin_vtable,
};
static const claw_llm_backend_registration_t s_anthropic = {
    .id = CLAW_LLM_BACKEND_ANTHROPIC_ID,
    .vtable = &s_builtin_vtable,
};

const claw_llm_backend_registration_t *claw_llm_backend_openai_compatible_registration(void)
{
    return &s_openai_compatible;
}

const claw_llm_backend_registration_t *claw_llm_backend_openai_responses_registration(void)
{
    return &s_openai_responses;
}

const claw_llm_backend_registration_t *claw_llm_backend_anthropic_registration(void)
{
    return &s_anthropic;
}

/* ── Late endpoint-provider fixture ─────────────────────────────────── */

static bool dynamic_is_configured(const claw_endpoint_config_t *config)
{
    return config && config->base_url && config->base_url[0];
}

static esp_err_t dynamic_create(const claw_endpoint_config_t *config, void **out_ctx)
{
    (void)config;
    int *ctx = calloc(1, sizeof(*ctx));

    if (!ctx) {
        return ESP_ERR_NO_MEM;
    }
    *out_ctx = ctx;
    return ESP_OK;
}

static esp_err_t dynamic_acquire(void *ctx, const claw_endpoint_request_t *request,
                                 claw_endpoint_resolved_t *out)
{
    (void)ctx;
    (void)request;
    (void)out;
    return ESP_ERR_INVALID_STATE;
}

static void dynamic_destroy(void *ctx)
{
    free(ctx);
}

static const claw_endpoint_provider_ops_t s_dynamic_ops = {
    .is_configured = dynamic_is_configured,
    .create = dynamic_create,
    .acquire = dynamic_acquire,
    .destroy = dynamic_destroy,
};

/* ── Configuration helpers ──────────────────────────────────────────── */

static void load_defaults(app_config_t *config)
{
    memset(config, 0, sizeof(*config));
    for (size_t i = 0; i < app_config_field_count(); i++) {
        const app_config_field_t *field = app_config_field_at(i);
        host_strlcpy(app_config_field_value_mut(config, field),
                     app_config_field_default(field),
                     app_config_field_size(field));
        app_config_field_set_available(config, field, true);
    }
}

static const app_config_field_t *find_field(const char *name)
{
    const app_config_field_t *field = app_config_field_find_by_name(name);

    assert(field != NULL);
    return field;
}

static void set_raw(app_config_t *config, const char *field_name, const char *value)
{
    const app_config_field_t *field = find_field(field_name);

    host_strlcpy(app_config_field_value_mut(config, field), value,
                 app_config_field_size(field));
}

static void install_live_probes(void)
{
    const app_config_llm_registry_probes_t probes = {
        .backend_registered = claw_llm_backend_registry_contains,
        .endpoint_provider_registered = claw_endpoint_provider_registry_contains,
    };

    app_config_set_llm_registry_probes(&probes);
}

static size_t s_save_calls;
static esp_err_t s_save_result;

static esp_err_t fake_save(const app_config_t *config, void *user_ctx)
{
    (void)config;
    (void)user_ctx;
    s_save_calls++;
    return s_save_result;
}

static esp_err_t apply_body(app_config_t *config, const char *json,
                            http_server_config_patch_result_t *result)
{
    cJSON *root = cJSON_Parse(json);
    esp_err_t err;

    assert(root != NULL);
    s_save_calls = 0;
    s_save_result = ESP_OK;
    err = http_server_config_apply_patch_and_save(config, root, fake_save, NULL,
                                                  result);
    cJSON_Delete(root);
    return err;
}

static void expect_validation_error(const app_config_t *config,
                                    const char *field_name,
                                    const char *message)
{
    app_config_validation_error_t error = {0};
    esp_err_t err = app_config_validate(config, &error);

    assert(err == ESP_ERR_INVALID_ARG);
    assert(error.field != NULL);
    assert(strcmp(error.field, field_name) == 0);
    assert(error.message != NULL && error.message[0] != '\0');
    assert(strcmp(error.message, message) == 0);
}

/* ── Registry enumeration and containment ───────────────────────────── */

static bool id_list_contains(size_t count,
                             const char *(*id_at)(size_t),
                             const char *id)
{
    for (size_t i = 0; i < count; i++) {
        const char *candidate = id_at(i);

        assert(candidate != NULL && candidate[0] != '\0');
        if (strcmp(candidate, id) == 0) {
            return true;
        }
    }
    return false;
}

static void test_builtin_registry_entries(void)
{
    assert(claw_llm_backend_registry_count() == 3);
    assert(id_list_contains(3, claw_llm_backend_registry_id_at,
                            CLAW_LLM_BACKEND_OPENAI_COMPATIBLE_ID));
    assert(id_list_contains(3, claw_llm_backend_registry_id_at,
                            CLAW_LLM_BACKEND_OPENAI_RESPONSES_ID));
    assert(id_list_contains(3, claw_llm_backend_registry_id_at,
                            CLAW_LLM_BACKEND_ANTHROPIC_ID));
    assert(claw_llm_backend_registry_contains(CLAW_LLM_BACKEND_OPENAI_COMPATIBLE_ID));
    assert(claw_llm_backend_registry_contains(CLAW_LLM_BACKEND_OPENAI_RESPONSES_ID));
    assert(claw_llm_backend_registry_contains(CLAW_LLM_BACKEND_ANTHROPIC_ID));
    assert(!claw_llm_backend_registry_contains(NULL));
    assert(!claw_llm_backend_registry_contains(""));
    assert(!claw_llm_backend_registry_contains("not_registered"));
    assert(claw_llm_backend_registry_id_at(3) == NULL);

    assert(claw_endpoint_provider_registry_count() == 1);
    assert(strcmp(claw_endpoint_provider_registry_id_at(0),
                  CLAW_ENDPOINT_PROVIDER_STATIC) == 0);
    assert(claw_endpoint_provider_registry_id_at(1) == NULL);
    /* NULL and the empty string select the built-in static provider. */
    assert(claw_endpoint_provider_registry_contains(NULL));
    assert(claw_endpoint_provider_registry_contains(""));
    assert(claw_endpoint_provider_registry_contains(CLAW_ENDPOINT_PROVIDER_STATIC));
    assert(!claw_endpoint_provider_registry_contains("not_registered"));
}

/* ── Uninitialized registry: syntax-only compatibility ──────────────── */

static void test_uninitialized_registry_is_syntax_only(void)
{
    app_config_t config;
    app_config_validation_error_t error = {0};
    http_server_config_patch_result_t result = {0};

    app_config_set_llm_registry_probes(NULL);
    load_defaults(&config);
    assert(app_config_field_set(&config, find_field("llm_backend_type"),
                                "late_backend") == ESP_OK);
    assert(app_config_field_set(&config, find_field("llm_endpoint_provider"),
                                "late-provider") == ESP_OK);
    assert(app_config_validate(&config, &error) == ESP_OK);
    assert(error.field == NULL && error.message == NULL);

    /* Before the composition root installs probes, the historical contract
     * stays syntax-only and a save is not blocked. */
    load_defaults(&config);
    assert(apply_body(&config, "{\"llm_backend_type\":\"late_backend\"}",
                      &result) == ESP_OK);
    assert(s_save_calls == 1);
    assert(strcmp(config.llm_backend_type, "late_backend") == 0);
}

/* ── Built-in IDs pass, unknown IDs fail ────────────────────────────── */

static void test_builtin_ids_accepted(void)
{
    static const char *const builtin_backends[] = {
        CLAW_LLM_BACKEND_OPENAI_COMPATIBLE_ID,
        CLAW_LLM_BACKEND_OPENAI_RESPONSES_ID,
        CLAW_LLM_BACKEND_ANTHROPIC_ID,
    };
    app_config_validation_error_t error = {0};
    app_config_t config;

    install_live_probes();
    for (size_t i = 0; i < sizeof(builtin_backends) / sizeof(builtin_backends[0]); i++) {
        load_defaults(&config);
        set_raw(&config, "llm_backend_type", builtin_backends[i]);
        assert(app_config_validate(&config, &error) == ESP_OK);
        assert(error.field == NULL && error.message == NULL);
    }

    load_defaults(&config);
    set_raw(&config, "llm_endpoint_provider", CLAW_ENDPOINT_PROVIDER_STATIC);
    assert(app_config_validate(&config, &error) == ESP_OK);

    set_raw(&config, "llm_endpoint_provider", "");
    assert(app_config_validate(&config, &error) == ESP_OK);

    load_defaults(&config);
    set_raw(&config, "llm_backend_type", "not_registered");
    expect_validation_error(&config, "llm_backend_type",
                            "unknown LLM backend type");

    load_defaults(&config);
    set_raw(&config, "llm_endpoint_provider", "not-registered");
    expect_validation_error(&config, "llm_endpoint_provider",
                            "unknown LLM endpoint provider");
}

static void test_patch_rejects_unknown_ids_before_save(void)
{
    app_config_t config;
    app_config_t before;
    http_server_config_patch_result_t result = {0};

    install_live_probes();

    load_defaults(&config);
    before = config;
    assert(app_config_field_set(&config, find_field("llm_backend_type"),
                                "not_registered") == ESP_ERR_INVALID_ARG);
    assert(app_config_field_set(&config, find_field("llm_endpoint_provider"),
                                "not-registered") == ESP_ERR_INVALID_ARG);
    assert(memcmp(&config, &before, sizeof(config)) == 0);

    assert(apply_body(&config, "{\"llm_backend_type\":\"not_registered\"}",
                      &result) == ESP_ERR_INVALID_ARG);
    assert(s_save_calls == 0);
    assert(strcmp(result.field, "llm_backend_type") == 0);
    assert(strcmp(result.message, "unknown LLM backend type") == 0);
    assert(memcmp(&config, &before, sizeof(config)) == 0);

    result = (http_server_config_patch_result_t) {0};
    load_defaults(&config);
    before = config;
    assert(apply_body(&config, "{\"llm_endpoint_provider\":\"not-registered\"}",
                      &result) == ESP_ERR_INVALID_ARG);
    assert(s_save_calls == 0);
    assert(strcmp(result.field, "llm_endpoint_provider") == 0);
    assert(strcmp(result.message, "unknown LLM endpoint provider") == 0);
    assert(memcmp(&config, &before, sizeof(config)) == 0);

    /* A mixed body is rejected atomically: the valid Wi-Fi change is never
     * published together with the unknown LLM ID. */
    result = (http_server_config_patch_result_t) {0};
    load_defaults(&config);
    before = config;
    assert(apply_body(&config,
                      "{\"wifi_ssid\":\"home-net\","
                      "\"llm_backend_type\":\"not_registered\"}",
                      &result) == ESP_ERR_INVALID_ARG);
    assert(s_save_calls == 0);
    assert(strcmp(result.field, "llm_backend_type") == 0);
    assert(memcmp(&config, &before, sizeof(config)) == 0);
}

/* ── Late registration is visible to the next validation ────────────── */

static void test_late_registration_is_seen_live(void)
{
    const claw_llm_custom_backend_registration_t backend_registration = {
        .id = "late_backend",
        .vtable = &s_builtin_vtable,
    };
    app_config_t config;
    http_server_config_patch_result_t result = {0};

    install_live_probes();
    load_defaults(&config);
    set_raw(&config, "llm_backend_type", "late_backend");
    set_raw(&config, "llm_endpoint_provider", "late-provider");
    expect_validation_error(&config, "llm_backend_type",
                            "unknown LLM backend type");

    /* The backend becomes known; the still-unknown provider is now the
     * first failure. Each validation consults the current registry. */
    set_raw(&config, "llm_backend_type", CLAW_LLM_BACKEND_OPENAI_COMPATIBLE_ID);
    expect_validation_error(&config, "llm_endpoint_provider",
                            "unknown LLM endpoint provider");

    assert(claw_llm_register_custom_backend(&backend_registration) == ESP_OK);
    assert(claw_endpoint_register_provider("late-provider", &s_dynamic_ops) == ESP_OK);
    assert(claw_llm_backend_registry_count() == 4);
    assert(claw_llm_backend_registry_contains("late_backend"));
    assert(strcmp(claw_llm_backend_registry_id_at(3), "late_backend") == 0);
    assert(claw_llm_backend_registry_id_at(4) == NULL);
    assert(claw_endpoint_provider_registry_count() == 2);
    assert(claw_endpoint_provider_registry_contains("late-provider"));
    assert(strcmp(claw_endpoint_provider_registry_id_at(1), "late-provider") == 0);
    assert(claw_endpoint_provider_registry_id_at(2) == NULL);

    load_defaults(&config);
    set_raw(&config, "llm_backend_type", "late_backend");
    set_raw(&config, "llm_endpoint_provider", "late-provider");
    assert(app_config_validate(&config, NULL) == ESP_OK);

    load_defaults(&config);
    assert(apply_body(&config,
                      "{\"llm_backend_type\":\"late_backend\","
                      "\"llm_endpoint_provider\":\"late-provider\","
                      "\"wifi_ssid\":\"home-net\"}",
                      &result) == ESP_OK);
    assert(s_save_calls == 1);
    assert(result.applied == 3);
    assert(strcmp(config.llm_backend_type, "late_backend") == 0);
    assert(strcmp(config.llm_endpoint_provider, "late-provider") == 0);
    assert(strcmp(config.wifi_ssid, "home-net") == 0);

    /* Duplicate registrations are still rejected. */
    assert(claw_llm_register_custom_backend(&backend_registration) ==
           ESP_ERR_INVALID_STATE);
    assert(claw_endpoint_register_provider("late-provider", &s_dynamic_ops) ==
           ESP_ERR_INVALID_STATE);
}

/* ── Runtime lookup remains the last line of defense ────────────────── */

static void test_runtime_lookup_contract(void)
{
    const claw_endpoint_config_t endpoint_config = {
        .service = CLAW_ENDPOINT_SERVICE_LLM,
        .base_url = "https://example.test/v1",
        .api_key = "test-key",
        .auth_type = CLAW_ENDPOINT_AUTH_BEARER,
    };
    claw_endpoint_handle_t handle = NULL;

    assert(claw_llm_find_backend_registration("not_registered") == NULL);
    assert(claw_llm_find_backend_registration("late_backend") != NULL);
    assert(claw_llm_find_custom_backend("late_backend") != NULL);
    assert(claw_llm_find_custom_backend("not_registered") == NULL);

    assert(claw_endpoint_create("not_registered", &endpoint_config, &handle) ==
           ESP_ERR_NOT_FOUND);
    assert(handle == NULL);
    assert(!claw_endpoint_is_configured("not_registered", &endpoint_config));

    assert(claw_endpoint_create("late-provider", &endpoint_config, &handle) ==
           ESP_OK);
    assert(handle != NULL);
    claw_endpoint_delete(handle);
}

int main(void)
{
    test_builtin_registry_entries();
    test_uninitialized_registry_is_syntax_only();
    test_builtin_ids_accepted();
    test_patch_rejects_unknown_ids_before_save();
    test_late_registration_is_seen_live();
    test_runtime_lookup_contract();
    printf("PASS: LLM backend/provider registry validation (built-in, unknown, "
           "late-registered, uninitialized)\n");
    return 0;
}
