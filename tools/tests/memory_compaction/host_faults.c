/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* Host-side allocation and I/O seams for the memory compaction regression.
 *
 * This translation unit is compiled WITHOUT the production redirection
 * macros, so its bodies call the real libc entry points and can never recurse
 * into themselves. */
#define _DARWIN_C_SOURCE
#include "host_faults.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define HOST_PATH_CAP 1024
#define HOST_FD_TRACK_MAX 96
#define HOST_NEEDLE_CAP 512
#define HOST_MUTEX_MAX 64

/* ------------------------------------------------------------------------- */
/* Recursive mutex pool for the FreeRTOS stub                                 */
/* ------------------------------------------------------------------------- */

static pthread_mutex_t s_mutexes[HOST_MUTEX_MAX];
static bool s_mutex_used[HOST_MUTEX_MAX];

void *host_recursive_mutex_create(void)
{
    size_t i;

    for (i = 0; i < HOST_MUTEX_MAX; ++i) {
        pthread_mutexattr_t attr;

        if (s_mutex_used[i]) {
            continue;
        }
        if (pthread_mutexattr_init(&attr) != 0) {
            return NULL;
        }
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
        if (pthread_mutex_init(&s_mutexes[i], &attr) != 0) {
            pthread_mutexattr_destroy(&attr);
            return NULL;
        }
        pthread_mutexattr_destroy(&attr);
        s_mutex_used[i] = true;
        return &s_mutexes[i];
    }
    return NULL;
}

int host_recursive_mutex_take(void *sem)
{
    return sem && pthread_mutex_lock((pthread_mutex_t *)sem) == 0 ? 1 : 0;
}

int host_recursive_mutex_give(void *sem)
{
    return sem && pthread_mutex_unlock((pthread_mutex_t *)sem) == 0 ? 1 : 0;
}

/* ------------------------------------------------------------------------- */
/* Allocation tracking                                                        */
/* ------------------------------------------------------------------------- */

static size_t s_alloc_live;
#define HOST_LIVE_MAX 512
static void *s_live_ptr[HOST_LIVE_MAX];
static size_t s_live_size[HOST_LIVE_MAX];
static pthread_mutex_t s_alloc_lock = PTHREAD_MUTEX_INITIALIZER;

static void host_live_add(void *ptr, size_t size)
{
    if (!ptr) return;
    for (size_t i = 0; i < HOST_LIVE_MAX; i++) {
        if (!s_live_ptr[i]) { s_live_ptr[i] = ptr; s_live_size[i] = size; return; }
    }
}

static void host_live_remove(void *ptr)
{
    if (!ptr) return;
    for (size_t i = 0; i < HOST_LIVE_MAX; i++) {
        if (s_live_ptr[i] == ptr) { s_live_ptr[i] = NULL; s_live_size[i] = 0; return; }
    }
}

void host_alloc_dump(void)
{
    pthread_mutex_lock(&s_alloc_lock);
    for (size_t i = 0; i < HOST_LIVE_MAX; i++) {
        if (s_live_ptr[i]) {
            fprintf(stderr, "live block %p size=%zu\n", s_live_ptr[i], s_live_size[i]);
        }
    }
    pthread_mutex_unlock(&s_alloc_lock);
}
static size_t s_alloc_attempts;
static int s_alloc_fail_after = -1;

void host_alloc_fail_after(int skip)
{
    pthread_mutex_lock(&s_alloc_lock);
    s_alloc_attempts = 0;
    s_alloc_fail_after = skip;
    pthread_mutex_unlock(&s_alloc_lock);
}

void host_alloc_clear(void)
{
    pthread_mutex_lock(&s_alloc_lock);
    s_alloc_attempts = 0;
    s_alloc_fail_after = -1;
    pthread_mutex_unlock(&s_alloc_lock);
}

size_t host_alloc_live(void)
{
    size_t live;

    pthread_mutex_lock(&s_alloc_lock);
    live = s_alloc_live;
    pthread_mutex_unlock(&s_alloc_lock);
    return live;
}

size_t host_alloc_attempts(void)
{
    size_t attempts;

    pthread_mutex_lock(&s_alloc_lock);
    attempts = s_alloc_attempts;
    pthread_mutex_unlock(&s_alloc_lock);
    return attempts;
}

/* Caller holds s_alloc_lock. */
static bool host_alloc_should_fail(void)
{
    const size_t attempt = s_alloc_attempts++;

    if (s_alloc_fail_after >= 0 && attempt >= (size_t)s_alloc_fail_after) {
        errno = ENOMEM;
        return true;
    }
    return false;
}

