/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* Tracked allocation registry plus allocation-failure injection.
 *
 * This file deliberately uses the real libc allocator for its own bookkeeping
 * so it is never affected by the production remap in the generated
 * translation units. */
#define _POSIX_C_SOURCE 200809L

#include "host_alloc.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    void *ptr;
    size_t size;
    bool live;
} tracked_alloc_t;

static pthread_mutex_t s_registry_lock = PTHREAD_MUTEX_INITIALIZER;
static tracked_alloc_t *s_registry;
static size_t s_registry_capacity;
static size_t s_live_count;
static size_t s_live_bytes;
static size_t s_free_count;

static size_t s_fail_after = SIZE_MAX;
static size_t s_attempts;
static size_t s_failures;
static bool s_injection_armed;

static void tracked_abort(const char *message, void *ptr)
{
    fprintf(stderr, "HOST-ALLOC FAIL: %s (ptr=%p)\n", message, ptr);
    fflush(stderr);
    abort();
}

static tracked_alloc_t *find_locked(void *ptr)
{
    size_t i;

    if (!s_registry) {
        return NULL;
    }
    for (i = s_registry_capacity; i > 0; i--) {
        if (s_registry[i - 1].ptr == ptr) {
            return &s_registry[i - 1];
        }
    }
    return NULL;
}

static void register_locked(void *ptr, size_t size)
{
    size_t i;

    if (!ptr) {
        return;
    }
    for (i = 0; i < s_registry_capacity; i++) {
        if (!s_registry[i].live && s_registry[i].ptr == NULL) {
            s_registry[i] = (tracked_alloc_t){.ptr = ptr, .size = size, .live = true};
            s_live_count++;
            s_live_bytes += size;
            return;
        }
    }
    {
        size_t old_capacity = s_registry_capacity;
        size_t new_capacity = old_capacity ? old_capacity * 2 : 64;
        tracked_alloc_t *grown =
            realloc(s_registry, new_capacity * sizeof(*s_registry));

        if (!grown) {
            tracked_abort("cannot grow the tracked allocation registry", NULL);
        }
        s_registry = grown;
        s_registry_capacity = new_capacity;
        memset(&s_registry[old_capacity], 0,
               (new_capacity - old_capacity) * sizeof(*s_registry));
    }
    for (i = 0; i < s_registry_capacity; i++) {
        if (!s_registry[i].live && s_registry[i].ptr == NULL) {
            s_registry[i] = (tracked_alloc_t){.ptr = ptr, .size = size, .live = true};
            s_live_count++;
            s_live_bytes += size;
            return;
        }
    }
    tracked_abort("tracked allocation registry has no free slot", ptr);
}

bool host_alloc_may_allocate(void)
{
    bool allowed = true;

    pthread_mutex_lock(&s_registry_lock);
    s_attempts++;
    if (s_injection_armed) {
        if (s_fail_after == 0) {
            s_failures++;
            allowed = false;
        } else if (s_fail_after != SIZE_MAX) {
            s_fail_after--;
        }
    }
    pthread_mutex_unlock(&s_registry_lock);
    return allowed;
}

void host_alloc_fail_after(size_t successes)
{
    pthread_mutex_lock(&s_registry_lock);
    s_injection_armed = true;
    s_fail_after = successes;
    pthread_mutex_unlock(&s_registry_lock);
}

void host_alloc_clear_failures(void)
{
    pthread_mutex_lock(&s_registry_lock);
    s_injection_armed = false;
    s_fail_after = SIZE_MAX;
    s_attempts = 0;
    s_failures = 0;
    pthread_mutex_unlock(&s_registry_lock);
}

size_t host_alloc_attempts(void)
{
    size_t attempts;

    pthread_mutex_lock(&s_registry_lock);
    attempts = s_attempts;
    pthread_mutex_unlock(&s_registry_lock);
    return attempts;
}

size_t host_alloc_failure_count(void)
{
    size_t failures;

    pthread_mutex_lock(&s_registry_lock);
    failures = s_failures;
    pthread_mutex_unlock(&s_registry_lock);
    return failures;
}

