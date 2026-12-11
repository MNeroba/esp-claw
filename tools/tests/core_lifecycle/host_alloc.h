#pragma once

/* Tracked allocation registry and allocation-failure injection for the
 * CORE-06/CORE-07 host regression.
 *
 * The extracted production translation units are compiled with
 * malloc/calloc/realloc/strdup/free remapped to these wrappers, so every
 * allocation owned by the production teardown path is registered here. A
 * scenario must end with host_tracked_live_count() == 0: that proves every
 * owned request/response/pending allocation was freed exactly once. A second
 * free or an attempt to free memory this registry does not know about aborts
 * the test immediately with a precise message.
 *
 * The mock FreeRTOS kernel objects (queue, semaphore, event group, task) also
 * consume the shared failure budget, so a single sweep can inject an
 * allocation failure at every create position, including partial init.
 */
#include <stdbool.h>
#include <stddef.h>

void *host_tracked_malloc(size_t size);
void *host_tracked_calloc(size_t count, size_t size);
void *host_tracked_realloc(void *ptr, size_t size);
void host_tracked_free(void *ptr);
char *host_tracked_strdup(const char *text);

/* Inject: allow `successes` further allocations, then fail. */
void host_alloc_fail_after(size_t successes);
void host_alloc_clear_failures(void);
/* Consume one allocation position; false means "return NULL/NO_MEM now". */
bool host_alloc_may_allocate(void);
/* Number of allocation positions consumed since the last clear. */
size_t host_alloc_attempts(void);
size_t host_alloc_failure_count(void);

size_t host_tracked_live_count(void);
size_t host_tracked_live_bytes(void);
size_t host_tracked_free_count(void);
void host_tracked_report(const char *label);
