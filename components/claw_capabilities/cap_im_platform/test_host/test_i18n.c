/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "cap_im_tg_internal.h"

/* Frozen pre-migration table from c9aa25adce39aeba15e938cb5309487ff00a819b.
 * Expected bytes must not come from the production table under test. */
static const struct {
    const char *key;
    const char *en;
    const char *ru;
} baseline[] = {
#define X(key, en, ru) { key, en, ru },
#include "fixtures/i18n_c9aa25a.inc"
#undef X
};

static const char *const id_names[] = {
#define X(id, en, ru) [CAP_IM_TG_STR_##id] = #id,
#include "cap_im_tg_i18n_strings.inc"
#undef X
};

_Static_assert(sizeof(baseline) / sizeof(baseline[0]) == 497, "Frozen baseline changed");
_Static_assert(CAP_IM_TG_STR_COUNT == 501, "Unexpected localization count");

static void test_added_translations(void)
{
    /* New AUTO-06 strings are appended after the frozen baseline so every
     * historical ID and translation keeps its exact index and bytes. */
    struct added {
        cap_im_tg_i18n_id_t id;
        const char *en;
        const char *ru;
    } const entries[] = {
        {
            CAP_IM_TG_STR_AUTO_DRAFT_LOAD_FAILED,
            "Could not load the automation draft: %s",
            "Не удалось загрузить черновик автоматизации: %s",
        },
        {
            CAP_IM_TG_STR_AUTO_DRAFT_REVIEW,
            "Review full instruction",
            "Просмотреть инструкцию полностью",
        },
        {
            CAP_IM_TG_STR_AUTO_CANCEL_FAILED,
            "Could not discard the draft: %s. It may still exist; try again or remove it in the Web UI.",
            "Не удалось отклонить черновик: %s. Он может остаться; повторите попытку или удалите его в Web UI.",
        },
        {
            CAP_IM_TG_STR_AUTO_CONFIRM_MISMATCH,
            "This draft no longer matches this chat or the preview, or it is already in use. Check the Web UI before retrying.",
            "Черновик больше не соответствует этому чату или предпросмотру либо уже используется. Проверьте Web UI перед повторной попыткой.",
        },
    };

    for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); i++) {
        assert(strcmp(cap_im_tg_tr(CAP_IM_TG_LANG_EN, entries[i].id),
                      entries[i].en) == 0);
        assert(strcmp(cap_im_tg_tr(CAP_IM_TG_LANG_RU, entries[i].id),
                      entries[i].ru) == 0);
    }
}

static void test_all_translations(void)
{
    for (unsigned i = 0; i < sizeof(baseline) / sizeof(baseline[0]); i++) {
        /* Verify that the enum keeps the same key-to-text mapping, not merely
         * that some translation in the table has the expected bytes. */
        size_t length = strlen(baseline[i].key);
        assert(strlen(id_names[i]) == length);
        for (size_t j = 0; j < length; j++) {
            assert(tolower((unsigned char)id_names[i][j]) == baseline[i].key[j]);
        }

        cap_im_tg_i18n_id_t id = (cap_im_tg_i18n_id_t)i;
        const char *en = cap_im_tg_tr(CAP_IM_TG_LANG_EN, id);
        const char *ru = cap_im_tg_tr(CAP_IM_TG_LANG_RU, id);
        /* Byte equality also preserves every printf conversion, width,
         * precision, escaped percent, newline and UTF-8 sequence. */
        assert(strcmp(en, baseline[i].en) == 0);
        assert(strcmp(ru, baseline[i].ru) == 0);
        assert(cap_im_tg_tr(CAP_IM_TG_LANG_EN, id) == en);
        assert(cap_im_tg_tr(CAP_IM_TG_LANG_RU, id) == ru);
        assert(cap_im_tg_tr((cap_im_tg_lang_t)-1, id) == en);
        assert(cap_im_tg_tr((cap_im_tg_lang_t)2, id) == en);
        assert(cap_im_tg_tr((cap_im_tg_lang_t)INT_MAX, id) == en);
    }
}

