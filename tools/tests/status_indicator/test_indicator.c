/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "app_status_indicator.h"
#include "led_strip_rmt.h"

#define AUTO "1,auto,10,22c55e,ffffff,ef4444,22c55e,38bdf8,2563eb,a855f7,f59e0b"
#define MANUAL "1,manual,100,123456,ffffff,ef4444,22c55e,38bdf8,2563eb,a855f7,f59e0b"
#define DARK "1,manual,0,ffffff,ffffff,ef4444,22c55e,38bdf8,2563eb,a855f7,f59e0b"

static unsigned claims, releases, creates, deletes, writes, refreshes;
static bool owned, live, blocked, fail_new, fail_refresh, fail_delete, fail_release;
static uint32_t pending_rgb, actual_rgb;
static int marker;
static void *registry = &marker;

const char *claw_hw_key_gpio(char *buf, size_t size, int pin) {
    assert(pin == 38);
    assert(snprintf(buf, size, "gpio:%d", pin) > 0);
    return buf;
}
esp_err_t claw_hw_registry_claim(claw_hw_registry_handle_t reg, const claw_hw_claim_config_t *c, claw_hw_claim_id_t *out) {
    assert(reg == registry && !owned && c->resource_count == 1);
    assert(!strcmp(c->resources[0], "gpio:38") && !strcmp(c->owner, "status_indicator"));
    ++claims;
    if (blocked) return CLAW_HW_ERR_CONFLICT;
    owned = true; *out = 1; return ESP_OK;
}
esp_err_t claw_hw_registry_release(claw_hw_registry_handle_t reg, claw_hw_claim_id_t id) {
    assert(reg == registry && id == 1 && owned && !live);
    ++releases;
    if (fail_release) return ESP_FAIL;
    owned = false; return ESP_OK;
}
esp_err_t led_strip_new_rmt_device(const led_strip_config_t *s, const led_strip_rmt_config_t *r, led_strip_handle_t *out) {
    assert(owned && !live && s->strip_gpio_num == 38 && s->max_leds == 1);
    assert(s->led_model == LED_MODEL_WS2812 && s->color_component_format == LED_STRIP_COLOR_COMPONENT_FMT_GRB);
    assert(r->resolution_hz == 10000000);
    ++creates;
    if (fail_new) return ESP_FAIL;
    live = true; *out = &marker; return ESP_OK;
}
esp_err_t led_strip_set_pixel(led_strip_handle_t s, uint32_t i, uint32_t r, uint32_t g, uint32_t b) {
    assert(s == &marker && live && owned && i == 0 && r <= 255 && g <= 255 && b <= 255);
    ++writes; pending_rgb = (r << 16) | (g << 8) | b; return ESP_OK;
}
esp_err_t led_strip_refresh(led_strip_handle_t s) {
    assert(s == &marker && live && owned);
    ++refreshes;
    if (fail_refresh) return ESP_FAIL;
    actual_rgb = pending_rgb; return ESP_OK;
}
esp_err_t led_strip_del(led_strip_handle_t s) {
    assert(s == &marker && live && owned);
    ++deletes;
    if (fail_delete) return ESP_FAIL;
    live = false; return ESP_OK;
}
static app_indicator_status_t sample(const char *text, app_indicator_phase_t phase, uint64_t ms) {
    app_indicator_status_t out;
    app_status_indicator_update(registry, text, phase, ms, &out);
    assert(out.supported && out.owned == owned);
    if (out.rgb_known) assert(out.rgb == actual_rgb);
    return out;
}
int main(void) {
    app_indicator_config_t c;
    assert(app_indicator_parse(APP_INDICATOR_DEFAULT, &c));
    assert(c.mode == APP_INDICATOR_OFF && c.brightness == 10);
    assert(app_indicator_target_rgb(&c, APP_INDICATOR_BOOT) == 0);
    assert(app_indicator_parse(AUTO, &c));
    assert(app_indicator_target_rgb(&c, APP_INDICATOR_BOOT) == 0x1a1a1a);
    assert(app_indicator_target_rgb(&c, APP_INDICATOR_IDLE) == 0x031409);
    assert(app_indicator_parse(MANUAL, &c));
    assert(app_indicator_target_rgb(&c, APP_INDICATOR_ERROR) == 0x123456);
    const char *bad[] = {NULL,"", "1", "2,auto,10,000000", "1,auto,", "1,auto,-1,000000", "1,auto,101,000000", "1,auto,1000,000000", AUTO ",", AUTO "f", "1,off,1,1", "1,manual,1,xxxxxx"};
    for (unsigned i=0;i<sizeof(bad)/sizeof(*bad);i++) assert(!app_indicator_parse(bad[i], &c));
    assert(c.mode == APP_INDICATOR_MANUAL && c.manual_rgb == 0x123456);
    for (size_t i=0;i<strlen(AUTO);i++) {
        char truncated[APP_INDICATOR_CONFIG_LEN]; memcpy(truncated,AUTO,i); truncated[i]=0;
        assert(!app_indicator_parse(truncated,&c));
    }
    assert(sample(APP_INDICATOR_DEFAULT,APP_INDICATOR_BOOT,0).result==APP_INDICATOR_RESULT_OFF);
    assert(claims==0 && creates==0 && writes==0);
    blocked=true;
    assert(sample(AUTO,APP_INDICATOR_IDLE,5000).result==APP_INDICATOR_RESULT_CONFLICT);
    assert(claims==1 && creates==0);
    blocked=false;
    assert(sample(AUTO,APP_INDICATOR_LLM,10000).result==APP_INDICATOR_RESULT_CONFLICT);
    assert(claims==1);
    assert(sample(AUTO,APP_INDICATOR_IDLE,35000).result==APP_INDICATOR_RESULT_OK);
    assert(claims==2 && creates==1 && writes==1 && actual_rgb==0x031409);
    assert(sample(AUTO,APP_INDICATOR_IDLE,40000).result==APP_INDICATOR_RESULT_OK && writes==1);
    assert(sample(AUTO,APP_INDICATOR_LLM,45000).result==APP_INDICATOR_RESULT_OK && writes==2);
    assert(sample(MANUAL,APP_INDICATOR_ERROR,50000).result==APP_INDICATOR_RESULT_OK && actual_rgb==0x123456);
    assert(sample(MANUAL,APP_INDICATOR_IDLE,55000).result==APP_INDICATOR_RESULT_OK && writes==3);
    assert(sample(NULL,APP_INDICATOR_IDLE,60000).result==APP_INDICATOR_RESULT_CONFIG_ERROR && actual_rgb==0x123456);
    assert(sample(DARK,APP_INDICATOR_IDLE,65000).result==APP_INDICATOR_RESULT_OK && actual_rgb==0 && owned);
    assert(sample(APP_INDICATOR_DEFAULT,APP_INDICATOR_IDLE,70000).result==APP_INDICATOR_RESULT_OFF && !owned && !live);
    assert(deletes==1 && releases==1);
    fail_new=true;
    assert(sample(AUTO,APP_INDICATOR_IDLE,75000).result==APP_INDICATOR_RESULT_ERROR && !owned);
    assert(releases==2);
    fail_new=false;
    assert(sample(AUTO,APP_INDICATOR_IDLE,105000).result==APP_INDICATOR_RESULT_OK && owned);
    fail_refresh=true;
    assert(sample(APP_INDICATOR_DEFAULT,APP_INDICATOR_IDLE,110000).result==APP_INDICATOR_RESULT_ERROR && owned && live);
    fail_refresh=false;
    fail_delete=true;
    assert(sample(APP_INDICATOR_DEFAULT,APP_INDICATOR_IDLE,140000).result==APP_INDICATOR_RESULT_ERROR && owned && live && actual_rgb==0);
    fail_delete=false;
    fail_release=true;
    assert(sample(APP_INDICATOR_DEFAULT,APP_INDICATOR_IDLE,170000).result==APP_INDICATOR_RESULT_ERROR && owned && !live);
    fail_release=false;
    assert(sample(APP_INDICATOR_DEFAULT,APP_INDICATOR_IDLE,200000).result==APP_INDICATOR_RESULT_OFF && !owned);
    assert(sample("invalid",APP_INDICATOR_IDLE,205000).result==APP_INDICATOR_RESULT_CONFIG_ERROR && !owned);
    puts("PASS: indicator parse, all truncated inputs, RGB scaling, conflict/backoff, unchanged sample, manual/off, driver errors and lease cleanup");
    return 0;
}
