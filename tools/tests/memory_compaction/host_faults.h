/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One entry per redirected libc I/O entry point.  The order is part of the
 * test contract: allocations and I/O faults are indexed by these values. */
enum {
    HOST_IO_FOPEN = 0,
    HOST_IO_FDOPEN,
    HOST_IO_FCLOSE,
    HOST_IO_FREAD,
    HOST_IO_FWRITE,
    HOST_IO_FFLUSH,
    HOST_IO_FSYNC,
    HOST_IO_OPEN,
    HOST_IO_WRITE,
    HOST_IO_CLOSE,
    HOST_IO_UNLINK,
    HOST_IO_RENAME,
    HOST_IO_MKDIR,
    HOST_IO_COUNT
};

/* Allocation tracking.
 *
 * host_alloc_fail_after(skip) makes every allocation attempt with a zero-based
 * attempt index >= skip fail with ENOMEM.  skip <= 0 therefore fails the first
 * allocation; a negative value disables injection.  host_alloc_live() reports
 * the number of currently live (not yet freed) tracked blocks. */
void host_alloc_fail_after(int skip);
void host_alloc_clear(void);
size_t host_alloc_live(void);
size_t host_alloc_attempts(void);
void host_alloc_dump(void);

/* I/O fault injection.
 *
 * host_io_fail(op, nth, needle, error_number) fails the nth I/O call to `op`
 * whose path contains `needle` (NULL or "" matches every call).  The failed
 * call returns the failure its libc counterpart would (NULL, EOF, -1, 0 for
 * size_t reads/writes) with errno set to error_number.  Injection is one-shot.
 *
 * File-descriptor based calls are matched through the path recorded when the
 * descriptor/FILE was created by the redirected open/fopen/fdopen.  rename
 * matches either the old or the new path.  `nth` counts only calls that match
 * `needle`, so a per-publication-stage counter is stable.
 *
 * host_io_calls(op) returns the number of calls to that entry point since the
 * last host_io_clear(), independent of fault injection.
 *
 * host_io_short_write(op, nth, needle, bytes) simulates a filling filesystem
 * for HOST_IO_WRITE and HOST_IO_FWRITE: starting at the nth matching call, at
 * most `bytes` more bytes can be written; once the budget is exhausted the
 * call fails with ENOSPC. */
void host_io_fail(int op, int nth, const char *needle, int error_number);
void host_io_clear(void);
unsigned host_io_calls(int op);
void host_io_short_write(int op, int nth, const char *needle, size_t bytes);

/* Tracked allocation entry points.  Production sources are compiled with
 * malloc/calloc/realloc/free redirected here; these wrappers always call the
 * real libc allocator and are never redirected themselves. */
void *host_malloc(size_t size);
void *host_calloc(size_t count, size_t size);
void *host_realloc(void *ptr, size_t size);
void host_free(void *ptr);

/* Tracked I/O entry points.  Production sources are compiled with the libc
 * names redirected here; these wrappers always call the real libc functions
 * and are never redirected themselves. */
FILE *host_fopen(const char *path, const char *mode);
FILE *host_fdopen(int fd, const char *mode);
int host_fclose(FILE *file);
size_t host_fread(void *ptr, size_t size, size_t count, FILE *file);
size_t host_fwrite(const void *ptr, size_t size, size_t count, FILE *file);
int host_fflush(FILE *file);
int host_fsync(int fd);
int host_open(const char *path, int flags, ...);
int host_close(int fd);
ssize_t host_write(int fd, const void *buf, size_t count);
int host_unlink(const char *path);
int host_rename(const char *oldpath, const char *newpath);
int host_mkdir(const char *path, mode_t mode);

/* Real recursive mutexes for the generated FreeRTOS stub in the host build.
 * The pool is static, so no allocation is tracked and no cleanup is needed.
 * Production takes the same recursive write lock in store/update/forget and
 * recall, so the host concurrency test exercises the real serialization. */
void *host_recursive_mutex_create(void);
int host_recursive_mutex_take(void *sem);
int host_recursive_mutex_give(void *sem);

#ifdef __cplusplus
}
#endif
