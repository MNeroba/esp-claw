/* SPDX-License-Identifier: Apache-2.0 */
#include "app_status_indicator.h"

#include <string.h>
#include "sdkconfig.h"

#if CONFIG_APP_CLAW_LUA_MODULE_LED_STRIP && defined(CONFIG_ESP_BOARD_NAME)
#include "led_strip.h"
#include "led_strip_rmt.h"
#include "led_strip_types.h"

#define INDICATOR_BOARD "esp32_s3_n16r8"
#define INDICATOR_GPIO 38
#define INDICATOR_RETRY_MS 30000U
/* Bound both the number of failed output attempts before touching the driver
 * and the number of deletion attempts on a handle that may be partially
 * deleted by led_strip_rmt_del(). */
#define INDICATOR_MAX_WRITE_FAILURES 3U
#define INDICATOR_MAX_DELETE_FAILURES 3U
/* A deleted driver is recreated at most this many times without a successful
 * write. After that the controller reports a stable ERROR and keeps the lease:
 * it has no evidence that the physical LED reached a safe state. */
#define INDICATOR_MAX_RECOVERY_CYCLES 2U

/* One owner for automatic and manual system indication. The existing Lua
 * LED driver uses the same canonical GPIO lease, so it cannot race our RMT. */
static claw_hw_claim_id_t s_claim;
static led_strip_handle_t s_strip;
static char s_settings[APP_INDICATOR_CONFIG_LEN];
static app_indicator_result_t s_result;
static bool s_rgb_known;
static uint32_t s_rgb;
static uint64_t s_retry_at;
static uint8_t s_write_failures;
static uint8_t s_delete_failures;
static uint8_t s_recovery_cycles;
/* The handle may have been partially deleted. Do not write to it again until
 * deletion either succeeds or the bounded retry limit is reached. */
static bool s_write_blocked;
/* The pending deletion follows persistent output failure, so a successful
 * deletion does not prove that the LED is off. */
static bool s_delete_is_recovery;
/* A driver was deleted and the lease is still held; output is not proven yet. */
static bool s_recovery_pending;
/* Stable unavailable state. Ownership is retained when the lease is held. */
static bool s_unavailable;

static esp_err_t release_claim(claw_hw_registry_handle_t registry)
{
    if (!s_claim) return ESP_OK;
    esp_err_t err = claw_hw_registry_release(registry, s_claim);
    if (err == ESP_OK) {
        s_claim = CLAW_HW_CLAIM_INVALID;
        s_recovery_cycles = 0;
    }
    return err;
}

/* Delete the current driver. `recovery` means the requested output was not
 * proven before deletion. On success the handle is cleared; the caller decides
 * whether the retained lease may be released. On failure the handle is kept and
 * output is blocked because the SDK deletes the RMT channel before its encoder
 * and can leave a partially deleted handle after an error. */
static esp_err_t delete_driver(bool recovery)
{
    if (!s_strip) return ESP_OK;
    if (s_delete_failures >= INDICATOR_MAX_DELETE_FAILURES) {
        s_unavailable = true;
        return ESP_ERR_INVALID_STATE;
    }
    ++s_delete_failures;
    esp_err_t err = led_strip_del(s_strip);
    if (err != ESP_OK) {
        s_write_blocked = true;
        s_delete_is_recovery = recovery;
        if (s_delete_failures >= INDICATOR_MAX_DELETE_FAILURES) s_unavailable = true;
        return err;
    }
    s_strip = NULL;
    s_write_blocked = false;
    s_delete_is_recovery = false;
    s_write_failures = 0;
    s_delete_failures = 0;
    s_rgb_known = false;
    if (recovery) {
        s_recovery_pending = true;
        if (s_recovery_cycles < UINT8_MAX) ++s_recovery_cycles;
        if (s_recovery_cycles >= INDICATOR_MAX_RECOVERY_CYCLES) s_unavailable = true;
    } else {
        s_recovery_pending = false;
        s_recovery_cycles = 0;
    }
    return ESP_OK;
}

