/* Extend the existing real endpoint/backend regressions with allocation faults
 * around the production transport's static receive-buffer operations. */
#define main endpoint_regression_main
#include "../../../components/claw_modules/claw_endpoint/test_host/test_endpoint.c"
#undef main

#include "esp_heap_caps.h"

static bool watch_resize, fail_resize;
static size_t watched_size, resize_calls;
static uint32_t resize_caps;

static void *lifetime_realloc(void *ptr, size_t size)
{
    if (watch_resize && size == watched_size) {
        resize_calls++;
        resize_caps = 0;
        if (fail_resize) return NULL;
    }
    return realloc(ptr, size);
}

static void *lifetime_caps_realloc(void *ptr, size_t size, uint32_t caps)
{
    if (watch_resize && size == watched_size) {
        resize_calls++;
        resize_caps = caps;
        if (fail_resize) return NULL;
    }
    return heap_caps_realloc(ptr, size, caps);
}

#define realloc lifetime_realloc
#define heap_caps_realloc lifetime_caps_realloc
#include "../../../components/claw_modules/claw_core/src/llm/claw_llm_http_transport.c"
#undef heap_caps_realloc
#undef realloc

static char *payload(size_t size)
{
    char *result = malloc(size + 1);
    assert(result);
    for (size_t i = 0; i < size; i++) result[i] = (char)('a' + i % 26);
    result[size] = '\0';
    return result;
}

static void watch(size_t size, bool fail)
{
    watch_resize = true;
    fail_resize = fail;
    watched_size = size;
    resize_calls = 0;
    resize_caps = UINT32_MAX;
}

static void check_trim(size_t length, size_t expected_cap, bool attempt, bool fail)
{
    response_buffer_t buffer = {0};
    char *data = payload(length);
    watch_resize = false;
    assert(response_buffer_init(&buffer) == ESP_OK);
    assert(response_buffer_append(&buffer, data, length) == ESP_OK);
    assert(buffer.cap == expected_cap);
    char *old = buffer.data;
    watch(length + 1, fail);
    response_buffer_trim(&buffer);
    assert(resize_calls == (attempt ? 1U : 0U));
    assert(buffer.len == length);
    assert(memcmp(buffer.data, data, length + 1) == 0);
    if (attempt) {
        assert(resize_caps == (expected_cap > CLAW_LLM_HTTP_PSRAM_THRESHOLD
               ? (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : 0));
    }
    if (!attempt || fail) {
        assert(buffer.data == old && buffer.cap == expected_cap);
    } else {
        assert(buffer.cap == length + 1);
    }
    watch_resize = false;
    response_buffer_free(&buffer);
    free(data);
}

static void test_buffer_lifecycle(void)
{
    check_trim(300U * 1024U, 512U * 1024U, true, false);
    check_trim(300U * 1024U, 512U * 1024U, true, true);
    check_trim(12U * 1024U - 1, 16U * 1024U, true, false);
    check_trim(12U * 1024U - 1, 16U * 1024U, true, true);
    check_trim(12U * 1024U, 16U * 1024U, false, false);
    check_trim(0, CLAW_LLM_HTTP_RB_INITIAL_CAP, false, false);
    check_trim(CLAW_LLM_HTTP_MAX_RESPONSE_BYTES - 1,
               CLAW_LLM_HTTP_MAX_RESPONSE_BYTES, false, false);

    response_buffer_t buffer = {0};
    char *data = payload(CLAW_LLM_HTTP_MAX_RESPONSE_BYTES - 1);
    assert(response_buffer_init(&buffer) == ESP_OK);
    assert(response_buffer_append(&buffer, data, CLAW_LLM_HTTP_MAX_RESPONSE_BYTES - 1) == ESP_OK);
    assert(response_buffer_append(&buffer, "x", 1) == ESP_ERR_INVALID_SIZE);
    assert(!strcmp(buffer.data, data));
    response_buffer_free(&buffer);
    free(data);

    response_buffer_trim(NULL);
    response_buffer_trim(&buffer);
    assert(!buffer.data && !buffer.len && !buffer.cap);
    puts("PASS: response trim threshold, exact limit, caps, failed shrink and unchanged bytes");
}

static void test_transport_handoff(void)
{
    char *data = payload(300U * 1024U);
    for (unsigned fail = 0; fail < 2; fail++) {
        reset();
        reply = data;
        claw_endpoint_handle_t endpoint = dynamic_endpoint();
        watch(strlen(data) + 1, fail != 0);
        assert(post(endpoint, NULL, 0) == ESP_OK);
        assert(resize_calls == 1);
        assert(resize_caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        watch_resize = false;
        claw_endpoint_delete(endpoint);
    }
    reset();
    free(data);
    puts("PASS: real HTTP transport trims before handing off; shrink OOM keeps successful reply");
}

int main(void)
{
    assert(endpoint_regression_main() == 0);
    test_buffer_lifecycle();
    test_transport_handoff();
    return 0;
}
