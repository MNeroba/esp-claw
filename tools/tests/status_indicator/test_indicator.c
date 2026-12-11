/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "app_status_indicator.h"
#include "test_fakes.h"

#define AUTO "1,auto,10,22c55e,ffffff,ef4444,22c55e,38bdf8,2563eb,a855f7,f59e0b"
#define MANUAL "1,manual,100,123456,ffffff,ef4444,22c55e,38bdf8,2563eb,a855f7,f59e0b"
#define DARK "1,manual,0,ffffff,ffffff,ef4444,22c55e,38bdf8,2563eb,a855f7,f59e0b"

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
    /* Brightness is applied per channel; 1% and 50% must not swap R/G/B. */
    assert(app_indicator_parse("1,manual,1,ffffff,ffffff,ef4444,22c55e,38bdf8,2563eb,a855f7,f59e0b", &c));
    assert(app_indicator_target_rgb(&c, APP_INDICATOR_IDLE) == 0x030303);
    assert(app_indicator_parse("1,manual,50,102030,ffffff,ef4444,22c55e,38bdf8,2563eb,a855f7,f59e0b", &c));
    assert(app_indicator_target_rgb(&c, APP_INDICATOR_IDLE) == 0x081018);
    assert(app_indicator_parse("1,manual,100,010203,ffffff,ef4444,22c55e,38bdf8,2563eb,a855f7,f59e0b", &c));
    assert(app_indicator_target_rgb(&c, APP_INDICATOR_IDLE) == 0x010203);
    const char *bad[] = {NULL,"", "1", "2,auto,10,000000", "1,auto,", "1,auto,-1,000000", "1,auto,101,000000", "1,auto,1000,000000", AUTO ",", AUTO "f", "1,off,1,1", "1,manual,1,xxxxxx"};
    for (unsigned i=0;i<sizeof(bad)/sizeof(*bad);i++) assert(!app_indicator_parse(bad[i], &c));
    assert(app_indicator_parse(MANUAL, &c));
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
