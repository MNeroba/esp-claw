/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Administrator-pinned context.
 *
 * Items stored with the "pinned" tag are injected into the system context of
 * every request so an important fact survives session switches and compaction.
 * The rendered block is cached and rebuilt only when stored items change.
 */
#include "claw_memory_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CLAW_MEMORY_PINNED_TAG        "pinned"
#define CLAW_MEMORY_PINNED_MAX_ITEMS  8
#define CLAW_MEMORY_PINNED_ITEM_CHARS 180
#define CLAW_MEMORY_PINNED_CACHE_MAX  1200

static char s_pinned_cache[CLAW_MEMORY_PINNED_CACHE_MAX];
static uint32_t s_pinned_built_generation;
static bool s_pinned_built;

static bool pinned_item_matches(const claw_memory_item_t *item)
{
    return item && !item->deleted && item->content[0] &&
           strstr(item->tags, CLAW_MEMORY_PINNED_TAG) != NULL;
}

static void pinned_rebuild(void)
{
    claw_memory_item_list_t items = {0};
    size_t used;
    int count = 0;

    s_pinned_cache[0] = '\0';
    s_pinned_built_generation = claw_memory_items_generation();
    s_pinned_built = true;

    /* The first build after boot must scan even without a hint: pinned items
     * may already exist on disk. */
    if (claw_memory_load_current_items(&items) != ESP_OK) {
        return;
    }
    used = (size_t)snprintf(s_pinned_cache, sizeof(s_pinned_cache),
                            "Pinned context from the administrator "
                            "(always relevant, do not drop it):");
    for (size_t i = 0; i < items.count && count < CLAW_MEMORY_PINNED_MAX_ITEMS; i++) {
        const claw_memory_item_t *item = &items.items[i];
        char snippet[CLAW_MEMORY_PINNED_ITEM_CHARS + 4];
        int written;

        if (!pinned_item_matches(item)) {
            continue;
        }
        strlcpy(snippet, item->content, sizeof(snippet));
        if (strlen(item->content) >= sizeof(snippet) - 3) {
            strlcpy(snippet + sizeof(snippet) - 4, "...", 4);
        }
        written = snprintf(s_pinned_cache + used, sizeof(s_pinned_cache) - used,
                           "\n- %s", snippet);
        if (written <= 0 || (size_t)written >= sizeof(s_pinned_cache) - used) {
            s_pinned_cache[used] = '\0';
            break;
        }
        used += (size_t)written;
        count++;
    }
    claw_memory_item_list_free(&items);
    if (count == 0) {
        s_pinned_cache[0] = '\0';
        claw_memory_set_pinned_hint(false);
    }
}

static esp_err_t claw_memory_pinned_collect(const claw_core_request_t *request,
                                            claw_core_context_t *out_context,
                                            void *user_ctx)
{
    (void)request;
    (void)user_ctx;

    if (!out_context) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_context, 0, sizeof(*out_context));
    if (!claw_memory_is_ready()) {
        return ESP_ERR_NOT_FOUND;
    }
    if (!s_pinned_built) {
        pinned_rebuild();
    } else if (claw_memory_has_pinned_hint() &&
               s_pinned_built_generation != claw_memory_items_generation()) {
        pinned_rebuild();
    }
    if (!s_pinned_cache[0]) {
        return ESP_ERR_NOT_FOUND;
    }
    out_context->kind = CLAW_CORE_CONTEXT_KIND_SYSTEM_PROMPT;
    out_context->content = strdup(s_pinned_cache);
    return out_context->content ? ESP_OK : ESP_ERR_NO_MEM;
}

const claw_core_context_provider_t claw_memory_pinned_provider = {
    .name = "Pinned Context",
    .collect = claw_memory_pinned_collect,
    .user_ctx = NULL,
    .flags = 0,
};