static void test_invalid_ids_and_buffers(void)
{
    const cap_im_tg_i18n_id_t invalid[] = {
        (cap_im_tg_i18n_id_t)-1,
        (cap_im_tg_i18n_id_t)INT_MIN,
        CAP_IM_TG_STR_COUNT,
        (cap_im_tg_i18n_id_t)(CAP_IM_TG_STR_COUNT + 1),
        (cap_im_tg_i18n_id_t)INT_MAX,
    };
    char buffer[16];
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        assert(strcmp(cap_im_tg_tr(CAP_IM_TG_LANG_EN, invalid[i]), "") == 0);
        assert(strcmp(cap_im_tg_tr(CAP_IM_TG_LANG_RU, invalid[i]), "") == 0);
        memset(buffer, '!', sizeof(buffer));
        assert(cap_im_tg_fmt(buffer, sizeof(buffer), CAP_IM_TG_LANG_EN,
                             invalid[i]) == ESP_ERR_INVALID_ARG);
        assert(buffer[0] == '\0' && buffer[1] == '!');
    }
    assert(cap_im_tg_fmt(NULL, sizeof(buffer), CAP_IM_TG_LANG_EN,
                         CAP_IM_TG_STR_BTN_BACK) == ESP_ERR_INVALID_ARG);
    assert(cap_im_tg_fmt(NULL, 0, CAP_IM_TG_LANG_EN,
                         CAP_IM_TG_STR_COUNT) == ESP_ERR_INVALID_ARG);
    memset(buffer, '!', sizeof(buffer));
    assert(cap_im_tg_fmt(buffer, 0, CAP_IM_TG_LANG_EN,
                         CAP_IM_TG_STR_BTN_BACK) == ESP_ERR_INVALID_ARG);
    assert(buffer[0] == '!');
    assert(cap_im_tg_fmt(buffer, 1, CAP_IM_TG_LANG_RU,
                         CAP_IM_TG_STR_BTN_BACK) == ESP_ERR_INVALID_SIZE);
    assert(buffer[0] == '\0' && buffer[1] == '!');
}

static const char *baseline_format(cap_im_tg_lang_t lang, cap_im_tg_i18n_id_t id)
{
    return lang == CAP_IM_TG_LANG_RU ? baseline[id].ru : baseline[id].en;
}

static void test_formatting(void)
{
    char actual[256], expected[256];
    const cap_im_tg_lang_t languages[] = {
        CAP_IM_TG_LANG_EN, CAP_IM_TG_LANG_RU, (cap_im_tg_lang_t)-1,
    };
    for (size_t i = 0; i < sizeof(languages) / sizeof(languages[0]); i++) {
        cap_im_tg_lang_t lang = languages[i];
        assert(cap_im_tg_fmt(actual, sizeof(actual), lang, CAP_IM_TG_STR_ERR_ARGS,
                             "/status • Рига") == ESP_OK);
        snprintf(expected, sizeof(expected), baseline_format(lang, CAP_IM_TG_STR_ERR_ARGS),
                 "/status • Рига");
        assert(strcmp(actual, expected) == 0);

        size_t length = strlen(expected);
        memset(actual, '!', sizeof(actual));
        assert(cap_im_tg_fmt(actual, length + 1, lang, CAP_IM_TG_STR_ERR_ARGS,
                             "/status • Рига") == ESP_OK);
        assert(strcmp(actual, expected) == 0 && actual[length + 1] == '!');
        memset(actual, '!', sizeof(actual));
        assert(cap_im_tg_fmt(actual, length, lang, CAP_IM_TG_STR_ERR_ARGS,
                             "/status • Рига") == ESP_ERR_INVALID_SIZE);
        assert(memcmp(actual, expected, length - 1) == 0);
        assert(actual[length - 1] == '\0' && actual[length] == '!');

        assert(cap_im_tg_fmt(actual, sizeof(actual), lang, CAP_IM_TG_STR_ERR_TOO_LONG,
                             INT_MIN) == ESP_OK);
        snprintf(expected, sizeof(expected), baseline_format(lang, CAP_IM_TG_STR_ERR_TOO_LONG),
                 INT_MIN);
        assert(strcmp(actual, expected) == 0);

        assert(cap_im_tg_fmt(actual, sizeof(actual), lang, CAP_IM_TG_STR_STATUS_AGENT_QUEUED,
                             UINT_MAX) == ESP_OK);
        snprintf(expected, sizeof(expected), baseline_format(lang, CAP_IM_TG_STR_STATUS_AGENT_QUEUED),
                 UINT_MAX);
        assert(strcmp(actual, expected) == 0);

        assert(cap_im_tg_fmt(actual, sizeof(actual), lang, CAP_IM_TG_STR_DIAG_MEM_LINE,
                             "1 MiB", "8 MiB", 12U) == ESP_OK);
        snprintf(expected, sizeof(expected), baseline_format(lang, CAP_IM_TG_STR_DIAG_MEM_LINE),
                 "1 MiB", "8 MiB", 12U);
        assert(strcmp(actual, expected) == 0);
    }
}

int main(void)
{
    test_all_translations();
    test_added_translations();
    test_invalid_ids_and_buffers();
    test_formatting();
    puts("PASS Telegram i18n: 497 frozen EN/RU strings plus 4 AUTO-06 additions, "
         "enum mapping, invalid IDs, language fallback and bounded formatting");
    return 0;
}