static esp_err_t ensure_strip(claw_hw_registry_handle_t registry)
{
    if (s_strip) return s_write_blocked ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (s_unavailable) return ESP_ERR_INVALID_STATE;
    if (!registry) return ESP_ERR_INVALID_STATE;
    if (!s_claim) {
        char key[CLAW_HW_KEY_SIZE];
        const char *resources[] = {claw_hw_key_gpio(key, sizeof(key), INDICATOR_GPIO)};
        if (!resources[0]) return ESP_ERR_INVALID_ARG;
        const claw_hw_claim_config_t claim = {
            .owner = "status_indicator", .resources = resources, .resource_count = 1,
        };
        esp_err_t err = claw_hw_registry_claim(registry, &claim, &s_claim);
        if (err != ESP_OK) return err;
        s_recovery_cycles = 0;
    }
    const led_strip_config_t strip_config = {
        .strip_gpio_num = INDICATOR_GPIO, .max_leds = 1,
        .led_model = LED_MODEL_WS2812, .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
    };
    const led_strip_rmt_config_t rmt_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT, .resolution_hz = 10000000,
    };
    esp_err_t err = led_strip_new_rmt_device(&strip_config, &rmt_config, &s_strip);
    if (err != ESP_OK) {
        /* The SDK only transfers ownership on success. Never release a live handle. */
        if (!s_strip) (void)release_claim(registry);
    }
    return err;
}

static esp_err_t write_rgb(uint32_t rgb)
{
    if (s_rgb_known && s_rgb == rgb) return ESP_OK;
    s_rgb_known = false;
    esp_err_t err = led_strip_set_pixel(s_strip, 0, (rgb >> 16) & 255U,
                                        (rgb >> 8) & 255U, rgb & 255U);
    if (err == ESP_OK) err = led_strip_refresh(s_strip);
    if (err == ESP_OK) {
        s_rgb = rgb;
        s_rgb_known = true;
        s_write_failures = 0;
    }
    return err;
}

/* Recreate or reuse the driver and apply one requested colour. A persistent
 * output failure ends with the driver deleted if that succeeds; the next
 * sample (after the bounded retry delay) recreates it while the lease is held. */
static esp_err_t indicator_enable(claw_hw_registry_handle_t registry, uint32_t rgb)
{
    esp_err_t err;

    if (s_unavailable) return ESP_ERR_INVALID_STATE;
    if (s_strip && s_write_blocked) {
        err = delete_driver(s_delete_is_recovery);
        if (err != ESP_OK) return err;
        /* Do not recreate in the same sample: the next bounded retry proves
         * whether deletion actually restored a usable driver. */
        return ESP_ERR_INVALID_STATE;
    }
    err = ensure_strip(registry);
    if (err != ESP_OK) return err;
    err = write_rgb(rgb);
    if (err == ESP_OK) {
        s_write_failures = 0;
        s_delete_failures = 0;
        s_recovery_cycles = 0;
        s_recovery_pending = false;
        return ESP_OK;
    }
    if (s_write_failures < UINT8_MAX) ++s_write_failures;
    if (s_write_failures < INDICATOR_MAX_WRITE_FAILURES) return err;
    s_write_blocked = true;
    err = delete_driver(true);
    if (err != ESP_OK) return err;
    return ESP_ERR_INVALID_STATE;
}

/* Request OFF. The lease is released only after a successful black refresh and
 * a successful driver deletion. If the driver had to be deleted without a
 * proven blackout, the lease is retained and the next sample recreates a driver
 * to prove the blackout before release. */
