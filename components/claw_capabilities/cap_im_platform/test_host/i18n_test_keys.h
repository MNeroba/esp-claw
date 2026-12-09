/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include "../src/cap_im_tg_i18n_ids.h"

/* Stable markers for tests of transport/session behavior. Real translations
 * and formatting are covered separately by run_i18n_tests.py and history tests. */
static inline const char *host_i18n_key(cap_im_tg_i18n_id_t id)
{
    static const char *const names[] = {
#define X(id, en, ru) [CAP_IM_TG_STR_##id] = #id,
#include "../src/cap_im_tg_i18n_strings.inc"
#undef X
    };
    return (unsigned)id < CAP_IM_TG_STR_COUNT ? names[id] : "";
}
