/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "llm/claw_llm_types.h"

/** Optional, off-by-default LLM request profiler.
 *
 *  What is measured and how coarse it is:
 *
 *  - One sample is recorded per finished LLM chat request
 *    (claw_llm_runtime_chat), not per agent run. A tool loop with three rounds
 *    therefore records three samples. Requests are sampled only when profiling
 *    was already enabled when the request started.
 *  - Memory numbers come from heap_caps_get_*(). *_free_before/after are
 *    INSTANT free sizes of one caps set; their delta is not peak usage and
 *    lumps together everything the allocator did in between.
 *    psram_min_free_bytes is the ESP-IDF heap watermark for MALLOC_CAP_SPIRAM:
 *    the lowest free size observed by the allocator since boot (this module
 *    never resets it), so it is a LOWER BOUND, not a per-request peak.
 *  - Timings have millisecond resolution and start at the runtime/transport
 *    boundaries, so context building and response delivery are outside them.
 *    A phase that rounds to 0 ms is indistinguishable from an unmeasured one
 *    and is reported as "not measured" (JSON null) by the status API.
 *  - Only heap allocations inside the sampled request are visible; static
 *    pools, DMA buffers and allocations of other tasks are not attributable.
 *  - The ring is a fixed static array: at most CLAW_LLM_PROFILE_SAMPLE_MAX
 *    samples are retained and the oldest is overwritten. Recording never
 *    allocates, never writes NVS/flash, and holds a single portMUX critical
 *    section for at most a struct copy.
 *  - A single "current" sample exists. Overlapping LLM requests (possible only
 *    when the diagnostic test panel calls the provider while the agent is
 *    waiting) are attributed to the newest request; the older request may lose
 *    its notes or be merged, and its sample may be dropped.
 *  - The mode never disables itself and is not persisted: it lasts until the
 *    next reboot.
 */

#define CLAW_LLM_PROFILE_SAMPLE_MAX 8

typedef struct {
    uint32_t seq;                     /* monotonic per recorded request */
    int64_t  captured_unix_seconds;   /* 0 when the clock is invalid -> JSON null */
    uint32_t duration_ms;             /* whole request */
    uint8_t  scope;                   /* 0 = production, 1 = diagnostic */
    uint8_t  status;                  /* claw_llm_request_status_t at completion */
    /* memory */
    uint32_t internal_free_before_bytes, internal_free_after_bytes;
    uint32_t psram_free_before_bytes, psram_free_after_bytes;
    uint32_t psram_min_free_bytes;            /* heap watermark, see limitation note */
    uint32_t psram_largest_free_block_bytes;
    /* sizes */
    uint32_t request_json_bytes, response_json_bytes;
    uint32_t system_prompt_bytes, history_json_bytes;
    /* timings (0 = not measured -> null) */
    uint32_t serialize_ms, http_ms, ttfb_ms, parse_ms, tool_ms;
    uint32_t agent_loop_iterations;
    bool     completed;
} claw_llm_profile_sample_t;

/* Firmware builds (ESP_PLATFORM) always link the real module. The host
 * regression harness (claw_endpoint/test_host) compiles claw_llm_runtime.c and
 * claw_llm_http_transport.c without claw_llm_profile.c, so non-firmware builds
 * get inline no-ops instead of unresolved symbols. claw_llm_profile.c defines
 * CLAW_LLM_PROFILE_IMPL before including this header so it always sees the
 * real API. */
#if defined(ESP_PLATFORM) || defined(CLAW_LLM_PROFILE_IMPL)

/** @brief Enable or disable recording. Disabling clears the retained samples. */
void claw_llm_profile_set_enabled(bool enabled);

/** @brief Cheap enabled check (one aligned flag read); the default is disabled. */
bool claw_llm_profile_is_enabled(void);

/** @brief Drop every retained sample; the enabled flag is not changed. */
void claw_llm_profile_reset(void);

/**
 * @brief Copy the retained samples, oldest first.
 *
 * @param out         Destination array (may be NULL when @p max_samples is 0).
 * @param max_samples Capacity of @p out in samples.
 * @return Number of samples written (at most CLAW_LLM_PROFILE_SAMPLE_MAX).
 */