void *host_malloc(size_t size)
{
    void *ptr;

    pthread_mutex_lock(&s_alloc_lock);
    if (host_alloc_should_fail()) {
        pthread_mutex_unlock(&s_alloc_lock);
        return NULL;
    }
    ptr = malloc(size ? size : 1);
    if (ptr) {
        ++s_alloc_live;
        host_live_add(ptr, size);
    }
    pthread_mutex_unlock(&s_alloc_lock);
    return ptr;
}

void *host_calloc(size_t count, size_t size)
{
    void *ptr;

    pthread_mutex_lock(&s_alloc_lock);
    if (host_alloc_should_fail()) {
        pthread_mutex_unlock(&s_alloc_lock);
        return NULL;
    }
    ptr = calloc(count ? count : 1, size ? size : 1);
    if (ptr) {
        ++s_alloc_live;
        host_live_add(ptr, count * size);
    }
    pthread_mutex_unlock(&s_alloc_lock);
    return ptr;
}

void *host_realloc(void *ptr, size_t size)
{
    void *grown;

    if (!ptr) {
        return host_malloc(size);
    }
    pthread_mutex_lock(&s_alloc_lock);
    if (size == 0) {
        --s_alloc_live;
        host_live_remove(ptr);
        pthread_mutex_unlock(&s_alloc_lock);
        free(ptr);
        return NULL;
    }
    if (host_alloc_should_fail()) {
        pthread_mutex_unlock(&s_alloc_lock);
        return NULL;
    }
    grown = realloc(ptr, size);
    if (grown) {
        host_live_remove(ptr);
        host_live_add(grown, size);
    }
    pthread_mutex_unlock(&s_alloc_lock);
    return grown;
}

void host_free(void *ptr)
{
    if (!ptr) {
        return;
    }
    pthread_mutex_lock(&s_alloc_lock);
    if (s_alloc_live == 0) {
        /* Keep the invariant visible without corrupting the counter. */
        fprintf(stderr, "host_free: live counter underflow\n");
        abort();
    }
    --s_alloc_live;
    host_live_remove(ptr);
    pthread_mutex_unlock(&s_alloc_lock);
    free(ptr);
}

/* ------------------------------------------------------------------------- */
/* Path tracking for descriptor based I/O                                     */
/* ------------------------------------------------------------------------- */

typedef struct {
    int fd;
    char path[HOST_PATH_CAP];
} host_fd_entry_t;

static host_fd_entry_t s_fds[HOST_FD_TRACK_MAX];

static void host_fd_set(int fd, const char *path)
{
    size_t slot;

    if (fd < 0 || !path) {
        return;
    }
    for (slot = 0; slot < HOST_FD_TRACK_MAX; ++slot) {
        if (s_fds[slot].fd == fd) {
            break;
        }
    }
    if (slot == HOST_FD_TRACK_MAX) {
        for (slot = 0; slot < HOST_FD_TRACK_MAX; ++slot) {
            if (s_fds[slot].fd < 0) {
                break;
            }
        }
    }
    if (slot == HOST_FD_TRACK_MAX) {
        return;
    }
    s_fds[slot].fd = fd;
    snprintf(s_fds[slot].path, sizeof(s_fds[slot].path), "%s", path);
}

static const char *host_fd_path(int fd)
{
    size_t slot;

    for (slot = 0; slot < HOST_FD_TRACK_MAX; ++slot) {
        if (s_fds[slot].fd == fd) {
            return s_fds[slot].path;
        }
    }
    return NULL;
}

static void host_fd_forget(int fd)
{
    size_t slot;

    for (slot = 0; slot < HOST_FD_TRACK_MAX; ++slot) {
        if (s_fds[slot].fd == fd) {
            s_fds[slot].fd = -1;
            s_fds[slot].path[0] = '\0';
            return;
        }
    }
}

static void host_fd_reset(void)
{
    size_t slot;

    for (slot = 0; slot < HOST_FD_TRACK_MAX; ++slot) {
        s_fds[slot].fd = -1;
        s_fds[slot].path[0] = '\0';
    }
}

static const char *host_file_path(FILE *file)
{
    if (!file) {
        return NULL;
    }
    return host_fd_path(fileno(file));
}

/* ------------------------------------------------------------------------- */
/* Fault configuration                                                        */
/* ------------------------------------------------------------------------- */

typedef struct {
    int nth;
    int matched;
    int error_number;
    char needle[HOST_NEEDLE_CAP];
} host_io_fault_t;

typedef struct {
    bool armed;
    bool triggered;
    int nth;
    int matched;
    size_t remaining;
    char needle[HOST_NEEDLE_CAP];
} host_io_short_t;

