/* Host heap-capability shims and single-threaded LLM reservation ownership. */
#include "esp_heap_caps.h"
#include "llm/claw_llm_reservation.h"

#include <assert.h>
#include <stdlib.h>

static size_t s_free = 8u * 1024u * 1024u;
static size_t s_largest = 8u * 1024u * 1024u;
static size_t s_total = 8u * 1024u * 1024u;
static size_t s_allocations;
static unsigned s_reservation_depth;

void host_heap_caps_set(size_t free_bytes, size_t largest_block, size_t total_bytes)
{
    s_free = free_bytes;
    s_largest = largest_block;
    s_total = total_bytes;
}

size_t host_heap_caps_allocations(void)
{
    return s_allocations;
}

size_t heap_caps_get_free_size(uint32_t caps)
{
    (void)caps;
    return s_free;
}

size_t heap_caps_get_largest_free_block(uint32_t caps)
{
    (void)caps;
    return s_largest;
}

size_t heap_caps_get_minimum_free_size(uint32_t caps)
{
    (void)caps;
    return s_free;
}

size_t heap_caps_get_total_size(uint32_t caps)
{
    (void)caps;
    return s_total;
}

void *heap_caps_malloc(size_t size, uint32_t caps)
{
    (void)caps;
    s_allocations++;
    return malloc(size);
}

void *heap_caps_calloc(size_t count, size_t size, uint32_t caps)
{
    (void)caps;
    s_allocations++;
    return calloc(count, size);
}

void *heap_caps_realloc(void *ptr, size_t size, uint32_t caps)
{
    (void)caps;
    s_allocations++;
    return realloc(ptr, size);
}

void heap_caps_free(void *ptr)
{
    free(ptr);
}

/* This harness is single-threaded; track balanced recursive ownership without
 * pretending to exercise FreeRTOS contention or scheduling. */
esp_err_t claw_llm_heavy_acquire(uint32_t timeout_ms)
{
    (void)timeout_ms;
    s_reservation_depth++;
    return ESP_OK;
}

void claw_llm_heavy_release(void)
{
    assert(s_reservation_depth > 0);
    s_reservation_depth--;
}

bool claw_llm_heavy_owned_by_current_task(void)
{
    return s_reservation_depth > 0;
}