void *host_tracked_malloc(size_t size)
{
    void *ptr;

    if (!host_alloc_may_allocate()) {
        return NULL;
    }
    ptr = malloc(size);
    if (!ptr) {
        return NULL;
    }
    pthread_mutex_lock(&s_registry_lock);
    register_locked(ptr, size);
    pthread_mutex_unlock(&s_registry_lock);
    return ptr;
}

void *host_tracked_calloc(size_t count, size_t size)
{
    void *ptr;

    if (!host_alloc_may_allocate()) {
        return NULL;
    }
    ptr = calloc(count, size);
    if (!ptr) {
        return NULL;
    }
    pthread_mutex_lock(&s_registry_lock);
    register_locked(ptr, count * size);
    pthread_mutex_unlock(&s_registry_lock);
    return ptr;
}

void *host_tracked_realloc(void *ptr, size_t size)
{
    tracked_alloc_t *entry;
    void *next;

    if (!ptr) {
        return host_tracked_malloc(size);
    }
    if (!host_alloc_may_allocate()) {
        return NULL;
    }
    pthread_mutex_lock(&s_registry_lock);
    entry = find_locked(ptr);
    if (!entry || !entry->live) {
        pthread_mutex_unlock(&s_registry_lock);
        tracked_abort("realloc of unknown or freed pointer", ptr);
    }
    next = realloc(ptr, size);
    if (!next) {
        pthread_mutex_unlock(&s_registry_lock);
        return NULL;
    }
    s_live_bytes -= entry->size;
    entry->ptr = next;
    entry->size = size;
    s_live_bytes += size;
    pthread_mutex_unlock(&s_registry_lock);
    return next;
}

void host_tracked_free(void *ptr)
{
    tracked_alloc_t *entry;

    if (!ptr) {
        return;
    }
    pthread_mutex_lock(&s_registry_lock);
    entry = find_locked(ptr);
    if (!entry) {
        pthread_mutex_unlock(&s_registry_lock);
        tracked_abort("free of a pointer that was never tracked", ptr);
    }
    if (!entry->live) {
        pthread_mutex_unlock(&s_registry_lock);
        tracked_abort("DOUBLE FREE of a production-owned allocation", ptr);
    }
    entry->live = false;
    s_live_count--;
    s_live_bytes -= entry->size;
    s_free_count++;
    pthread_mutex_unlock(&s_registry_lock);
    free(ptr);
}

char *host_tracked_strdup(const char *text)
{
    size_t len;
    char *copy;

    if (!text) {
        return NULL;
    }
    len = strlen(text);
    copy = host_tracked_malloc(len + 1);
    if (!copy) {
        return NULL;
    }
    memcpy(copy, text, len + 1);
    return copy;
}

size_t host_tracked_live_count(void)
{
    size_t count;

    pthread_mutex_lock(&s_registry_lock);
    count = s_live_count;
    pthread_mutex_unlock(&s_registry_lock);
    return count;
}

size_t host_tracked_live_bytes(void)
{
    size_t bytes;

    pthread_mutex_lock(&s_registry_lock);
    bytes = s_live_bytes;
    pthread_mutex_unlock(&s_registry_lock);
    return bytes;
}

size_t host_tracked_free_count(void)
{
    size_t count;

    pthread_mutex_lock(&s_registry_lock);
    count = s_free_count;
    pthread_mutex_unlock(&s_registry_lock);
    return count;
}

void host_tracked_report(const char *label)
{
    size_t i;
    size_t leaked = 0;

    pthread_mutex_lock(&s_registry_lock);
    fprintf(stderr, "[%s] live=%zu bytes=%zu freed=%zu\n",
            label ? label : "tracked", s_live_count, s_live_bytes, s_free_count);
    for (i = 0; i < s_registry_capacity && leaked < 32; i++) {
        if (s_registry[i].live) {
            fprintf(stderr, "  still live: %p (%zu bytes)\n",
                    s_registry[i].ptr, s_registry[i].size);
            leaked++;
        }
    }
    pthread_mutex_unlock(&s_registry_lock);
}
