#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "claw_core.h"

/* Contract-faithful stand-in for claw_core_agent_loop_task.
 *
 * The CORE-06/07 ownership contract being tested is the one between
 * claw_core_stop / claw_core_destroy and the worker: the worker owns the
 * dequeued request item (including its pending-run node and image pins) until
 * it finishes the request, then publishes started=false and self-deletes.
 * This mock implements exactly that contract and lets the test wedge the
 * worker at two points:
 *
 *  - entry gate: the worker never observes stop_requested, so a cooperative
 *    stop times out and the caller still owns a live core;
 *  - in-flight hold: the worker already dequeued a request item and keeps
 *    owning it, so teardown must not free it.
 */
void mock_worker_reset(void);
void mock_worker_arm_entry_hold(bool hold);
void mock_worker_release_entry(void);
void mock_worker_arm_inflight_hold(bool hold);
/* Same hold, but only for the worker of `core`; other handles keep running. */
void mock_worker_arm_inflight_hold_for(claw_core_handle_t core, bool hold);
void mock_worker_release_inflight(void);
void mock_worker_set_push_responses(bool enabled);

bool mock_worker_wait_started(unsigned timeout_ms);
bool mock_worker_wait_inflight(unsigned timeout_ms);
bool mock_worker_wait_exited(unsigned timeout_ms);

size_t mock_worker_started_count(void);
size_t mock_worker_exited_count(void);
size_t mock_worker_dequeued_count(void);
size_t mock_worker_completed_count(void);
size_t mock_worker_inflight_count(void);
