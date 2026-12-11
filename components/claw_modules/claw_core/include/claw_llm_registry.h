/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

/*
 * Read-only view of the LLM backend registry.
 *
 * Built-in backends are always present. Custom backends registered through
 * claw_llm_register_custom_backend()/claw_core_llm_register_custom_backend()
 * become visible immediately, which lets configuration validation reject an
 * unknown backend before it is saved while still accepting a backend that
 * is registered later during startup.
 *
 * IDs are unique. Enumeration returns the built-ins first and then custom
 * registrations newest-first. Registration and these readers are not
 * synchronized: register during startup before concurrent configuration
 * validation or LLM request handling begins.
 */
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Number of backend IDs currently known (built-in + custom). */
size_t claw_llm_backend_registry_count(void);

/**
 * @brief Backend ID at @p index, or NULL when @p index is out of range.
 *
 * The returned pointer is borrowed and remains valid for the application
 * lifetime.
 */
const char *claw_llm_backend_registry_id_at(size_t index);

/**
 * @brief True when @p id is currently a registered backend ID.
 *
 * Matching is exact (case-sensitive), mirroring the runtime lookup. NULL and
 * the empty string are not backend IDs and return false.
 */
bool claw_llm_backend_registry_contains(const char *id);

#ifdef __cplusplus
}
#endif