static esp_err_t indicator_disable(claw_hw_registry_handle_t registry)
{
    esp_err_t err;

    if (s_unavailable) return ESP_ERR_INVALID_STATE;
    if (s_strip && s_write_blocked) {
        bool recovery = s_delete_is_recovery;
        err = delete_driver(recovery);
        if (err != ESP_OK) return err;
        if (recovery) return ESP_ERR_INVALID_STATE;
        s_recovery_pending = false;
        return release_claim(registry);
    }
    if (!s_strip && s_recovery_pending) {
        /* The driver was deleted without blackout evidence. Recreate it while
         * retaining the lease so OFF can be proven rather than assumed. */
        err = ensure_strip(registry);
        if (err != ESP_OK) return err;
    }
    if (s_strip) {
        err = write_rgb(0);
        if (err != ESP_OK) {
            if (s_write_failures < UINT8_MAX) ++s_write_failures;
            if (s_write_failures < INDICATOR_MAX_WRITE_FAILURES) return err;
            s_write_blocked = true;
            err = delete_driver(true);
            if (err != ESP_OK) return err;
            return ESP_ERR_INVALID_STATE;
        }
        err = delete_driver(false);
        if (err != ESP_OK) return err;
        s_recovery_pending = false;
        return release_claim(registry);
    }
    s_rgb_known = false;
    s_recovery_pending = false;
    return release_claim(registry);
}

static app_indicator_result_t failure_result(esp_err_t err)
{
    if (err == CLAW_HW_ERR_CONFLICT) return APP_INDICATOR_RESULT_CONFLICT;
    if (s_unavailable || s_write_blocked) return APP_INDICATOR_RESULT_ERROR;
    /* PENDING only while the deleted driver has not been recreated yet. */
    if (s_recovery_pending && !s_strip) return APP_INDICATOR_RESULT_PENDING;
    return APP_INDICATOR_RESULT_ERROR;
}

static void fill_report(app_indicator_status_t *out, app_indicator_phase_t phase)
{
    *out = (app_indicator_status_t){
        .supported = true, .owned = s_claim != CLAW_HW_CLAIM_INVALID,
        .rgb_known = s_rgb_known, .phase = phase, .result = s_result, .rgb = s_rgb,
    };
}
#endif

void app_status_indicator_update(claw_hw_registry_handle_t registry, const char *settings,
                                 app_indicator_phase_t phase, uint64_t now_ms,
                                 app_indicator_status_t *out)
{
    if (!out) return;
    *out = (app_indicator_status_t){0};
#if CONFIG_APP_CLAW_LUA_MODULE_LED_STRIP && defined(CONFIG_ESP_BOARD_NAME)
    if (strcmp(CONFIG_ESP_BOARD_NAME, INDICATOR_BOARD) != 0 || !registry) return;
    if (!settings) {
        fill_report(out, phase);
        out->result = APP_INDICATOR_RESULT_CONFIG_ERROR;
        return; /* No valid snapshot: never toggle a known live setting. */
    }
    app_indicator_config_t config;
    bool valid = app_indicator_parse(settings, &config);
    const char *effective = valid ? settings : APP_INDICATOR_DEFAULT;
    if (!valid) (void)app_indicator_parse(effective, &config);
    bool changed = strcmp(s_settings, effective) != 0;
    if (changed) {
        memcpy(s_settings, effective, strlen(effective) + 1);
        s_retry_at = 0;
    }
    if (now_ms < s_retry_at) {
        fill_report(out, phase);
        return;
    }
    if (config.mode == APP_INDICATOR_OFF) {
        esp_err_t err = indicator_disable(registry);
        if (err == ESP_OK) {
            s_result = valid ? APP_INDICATOR_RESULT_OFF : APP_INDICATOR_RESULT_CONFIG_ERROR;
            s_retry_at = 0;
        } else {
            s_result = failure_result(err);
            s_retry_at = now_ms + INDICATOR_RETRY_MS;
        }
    } else {
        esp_err_t err = indicator_enable(registry, app_indicator_target_rgb(&config, phase));
        if (err == ESP_OK) {
            s_result = APP_INDICATOR_RESULT_OK;
            s_retry_at = 0;
        } else {
            s_result = failure_result(err);
            s_retry_at = now_ms + INDICATOR_RETRY_MS;
        }
    }
    fill_report(out, phase);
#else
    (void)registry;
    (void)settings;
    (void)phase;
    (void)now_ms;
#endif
}