static host_io_fault_t s_faults[HOST_IO_COUNT];
static host_io_short_t s_short[HOST_IO_COUNT];
static unsigned s_calls[HOST_IO_COUNT];

void host_io_fail(int op, int nth, const char *needle, int error_number)
{
    if (op < 0 || op >= HOST_IO_COUNT) {
        return;
    }
    memset(&s_faults[op], 0, sizeof(s_faults[op]));
    if (nth <= 0) {
        return;
    }
    s_faults[op].nth = nth;
    s_faults[op].error_number = error_number;
    if (needle) {
        snprintf(s_faults[op].needle, sizeof(s_faults[op].needle), "%s", needle);
    }
}

void host_io_short_write(int op, int nth, const char *needle, size_t bytes)
{
    if (op < 0 || op >= HOST_IO_COUNT) {
        return;
    }
    memset(&s_short[op], 0, sizeof(s_short[op]));
    if (nth <= 0) {
        return;
    }
    s_short[op].armed = true;
    s_short[op].nth = nth;
    s_short[op].remaining = bytes;
    if (needle) {
        snprintf(s_short[op].needle, sizeof(s_short[op].needle), "%s", needle);
    }
}

void host_io_clear(void)
{
    memset(s_faults, 0, sizeof(s_faults));
    memset(s_short, 0, sizeof(s_short));
    memset(s_calls, 0, sizeof(s_calls));
    host_fd_reset();
}

unsigned host_io_calls(int op)
{
    if (op < 0 || op >= HOST_IO_COUNT) {
        return 0;
    }
    return s_calls[op];
}

static bool host_path_contains(const char *path, const char *needle)
{
    return path && needle && needle[0] && strstr(path, needle) != NULL;
}

static bool host_fault_active(int op, const char *first, const char *second)
{
    host_io_fault_t *fault;

    if (op < 0 || op >= HOST_IO_COUNT) {
        return false;
    }
    fault = &s_faults[op];
    if (fault->nth <= 0) {
        return false;
    }
    if (fault->needle[0] &&
        !host_path_contains(first, fault->needle) &&
        !host_path_contains(second, fault->needle)) {
        return false;
    }
    if (++fault->matched != fault->nth) {
        return false;
    }
    errno = fault->error_number;
    return true;
}

static bool host_short_active(int op, const char *first, const char *second)
{
    host_io_short_t *short_cfg;

    if (op < 0 || op >= HOST_IO_COUNT) {
        return false;
    }
    short_cfg = &s_short[op];
    if (!short_cfg->armed) {
        return false;
    }
    if (short_cfg->needle[0] &&
        !host_path_contains(first, short_cfg->needle) &&
        !host_path_contains(second, short_cfg->needle)) {
        return false;
    }
    if (!short_cfg->triggered) {
        if (++short_cfg->matched != short_cfg->nth) {
            return false;
        }
        short_cfg->triggered = true;
    }
    return true;
}

/* Returns true when the caller must fail immediately with ENOSPC (the byte
 * budget is already exhausted); otherwise caps *count to the remaining
 * budget.  The budget is decremented by the caller with the bytes produced. */
static bool host_short_cap(int op, size_t *count)
{
    host_io_short_t *short_cfg = &s_short[op];

    if (short_cfg->remaining == 0) {
        errno = ENOSPC;
        return true;
    }
    if (*count > short_cfg->remaining) {
        *count = short_cfg->remaining;
    }
    return false;
}

static void host_short_consumed(int op, size_t bytes)
{
    host_io_short_t *short_cfg = &s_short[op];

    if (bytes >= short_cfg->remaining) {
        short_cfg->remaining = 0;
    } else {
        short_cfg->remaining -= bytes;
    }
}

/* ------------------------------------------------------------------------- */
/* Tracked I/O entry points                                                   */
/* ------------------------------------------------------------------------- */

FILE *host_fopen(const char *path, const char *mode)
{
    FILE *file;

    ++s_calls[HOST_IO_FOPEN];
    if (host_fault_active(HOST_IO_FOPEN, path, NULL)) {
        return NULL;
    }
    file = fopen(path, mode);
    if (file) {
        host_fd_set(fileno(file), path);
    }
    return file;
}

FILE *host_fdopen(int fd, const char *mode)
{
    const char *path = host_fd_path(fd);
    FILE *file;

    ++s_calls[HOST_IO_FDOPEN];
    if (host_fault_active(HOST_IO_FDOPEN, path, NULL)) {
        return NULL;
    }
    file = fdopen(fd, mode);
    if (file) {
        host_fd_set(fileno(file), path);
    }
    return file;
}

