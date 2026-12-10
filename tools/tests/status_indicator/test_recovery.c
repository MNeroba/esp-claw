/* SPDX-License-Identifier: Apache-2.0 */
/* RGB-01: a persistent refresh/set-pixel failure must not retain a driver
 * forever. These scenarios cover deletion-based recovery, unproven blackout
 * reporting and OFF/recreate. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "app_status_indicator.h"
#include "test_fakes.h"

#define AUTO "1,auto,10,22c55e,ffffff,ef4444,22c55e,38bdf8,2563eb,a855f7,f59e0b"

int main(void)
{
    app_indicator_status_t st;
    unsigned del_before;
    unsigned rel_before;
    unsigned create_before;

    /* Start with automatic indication on a healthy driver. */
    assert(sample(APP_INDICATOR_DEFAULT, APP_INDICATOR_BOOT, 0).result == APP_INDICATOR_RESULT_OFF);
    assert(sample(AUTO, APP_INDICATOR_IDLE, 1000).result == APP_INDICATOR_RESULT_OK);
    assert(owned && live);

    /* Persistent refresh failure while OFF: nothing is deleted before the
     * bounded write-failure threshold, and blackout is never acknowledged. */
    fail_refresh = true;
    assert(sample(APP_INDICATOR_DEFAULT, APP_INDICATOR_IDLE, 2000).result == APP_INDICATOR_RESULT_ERROR);
    assert(owned && live && !deletes);
    assert(sample(APP_INDICATOR_DEFAULT, APP_INDICATOR_IDLE, 32000).result == APP_INDICATOR_RESULT_ERROR);
    assert(owned && live && deletes == 0);
    del_before = deletes;
    rel_before = releases;
    st = sample(APP_INDICATOR_DEFAULT, APP_INDICATOR_IDLE, 62000);
    assert(st.result == APP_INDICATOR_RESULT_PENDING);
    assert(owned && !live && !st.rgb_known);
    assert(deletes == del_before + 1 && releases == rel_before);

    /* The driver was deleted but black was not proven. Recreate it under the
     * retained lease, prove black, delete again and release for Lua. */
    fail_refresh = false;
    create_before = creates;
    del_before = deletes;
    rel_before = releases;
    assert(sample(APP_INDICATOR_DEFAULT, APP_INDICATOR_IDLE, 92000).result == APP_INDICATOR_RESULT_OFF);
    assert(!owned && !live);
    assert(creates == create_before + 1 && deletes == del_before + 1 && releases == rel_before + 1);

    /* Active mode recovery: after the bounded failures the driver is deleted,
     * the next sample recreates it and a successful write restores service. */
    assert(sample(AUTO, APP_INDICATOR_IDLE, 122000).result == APP_INDICATOR_RESULT_OK);
    assert(owned && live);
    fail_refresh = true;
    assert(sample(AUTO, APP_INDICATOR_LLM, 152000).result == APP_INDICATOR_RESULT_ERROR);
    assert(sample(AUTO, APP_INDICATOR_TOOL, 182000).result == APP_INDICATOR_RESULT_ERROR);
    st = sample(AUTO, APP_INDICATOR_ERROR, 212000);
    assert(st.result == APP_INDICATOR_RESULT_PENDING);
    assert(owned && !live && !st.rgb_known);
    fail_refresh = false;
    create_before = creates;
    assert(sample(AUTO, APP_INDICATOR_IDLE, 242000).result == APP_INDICATOR_RESULT_OK);
    assert(owned && live && creates == create_before + 1);

    /* The same bounded recovery applies to persistent set_pixel failures. */
    fail_write = true;
    assert(sample(AUTO, APP_INDICATOR_LLM, 272000).result == APP_INDICATOR_RESULT_ERROR);
    assert(sample(AUTO, APP_INDICATOR_TOOL, 302000).result == APP_INDICATOR_RESULT_ERROR);
    assert(sample(AUTO, APP_INDICATOR_ERROR, 332000).result == APP_INDICATOR_RESULT_PENDING);
    assert(owned && !live);
    fail_write = false;
    st = sample(AUTO, APP_INDICATOR_IDLE, 362000);
    assert(st.result == APP_INDICATOR_RESULT_OK);
    assert(owned && live && st.rgb_known);

    /* A transient set_pixel failure below the threshold must not delete the
     * driver or count as a recovery cycle. */
    const unsigned deletes_before_transient = deletes;
    fail_write = true;
    assert(sample(AUTO, APP_INDICATOR_LLM, 392000).result == APP_INDICATOR_RESULT_ERROR);
    fail_write = false;
    assert(sample(AUTO, APP_INDICATOR_TOOL, 422000).result == APP_INDICATOR_RESULT_OK);
    assert(deletes == deletes_before_transient && owned && live);

    puts("PASS: persistent refresh/set_pixel failure recovers through bounded deletion, "
         "OFF is reported pending until black is proven, and OFF/recreate releases the lease");
    return 0;
}
