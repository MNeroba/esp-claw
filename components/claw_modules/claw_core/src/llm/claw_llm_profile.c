/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* The header selects the real API for this translation unit; see the
 * implementation/link note in claw_llm_profile.h. */
#define CLAW_LLM_PROFILE_IMPL 1
#include "llm/claw_llm_profile.h"

#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

/* Reported as "method" in the JSON contract; it documents that the numbers are
 * heap-caps samples around one request, not allocator instrumentation. */
static const char *const PROFILE_METHOD_NAME = "heap_caps_sample";

/* A clock below this instant is not a plausible wall clock (2020-09-13). The
 * sample reports 0, which the status API renders as JSON null. */
#define CLAW_LLM_PROFILE_MIN_VALID_UNIX_SECONDS 1600000000

/* The agent loop opens the sample with the request sizes before the runtime
 * enters the same request. The runtime's begin reuses that sample only when it
 * follows within this window; an older open sample was left behind by a flow
 * that never reached the runtime (e.g. the runtime could not be created) and
 * must not lend its start time to a later request. */
#define CLAW_LLM_PROFILE_BEGIN_MERGE_WINDOW_US (30 * 1000 * 1000)

static portMUX_TYPE s_profile_lock = portMUX_INITIALIZER_UNLOCKED;

/* Written under s_profile_lock; read as a single aligned byte so the hot-path
 * check does not need the lock. A stale read only delays a sample by one call. */
static volatile bool s_enabled;

static uint32_t s_next_seq;
static claw_llm_profile_sample_t s_samples[CLAW_LLM_PROFILE_SAMPLE_MAX];
static size_t s_write_index;   /* next slot to overwrite */
static size_t s_sample_count;  /* committed samples, capped at MAX */

/* The single live sample. Only one LLM request per scope is expected to be in
 * flight (the agent loop is serialized and the diagnostic panel holds the same
 * runtime lock); concurrent requests are a documented limitation. */
static claw_llm_profile_sample_t s_current;
static bool s_open;
static int64_t s_open_us;

/* Notes that arrive between samples: tool execution happens after a sample is
 * committed, and the iteration number is known before the runtime is entered.
 * They are attached to the next sample that opens. */
static uint32_t s_pending_tool_ms;
static uint32_t s_pending_iterations;

static uint32_t size_to_u32(size_t value)
{
    return value > UINT32_MAX ? UINT32_MAX : (uint32_t)value;
}

/* A clock below the cutoff means "not set yet": 0 becomes JSON null. time() must
 * not be called while the ring lock is held. */
static int64_t current_unix_seconds(void)
{
    time_t now = time(NULL);

    return (int64_t)now > CLAW_LLM_PROFILE_MIN_VALID_UNIX_SECONDS ? (int64_t)now : 0;
}

static uint8_t normalized_scope(claw_llm_scope_t scope)
{
    /* Only the explicit diagnostic value is diagnostic: zero-initialized and
     * stray values stay production, exactly like the runtime statistics. */
    return scope == CLAW_LLM_SCOPE_DIAGNOSTIC ? (uint8_t)CLAW_LLM_SCOPE_DIAGNOSTIC
                                              : (uint8_t)CLAW_LLM_SCOPE_PRODUCTION;
}

/* Caller holds s_profile_lock. */
static void clear_locked(void)
{
    memset(s_samples, 0, sizeof(s_samples));
    s_write_index = 0;
    s_sample_count = 0;
    s_next_seq = 0;
    memset(&s_current, 0, sizeof(s_current));
    s_open = false;
    s_open_us = 0;
    s_pending_tool_ms = 0;
    s_pending_iterations = 0;
}

void claw_llm_profile_set_enabled(bool enabled)
{
    taskENTER_CRITICAL(&s_profile_lock);
    if (enabled != s_enabled) {
        s_enabled = enabled;
        /* Disabling drops the retained samples; enabling starts from a clean
         * ring because the buffer was cleared when it was last disabled. */
        clear_locked();
    }
    taskEXIT_CRITICAL(&s_profile_lock);
}

