/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "llm/backends/claw_llm_backend_custom.h"

#include <stdlib.h>
#include <string.h>

#include "claw_llm_registry.h"
#include "llm/backends/claw_llm_backend_anthropic.h"
#include "llm/backends/claw_llm_backend_openai_compatible.h"
#include "llm/backends/claw_llm_backend_openai_responses.h"

typedef struct custom_backend_registration_node {
    claw_llm_custom_backend_registration_t registration;
    struct custom_backend_registration_node *next;
} custom_backend_registration_node_t;

static custom_backend_registration_node_t *s_registrations = NULL;

typedef const claw_llm_backend_registration_t *(*builtin_backend_registration_getter_t)(void);

static const builtin_backend_registration_getter_t s_builtin_getters[] = {
    claw_llm_backend_openai_compatible_registration,
    claw_llm_backend_openai_responses_registration,
    claw_llm_backend_anthropic_registration,
};

static const claw_llm_backend_registration_t *builtin_registration_at(size_t index)
{
    for (size_t i = 0; i < sizeof(s_builtin_getters) / sizeof(s_builtin_getters[0]); i++) {
        const claw_llm_backend_registration_t *registration = s_builtin_getters[i]();

        if (!registration || !registration->id) {
            continue;
        }
        if (index == 0) {
            return registration;
        }
        index--;
    }
    return NULL;
}

static size_t builtin_registration_count(void)
{
    size_t count = 0;

    for (size_t i = 0; i < sizeof(s_builtin_getters) / sizeof(s_builtin_getters[0]); i++) {
        const claw_llm_backend_registration_t *registration = s_builtin_getters[i]();

        if (registration && registration->id) {
            count++;
        }
    }
    return count;
}

static const claw_llm_backend_registration_t *find_builtin_backend_registration(const char *id)
{
    if (!id || !id[0]) {
        return NULL;
    }

    for (size_t i = 0; i < sizeof(s_builtin_getters) / sizeof(s_builtin_getters[0]); i++) {
        const claw_llm_backend_registration_t *registration = s_builtin_getters[i]();

        if (registration && registration->id && strcmp(registration->id, id) == 0) {
            return registration;
        }
    }

    return NULL;
}

static const claw_llm_backend_registration_t *find_custom_backend_registration(const char *id)
{
    custom_backend_registration_node_t *node = s_registrations;

    if (!id || !id[0]) {
        return NULL;
    }

    while (node) {
        if (strcmp(node->registration.id, id) == 0) {
            return &node->registration;
        }
        node = node->next;
    }

    return NULL;
}

const claw_llm_backend_registration_t *claw_llm_find_backend_registration(const char *id)
{
    const claw_llm_backend_registration_t *registration = find_builtin_backend_registration(id);

    if (registration) {
        return registration;
    }

    return find_custom_backend_registration(id);
}

size_t claw_llm_backend_registry_count(void)
{
    size_t count = builtin_registration_count();

    for (const custom_backend_registration_node_t *node = s_registrations;
            node; node = node->next) {
        count++;
    }
    return count;
}

const char *claw_llm_backend_registry_id_at(size_t index)
{
    size_t builtin_count = builtin_registration_count();
    const claw_llm_backend_registration_t *registration;

    if (index < builtin_count) {
        registration = builtin_registration_at(index);
        return registration ? registration->id : NULL;
    }

    index -= builtin_count;
    for (const custom_backend_registration_node_t *node = s_registrations;
            node; node = node->next) {
        if (index == 0) {
            return node->registration.id;
        }
        index--;
    }
    return NULL;
}

bool claw_llm_backend_registry_contains(const char *id)
{
    return claw_llm_find_backend_registration(id) != NULL;
}

const claw_llm_backend_vtable_t *claw_llm_find_custom_backend(const char *id)
{
    const claw_llm_backend_registration_t *registration = find_custom_backend_registration(id);

    return registration ? registration->vtable : NULL;
}

esp_err_t claw_llm_register_custom_backend(const claw_llm_custom_backend_registration_t *registration)
{
    custom_backend_registration_node_t *node;

    if (!registration || !registration->id || !registration->vtable) {
        return ESP_ERR_INVALID_ARG;
    }
    if (claw_llm_find_backend_registration(registration->id)) {
        return ESP_ERR_INVALID_STATE;
    }

    node = calloc(1, sizeof(*node));
    if (!node) {
        return ESP_ERR_NO_MEM;
    }

    node->registration = *registration;
    node->next = s_registrations;
    s_registrations = node;
    return ESP_OK;
}
