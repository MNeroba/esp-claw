/* SPDX-License-Identifier: Apache-2.0 */
#include "claw_memory_history_window.h"
#include <assert.h>
#include <stdio.h>

enum { USER = 1, ASSISTANT_TOOL = 2, TOOL_RESULT = 3, FINAL = 4 };
#define E(type, bytes) { .record_type = (type), .length = (bytes) }
#define N(a) (sizeof(a) / sizeof((a)[0]))

int main(void)
{
    const claw_memory_session_index_entry_t records[] = {
        E(USER, 30), E(FINAL, 30),
        E(USER, 15), E(ASSISTANT_TOOL, 15), E(TOOL_RESULT, 15), E(FINAL, 15),
        E(USER, 10), E(USER, 10)
    };
    size_t start = SIZE_MAX;
    /* Preserve all history when it fits, irrespective of recent_messages. */
    assert(claw_history_window_select(records, N(records), 0, 1, 140, USER, FINAL, &start) && start == 0);
    /* Respect a verified summary boundary; do not use full file size. */
    assert(claw_history_window_select(records, N(records), 2, 1, 80, USER, FINAL, &start) && start == 2);
    /* Select whole turns and keep complete assistant/tool sequences. */
    assert(claw_history_window_select(records, N(records), 0, 4, 80, USER, FINAL, &start) && start == 2);
    /* Byte cap is enforced even when requested recent count is larger. */
    assert(claw_history_window_select(records, N(records), 0, 20, 79, USER, FINAL, &start) && start == 6);
    /* Contiguous user messages of the current turn cannot be split. */
    assert(claw_history_window_select(records, N(records), 0, 1, 20, USER, FINAL, &start) && start == 6);
    assert(!claw_history_window_select(records, N(records), 0, 1, 19, USER, FINAL, &start));
    /* Invalid legacy summary coverage must not be used. */
    assert(!claw_history_window_select(records, N(records), 4, 4, 80, USER, FINAL, &start));
    assert(!claw_history_window_select(records, N(records), 7, 4, 80, USER, FINAL, &start));
    assert(!claw_history_window_select(records, N(records), N(records), 4, 80, USER, FINAL, &start));
    /* No unsigned wrap when rejecting oversized records. */
    const claw_memory_session_index_entry_t huge[] = { E(USER, UINT32_MAX) };
    assert(!claw_history_window_select(huge, N(huge), 0, 1, 48 * 1024, USER, FINAL, &start));
    puts("history window: 10 assertions passed");
    return 0;
}