size_t claw_llm_profile_snapshot(claw_llm_profile_sample_t *out, size_t max_samples);

/** @brief Name of the sampling method, reported as "method" in the JSON. */
const char *claw_llm_profile_method(void);

/**
 * @brief Open the current sample.
 *
 * Called by the agent loop with the sizes it knows before the runtime enters
 * the same request, and by claw_llm_runtime_chat() to confirm the request
 * start. The second begin of one request merges into the still-open sample
 * instead of discarding the noted sizes.
 */
void claw_llm_profile_request_begin(claw_llm_scope_t scope,
                                    uint32_t system_prompt_bytes,
                                    uint32_t history_json_bytes);

/** @brief Note the serialized request body size (bytes actually sent). */
void claw_llm_profile_note_request_json(uint32_t bytes);

/**
 * @brief Note the response size and the transport timings of one HTTP attempt.
 *
 * @param request_bytes Serialized request size; 0 keeps the value already
 *                      noted through claw_llm_profile_note_request_json().
 * @param response_bytes Body bytes received before parsing (0 = none received).
 * @param http_ms       Send + response read time (0 = not measured).
 * @param ttfb_ms       Time until the first response body byte (0 = not measured).
 */
void claw_llm_profile_note_http(uint32_t request_bytes,
                                uint32_t response_bytes,
                                uint32_t http_ms,
                                uint32_t ttfb_ms);

/** @brief Add tool execution time (attached to the open sample, else to the next one). */
void claw_llm_profile_note_tool(uint32_t tool_ms);

/** @brief Note the 1-based agent loop round that is issuing the request. */
void claw_llm_profile_note_iterations(uint32_t iterations);

/**
 * @brief Finish and commit the current sample.
 *
 * The PSRAM watermark and largest free block are read here (just before the
 * commit) because the allocator lock must not be taken inside the critical
 * section that guards the ring.
 */
void claw_llm_profile_request_end(claw_llm_request_status_t status,
                                  uint32_t duration_ms,
                                  uint32_t internal_before,
                                  uint32_t internal_after,
                                  uint32_t psram_before,
                                  uint32_t psram_after);

#else /* !ESP_PLATFORM && !CLAW_LLM_PROFILE_IMPL: host test builds */

static inline void claw_llm_profile_set_enabled(bool enabled) { (void)enabled; }
static inline bool claw_llm_profile_is_enabled(void) { return false; }
static inline void claw_llm_profile_reset(void) { }
static inline size_t claw_llm_profile_snapshot(claw_llm_profile_sample_t *out, size_t max_samples)
{
    (void)out;
    (void)max_samples;
    return 0;
}
static inline const char *claw_llm_profile_method(void) { return "heap_caps_sample"; }
static inline void claw_llm_profile_request_begin(claw_llm_scope_t scope,
                                                  uint32_t system_prompt_bytes,
                                                  uint32_t history_json_bytes)
{
    (void)scope;
    (void)system_prompt_bytes;
    (void)history_json_bytes;
}
static inline void claw_llm_profile_note_request_json(uint32_t bytes) { (void)bytes; }
static inline void claw_llm_profile_note_http(uint32_t request_bytes,
                                              uint32_t response_bytes,
                                              uint32_t http_ms,
                                              uint32_t ttfb_ms)
{
    (void)request_bytes;
    (void)response_bytes;
    (void)http_ms;
    (void)ttfb_ms;
}
static inline void claw_llm_profile_note_tool(uint32_t tool_ms) { (void)tool_ms; }
static inline void claw_llm_profile_note_iterations(uint32_t iterations) { (void)iterations; }
static inline void claw_llm_profile_request_end(claw_llm_request_status_t status,
                                                uint32_t duration_ms,
                                                uint32_t internal_before,
                                                uint32_t internal_after,
                                                uint32_t psram_before,
                                                uint32_t psram_after)
{
    (void)status;
    (void)duration_ms;
    (void)internal_before;
    (void)internal_after;
    (void)psram_before;
    (void)psram_after;
}

#endif
