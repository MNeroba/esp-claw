#pragma once
/* Host shim for ESP-IDF heap capabilities. Values are simulated so that the
 * diagnostics code can be exercised without a device; they never allocate. */
#include <stddef.h>
#include <stdint.h>

#define MALLOC_CAP_EXEC     (1u << 0)
#define MALLOC_CAP_32BIT    (1u << 1)
#define MALLOC_CAP_8BIT     (1u << 2)
#define MALLOC_CAP_DMA      (1u << 3)
#define MALLOC_CAP_SPIRAM   (1u << 4)
#define MALLOC_CAP_INTERNAL (1u << 5)
#define MALLOC_CAP_DEFAULT  (1u << 6)

size_t heap_caps_get_free_size(uint32_t caps);
size_t heap_caps_get_largest_free_block(uint32_t caps);
size_t heap_caps_get_minimum_free_size(uint32_t caps);
size_t heap_caps_get_total_size(uint32_t caps);
void *heap_caps_malloc(size_t size, uint32_t caps);
void *heap_caps_calloc(size_t count, size_t size, uint32_t caps);
void heap_caps_free(void *ptr);

/* Test hooks: set the simulated numbers and read the allocation counter. */
void host_heap_caps_set(size_t free_bytes, size_t largest_block, size_t total_bytes);
size_t host_heap_caps_allocations(void);
