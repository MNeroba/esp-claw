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

/* One owner for automatic and manual system indication. The existing Lua
 * LED driver uses the same canonical GPIO lease, so it cannot race our RMT. */
static claw_hw_claim_id_t s_claim;
static led_strip_handle_t s_strip;
static char s_settings[APP_INDICATOR_CONFIG_LEN];
static app_indicator_result_t s_result;
static bool s_rgb_known;
static uint32_t s_rgb;
static uint64_t s_retry_at;

static esp_err_t release_claim(claw_hw_registry_handle_t registry)
{
    if (!s_claim) return ESP_OK;
    esp_err_t err = claw_hw_registry_release(registry, s_claim);
    if (err == ESP_OK) s_claim = CLAW_HW_CLAIM_INVALID;
    return err;
}

static esp_err_t ensure_strip(claw_hw_registry_handle_t registry)
{
    if (s_strip) return ESP_OK;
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
    }
    return err;
}

static esp_err_t turn_off(claw_hw_registry_handle_t registry)
{
    if (s_strip) {
        /* Keep ownership on failure; a later sample retries. Releasing a
         * still-lit or live driver would falsely acknowledge the OFF request. */
        esp_err_t err = write_rgb(0);
        if (err != ESP_OK) return err;
        err = led_strip_del(s_strip);
        if (err != ESP_OK) return err;
        s_strip = NULL;
    }
    s_rgb_known = false; /* Once released, Lua may control the physical LED. */
    return release_claim(registry);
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
        esp_err_t err = turn_off(registry);
        s_result = err == ESP_OK ? (valid ? APP_INDICATOR_RESULT_OFF : APP_INDICATOR_RESULT_CONFIG_ERROR)
                                  : APP_INDICATOR_RESULT_ERROR;
        s_retry_at = err == ESP_OK ? 0 : now_ms + INDICATOR_RETRY_MS;
    } else {
        esp_err_t err = ensure_strip(registry);
        if (err == ESP_OK) err = write_rgb(app_indicator_target_rgb(&config, phase));
        s_result = err == ESP_OK ? APP_INDICATOR_RESULT_OK :
                   err == CLAW_HW_ERR_CONFLICT ? APP_INDICATOR_RESULT_CONFLICT : APP_INDICATOR_RESULT_ERROR;
        s_retry_at = err == ESP_OK ? 0 : now_ms + INDICATOR_RETRY_MS;
    }
    fill_report(out, phase);
#else
    (void)registry;
    (void)settings;
    (void)phase;
    (void)now_ms;
#endif
}
