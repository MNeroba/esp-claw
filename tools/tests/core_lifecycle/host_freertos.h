#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

/* Host FreeRTOS boundary for the CORE-06/CORE-07 lifecycle regression.
 * Ticks are real monotonic milliseconds so production deadline arithmetic in
 * claw_core_stop/claw_core_free_runtime is exercised unchanged. */
uint64_t host_monotonic_ms(void);

/* Live kernel-object accounting. A confirmed destroy must return every queue,
 * semaphore and event group: host_sync_live_count() drops back to its initial
 * value. A queue deleted with items still inside is a teardown bug, so that is
 * counted separately and asserted to stay zero. */
size_t host_queue_live_count(void);
size_t host_sem_live_count(void);
size_t host_event_live_count(void);
size_t host_sync_live_count(void);
size_t host_task_live_count(void);
size_t host_queue_delete_nonempty_count(void);

/* Task boundary used by the claw_task_create/claw_task_delete stubs.
 * The task function is the production contract mock: it exits the loop on
 * stop_requested, publishes started=false, then calls the task delete shim. */
typedef struct host_task *host_task_handle_t;

host_task_handle_t host_task_spawn(TaskFunction_t entry, void *arg, const char *name);
/* Called by the task itself at the end of claw_core_agent_loop_task. */
void host_task_self_delete(void);
void host_task_join(host_task_handle_t task);
/* Joins and releases every spawned task that has not been joined yet. */
void host_task_join_all(void);
bool host_task_exited(host_task_handle_t task);
size_t host_task_spawn_count(void);

/* Utility for tests that need a bounded wait on an external condition. */
bool host_wait_until(bool (*predicate)(void *), void *context, unsigned timeout_ms);
