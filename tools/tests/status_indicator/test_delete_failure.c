/* SPDX-License-Identifier: Apache-2.0 */
/* RGB-01: a persistent driver-delete failure must retain ownership, stop all
 * writes to a possibly partially deleted handle, and reach a stable ERROR
 * after a bounded number of deletion attempts. */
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
    fail_delete = true;
    assert(sample(APP_INDICATOR_DEFAULT, APP_INDICATOR_IDLE, 2000).result == APP_INDICATOR_RESULT_ERROR);
    assert(sample(APP_INDICATOR_DEFAULT, APP_INDICATOR_IDLE, 32000).result == APP_INDICATOR_RESULT_ERROR);
    assert(sample(APP_INDICATOR_DEFAULT, APP_INDICATOR_IDLE, 62000).result == APP_INDICATOR_RESULT_ERROR);
    assert(owned && live && deletes == 1);
    assert(sample(APP_INDICATOR_DEFAULT, APP_INDICATOR_IDLE, 92000).result == APP_INDICATOR_RESULT_ERROR);
    assert(owned && live && deletes == 2);
    assert(sample(APP_INDICATOR_DEFAULT, APP_INDICATOR_IDLE, 122000).result == APP_INDICATOR_RESULT_ERROR);
    assert(owned && live && deletes == 3);

    /* The delete retry budget is exhausted. Clear the injected faults: the
     * controller must not touch the uncertain driver again or release it. */
    fail_refresh = false;
    fail_delete = false;
    const unsigned writes_at_stop = writes;
    const unsigned refreshes_at_stop = refreshes;
    const unsigned creates_at_stop = creates;
    assert(sample(APP_INDICATOR_DEFAULT, APP_INDICATOR_IDLE, 152000).result == APP_INDICATOR_RESULT_ERROR);
    assert(sample(AUTO, APP_INDICATOR_ERROR, 182000).result == APP_INDICATOR_RESULT_ERROR);
    assert(sample(APP_INDICATOR_DEFAULT, APP_INDICATOR_IDLE, 212000).result == APP_INDICATOR_RESULT_ERROR);
    assert(owned && live && releases == 0 && deletes == 3);
    assert(writes == writes_at_stop && refreshes == refreshes_at_stop && creates == creates_at_stop);

    puts("PASS: persistent driver-delete failure retains GPIO/driver, stops writes and "
         "reports a stable unavailable state after bounded retries");
    return 0;
}
