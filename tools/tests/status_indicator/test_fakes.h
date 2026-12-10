/* SPDX-License-Identifier: Apache-2.0 */
/* Shared host fakes for the production status-indicator controller.
 * Included by exactly one test translation unit per binary. */
#pragma once

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "app_status_indicator.h"
#include "led_strip_rmt.h"

static unsigned claims, releases, creates, deletes, writes, refreshes;
static bool owned, live, blocked, fail_new, fail_refresh, fail_delete, fail_release, fail_write;
static uint32_t pending_rgb, actual_rgb;
static int marker;
static void *registry = &marker;

static inline void reset_test_world(void)
{
    assert(!live);
    claims = releases = creates = deletes = writes = refreshes = 0;
    owned = live = blocked = false;
    fail_new = fail_refresh = fail_delete = fail_release = fail_write = false;
    pending_rgb = actual_rgb = 0;
}

const char *claw_hw_key_gpio(char *buf, size_t size, int pin)
{
    assert(pin == 38);
    assert(snprintf(buf, size, "gpio:%d", pin) > 0);
    return buf;
}

esp_err_t claw_hw_registry_claim(claw_hw_registry_handle_t reg, const claw_hw_claim_config_t *c,
                                 claw_hw_claim_id_t *out)
{
    assert(reg == registry && !owned && c->resource_count == 1);
    assert(!strcmp(c->resources[0], "gpio:38") && !strcmp(c->owner, "status_indicator"));
    ++claims;
    if (blocked) return CLAW_HW_ERR_CONFLICT;
    owned = true;
    *out = 1;
    return ESP_OK;
}

esp_err_t claw_hw_registry_release(claw_hw_registry_handle_t reg, claw_hw_claim_id_t id)
{
    assert(reg == registry && id == 1 && owned && !live);
    ++releases;
    if (fail_release) return ESP_FAIL;
    owned = false;
    return ESP_OK;
}

esp_err_t led_strip_new_rmt_device(const led_strip_config_t *s, const led_strip_rmt_config_t *r,
                                   led_strip_handle_t *out)
{
    assert(owned && !live && s->strip_gpio_num == 38 && s->max_leds == 1);
    assert(s->led_model == LED_MODEL_WS2812 &&
           s->color_component_format == LED_STRIP_COLOR_COMPONENT_FMT_GRB);
    assert(r->resolution_hz == 10000000);
    ++creates;
    if (fail_new) return ESP_FAIL;
    live = true;
    *out = &marker;
    return ESP_OK;
}

esp_err_t led_strip_set_pixel(led_strip_handle_t s, uint32_t i, uint32_t r, uint32_t g, uint32_t b)
{
    assert(s == &marker && live && owned && i == 0 && r <= 255 && g <= 255 && b <= 255);
    ++writes;
    if (fail_write) return ESP_FAIL;
    pending_rgb = (r << 16) | (g << 8) | b;
    return ESP_OK;
}

esp_err_t led_strip_refresh(led_strip_handle_t s)
{
    assert(s == &marker && live && owned);
    ++refreshes;
    if (fail_refresh) return ESP_FAIL;
    actual_rgb = pending_rgb;
    return ESP_OK;
}

esp_err_t led_strip_del(led_strip_handle_t s)
{
    assert(s == &marker && live && owned);
    ++deletes;
    if (fail_delete) return ESP_FAIL;
    live = false;
    return ESP_OK;
}

static app_indicator_status_t sample(const char *text, app_indicator_phase_t phase, uint64_t ms)
{
    app_indicator_status_t out;
    app_status_indicator_update(registry, text, phase, ms, &out);
    assert(out.supported && out.owned == owned);
    if (out.rgb_known) assert(out.rgb == actual_rgb);
    return out;
}
