/* SPDX-License-Identifier: Apache-2.0 */
/* RGB-01: deletion succeeds but every recreated driver keeps failing output.
 * The recovery cycle is bounded; afterwards the controller keeps the lease
 * (no blackout evidence) and reports a stable ERROR. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "app_status_indicator.h"
#include "test_fakes.h"

#define AUTO "1,auto,10,22c55e,ffffff,ef4444,22c55e,38bdf8,2563eb,a855f7,f59e0b"

int main(void)
{
    assert(sample(APP_INDICATOR_DEFAULT, APP_INDICATOR_BOOT, 0).result == APP_INDICATOR_RESULT_OFF);
    assert(sample(AUTO, APP_INDICATOR_IDLE, 1000).result == APP_INDICATOR_RESULT_OK);

    fail_refresh = true;
    assert(sample(AUTO, APP_INDICATOR_LLM, 2000).result == APP_INDICATOR_RESULT_ERROR);
    assert(sample(AUTO, APP_INDICATOR_TOOL, 32000).result == APP_INDICATOR_RESULT_ERROR);
    assert(sample(AUTO, APP_INDICATOR_ERROR, 62000).result == APP_INDICATOR_RESULT_PENDING);
    assert(owned && !live && deletes == 1 && !releases);

    /* Recreate once; the new driver fails persistently and is deleted. This is
     * the second and final automatic recovery cycle. */
    assert(sample(AUTO, APP_INDICATOR_IDLE, 92000).result == APP_INDICATOR_RESULT_ERROR);
    assert(sample(AUTO, APP_INDICATOR_LLM, 122000).result == APP_INDICATOR_RESULT_ERROR);
    assert(sample(AUTO, APP_INDICATOR_TOOL, 152000).result == APP_INDICATOR_RESULT_ERROR);
    assert(owned && !live && deletes == 2 && !releases);

    /* Stable unavailable: no further driver work and no lease release because
     * the physical LED state (and therefore blackout) was never proven. */
    fail_refresh = false;
    const unsigned writes_at_stop = writes;
    const unsigned refreshes_at_stop = refreshes;
    const unsigned creates_at_stop = creates;
    assert(sample(AUTO, APP_INDICATOR_ERROR, 182000).result == APP_INDICATOR_RESULT_ERROR);
    assert(sample(APP_INDICATOR_DEFAULT, APP_INDICATOR_IDLE, 212000).result == APP_INDICATOR_RESULT_ERROR);
    assert(owned && !live && releases == 0);
    assert(writes == writes_at_stop && refreshes == refreshes_at_stop && creates == creates_at_stop);

    puts("PASS: repeated delete/recreate without a healthy write is bounded, retains the "
         "lease and reports stable ERROR instead of a false OFF");
    return 0;
}