bool claw_llm_profile_is_enabled(void)
{
    return s_enabled;
}

void claw_llm_profile_reset(void)
{
    taskENTER_CRITICAL(&s_profile_lock);
    clear_locked();
    taskEXIT_CRITICAL(&s_profile_lock);
}

size_t claw_llm_profile_snapshot(claw_llm_profile_sample_t *out, size_t max_samples)
{
    size_t count;
    size_t oldest;
    size_t i;

    if (!out || max_samples == 0) {
        return 0;
    }

    taskENTER_CRITICAL(&s_profile_lock);
    count = s_sample_count < max_samples ? s_sample_count : max_samples;
    /* When the ring is full the oldest sample sits at the next write slot;
     * before that the samples are stored sequentially from index 0. */
    oldest = s_sample_count == CLAW_LLM_PROFILE_SAMPLE_MAX ? s_write_index : 0;
    for (i = 0; i < count; i++) {
        out[i] = s_samples[(oldest + i) % CLAW_LLM_PROFILE_SAMPLE_MAX];
    }
    taskEXIT_CRITICAL(&s_profile_lock);
    return count;
}

const char *claw_llm_profile_method(void)
{
    return PROFILE_METHOD_NAME;
}

void claw_llm_profile_request_begin(claw_llm_scope_t scope,
                                    uint32_t system_prompt_bytes,
                                    uint32_t history_json_bytes)
{
    int64_t now_us;
    int64_t unix_seconds;
    uint8_t scope_value;

    if (!s_enabled) {
        return;
    }

    now_us = esp_timer_get_time();
    unix_seconds = current_unix_seconds();
    scope_value = normalized_scope(scope);

    taskENTER_CRITICAL(&s_profile_lock);
    if (s_open && s_current.scope == scope_value &&
            now_us >= s_open_us &&
            now_us - s_open_us <= CLAW_LLM_PROFILE_BEGIN_MERGE_WINDOW_US) {
        /* Second begin of the same request (runtime after the agent loop, or
         * the reverse order): keep the sequence number and the sizes the
         * caller noted, refresh the capture time to the instant the LLM call
         * starts, and do not treat zero arguments as "erase". */
        s_current.captured_unix_seconds = unix_seconds;
        if (system_prompt_bytes > 0) {
            s_current.system_prompt_bytes = system_prompt_bytes;
        }
        if (history_json_bytes > 0) {
            s_current.history_json_bytes = history_json_bytes;
        }
        s_open_us = now_us;
        taskEXIT_CRITICAL(&s_profile_lock);
        return;
    }

    /* No usable open sample: begin a new one. An open sample of the other scope
     * or an expired one is discarded (never committed). */
    memset(&s_current, 0, sizeof(s_current));
    if (scope_value == (uint8_t)CLAW_LLM_SCOPE_PRODUCTION) {
        if (s_pending_iterations == 1) {
            /* Round 1 starts a new agent run. Tool time left over from the
             * previous run (a request that ended right after a tool round)
             * belongs to that run and must not be attributed to this one. */
            s_pending_tool_ms = 0;
        }
        s_current.tool_ms = s_pending_tool_ms;
        s_current.agent_loop_iterations = s_pending_iterations;
        s_pending_tool_ms = 0;
        s_pending_iterations = 0;
    }
    s_current.seq = ++s_next_seq;
    s_current.captured_unix_seconds = unix_seconds;
    s_current.scope = scope_value;
    s_current.system_prompt_bytes = system_prompt_bytes;
    s_current.history_json_bytes = history_json_bytes;
    s_open = true;
    s_open_us = now_us;
    taskEXIT_CRITICAL(&s_profile_lock);
}

