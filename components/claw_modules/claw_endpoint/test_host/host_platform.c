/* Host shim for the ESP-IDF heap-capability introspection API. */
#include "esp_heap_caps.h"

#include <stdlib.h>

static size_t s_free = 8u * 1024u * 1024u;
static size_t s_largest = 8u * 1024u * 1024u;
static size_t s_total = 8u * 1024u * 1024u;
static size_t s_allocations;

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

void heap_caps_free(void *ptr)
{
    free(ptr);
}