int host_fclose(FILE *file)
{
    const int fd = file ? fileno(file) : -1;
    const char *path = fd >= 0 ? host_fd_path(fd) : NULL;
    int result;

    ++s_calls[HOST_IO_FCLOSE];
    if (host_fault_active(HOST_IO_FCLOSE, path, NULL)) {
        return EOF;
    }
    result = fclose(file);
    if (fd >= 0) {
        host_fd_forget(fd);
    }
    return result;
}

size_t host_fread(void *ptr, size_t size, size_t count, FILE *file)
{
    const char *path = host_file_path(file);

    ++s_calls[HOST_IO_FREAD];
    if (host_fault_active(HOST_IO_FREAD, path, NULL)) {
        return 0;
    }
    return fread(ptr, size, count, file);
}

size_t host_fwrite(const void *ptr, size_t size, size_t count, FILE *file)
{
    const char *path = host_file_path(file);
    size_t bytes;
    size_t wrote;
    size_t written;

    ++s_calls[HOST_IO_FWRITE];
    if (host_fault_active(HOST_IO_FWRITE, path, NULL)) {
        return 0;
    }
    if (!host_short_active(HOST_IO_FWRITE, path, NULL)) {
        return fwrite(ptr, size, count, file);
    }
    if (size == 0 || count == 0) {
        return 0;
    }
    bytes = size * count;
    if (host_short_cap(HOST_IO_FWRITE, &bytes)) {
        return 0;
    }
    wrote = fwrite(ptr, 1, bytes, file);
    host_short_consumed(HOST_IO_FWRITE, wrote);
    written = wrote / size;
    if (written < count) {
        errno = ENOSPC;
    }
    return written;
}

int host_fflush(FILE *file)
{
    const char *path = host_file_path(file);

    ++s_calls[HOST_IO_FFLUSH];
    if (host_fault_active(HOST_IO_FFLUSH, path, NULL)) {
        return EOF;
    }
    return fflush(file);
}

int host_fsync(int fd)
{
    const char *path = host_fd_path(fd);

    ++s_calls[HOST_IO_FSYNC];
    if (host_fault_active(HOST_IO_FSYNC, path, NULL)) {
        return -1;
    }
    return fsync(fd);
}

int host_open(const char *path, int flags, ...)
{
    mode_t mode = 0;
    int fd;

    ++s_calls[HOST_IO_OPEN];
    if (host_fault_active(HOST_IO_OPEN, path, NULL)) {
        return -1;
    }
    if (flags & O_CREAT) {
        va_list args;

        va_start(args, flags);
        mode = (mode_t)va_arg(args, int);
        va_end(args);
        fd = open(path, flags, mode);
    } else {
        fd = open(path, flags);
    }
    if (fd >= 0) {
        host_fd_set(fd, path);
    }
    return fd;
}

int host_close(int fd)
{
    const char *path = host_fd_path(fd);
    int result;

    ++s_calls[HOST_IO_CLOSE];
    if (host_fault_active(HOST_IO_CLOSE, path, NULL)) {
        return -1;
    }
    result = close(fd);
    host_fd_forget(fd);
    return result;
}

ssize_t host_write(int fd, const void *buf, size_t count)
{
    const char *path = host_fd_path(fd);
    size_t capped = count;
    ssize_t written;

    ++s_calls[HOST_IO_WRITE];
    if (host_fault_active(HOST_IO_WRITE, path, NULL)) {
        return -1;
    }
    if (!host_short_active(HOST_IO_WRITE, path, NULL)) {
        return write(fd, buf, count);
    }
    if (host_short_cap(HOST_IO_WRITE, &capped)) {
        return -1;
    }
    written = write(fd, buf, capped);
    if (written > 0) {
        host_short_consumed(HOST_IO_WRITE, (size_t)written);
    }
    return written;
}

int host_unlink(const char *path)
{
    ++s_calls[HOST_IO_UNLINK];
    if (host_fault_active(HOST_IO_UNLINK, path, NULL)) {
        return -1;
    }
    return unlink(path);
}

int host_rename(const char *oldpath, const char *newpath)
{
    ++s_calls[HOST_IO_RENAME];
    if (host_fault_active(HOST_IO_RENAME, oldpath, newpath)) {
        return -1;
    }
    return rename(oldpath, newpath);
}

int host_mkdir(const char *path, mode_t mode)
{
    ++s_calls[HOST_IO_MKDIR];
    if (host_fault_active(HOST_IO_MKDIR, path, NULL)) {
        return -1;
    }
    return mkdir(path, mode);
}