void claw_llm_profile_note_request_json(uint32_t bytes)
{
    if (!s_enabled || bytes == 0) {
        return;
    }

    taskENTER_CRITICAL(&s_profile_lock);
    if (s_open) {
        s_current.request_json_bytes = bytes;
    }
    taskEXIT_CRITICAL(&s_profile_lock);
}

void claw_llm_profile_note_http(uint32_t request_bytes,
                                uint32_t response_bytes,
                                uint32_t http_ms,
                                uint32_t ttfb_ms)
{
    if (!s_enabled) {
        return;
    }

    taskENTER_CRITICAL(&s_profile_lock);
    if (s_open) {
        /* Last attempt wins: the endpoint may retry once after a credential
         * refresh, and the sample reports the attempt that produced the
         * response bytes. */
        if (request_bytes > 0) {
            s_current.request_json_bytes = request_bytes;
        }
        s_current.response_json_bytes = response_bytes;
        s_current.http_ms = http_ms;
        s_current.ttfb_ms = ttfb_ms;
    }
    taskEXIT_CRITICAL(&s_profile_lock);
}

void claw_llm_profile_note_tool(uint32_t tool_ms)
{
    if (!s_enabled || tool_ms == 0) {
        return;
    }

    taskENTER_CRITICAL(&s_profile_lock);
    /* Tool execution normally happens after the round's sample was committed,
     * so it is accumulated for the next sample; an open sample takes it now. */
    if (s_open) {
        s_current.tool_ms = s_current.tool_ms <= UINT32_MAX - tool_ms ?
                            s_current.tool_ms + tool_ms : UINT32_MAX;
    } else {
        s_pending_tool_ms = s_pending_tool_ms <= UINT32_MAX - tool_ms ?
                            s_pending_tool_ms + tool_ms : UINT32_MAX;
    }
    taskEXIT_CRITICAL(&s_profile_lock);
}

void claw_llm_profile_note_iterations(uint32_t iterations)
{
    if (!s_enabled) {
        return;
    }

    taskENTER_CRITICAL(&s_profile_lock);
    if (s_open) {
        s_current.agent_loop_iterations = iterations;
    } else {
        s_pending_iterations = iterations;
    }
    taskEXIT_CRITICAL(&s_profile_lock);
}

void claw_llm_profile_request_end(claw_llm_request_status_t status,
                                  uint32_t duration_ms,
                                  uint32_t internal_before,
                                  uint32_t internal_after,
                                  uint32_t psram_before,
                                  uint32_t psram_after)
{
    uint32_t psram_min_free;
    uint32_t psram_largest_free;

    if (!s_enabled) {
        return;
    }

    /* The heap queries take the allocator lock; read them before entering the
     * short critical section that guards the ring. The watermark is captured
     * here, immediately before the commit, and is a since-boot lower bound. */
    psram_min_free = size_to_u32(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
    psram_largest_free = size_to_u32(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));

    taskENTER_CRITICAL(&s_profile_lock);
    if (!s_open) {
        /* The request began while profiling was off (or its begin was dropped):
         * a partial sample would misstate the memory baseline, so skip it. */
        taskEXIT_CRITICAL(&s_profile_lock);
        return;
    }
    s_current.duration_ms = duration_ms;
    s_current.status = (uint8_t)status;
    s_current.internal_free_before_bytes = internal_before;
    s_current.internal_free_after_bytes = internal_after;
    s_current.psram_free_before_bytes = psram_before;
    s_current.psram_free_after_bytes = psram_after;
    s_current.psram_min_free_bytes = psram_min_free;
    s_current.psram_largest_free_block_bytes = psram_largest_free;
    s_current.completed = true;

    s_samples[s_write_index] = s_current;
    s_write_index = (s_write_index + 1) % CLAW_LLM_PROFILE_SAMPLE_MAX;
    if (s_sample_count < CLAW_LLM_PROFILE_SAMPLE_MAX) {
        s_sample_count++;
    }
    s_open = false;
    taskEXIT_CRITICAL(&s_profile_lock);
}
