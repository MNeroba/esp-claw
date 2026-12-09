/* SPDX-License-Identifier: Apache-2.0 */
#include "claw_context_budget.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
    uint32_t target = 123, in, out;
    const char *bad[] = {NULL,"", "00", "04096", "4095", "131073", "4294967296", "+4096", "4096 ", "-1", "4e3"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        assert(!claw_context_budget_parse(bad[i], &target));
        assert(target == 123);
    }
    assert(claw_context_budget_parse("0", &target) && target == 0);
    assert(claw_context_budget_parse("4096", &target) && target == 4096);
    assert(claw_context_budget_parse("131072", &target) && target == 131072);
    cJSON *messages = cJSON_Parse("[{\"role\":\"user\",\"content\":\"hello\"},{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"a\",\"function\":{\"name\":\"read_file\",\"arguments\":\"{}\"}}]},{\"role\":\"tool\",\"tool_call_id\":\"a\",\"content\":\"result\"}]");
    assert(messages);
    char *before = cJSON_PrintUnformatted(messages);
    assert(before);
    assert(claw_context_budget_fit(0, 0, 77, NULL, NULL, NULL, NULL, &in, &out) && out == 77);
    assert(claw_context_budget_fit(16384, 8192, 0, "system", messages, "[]", NULL, &in, &out));
    assert(in > 32 && out == 8192);
    uint32_t baseline = in;
    assert(claw_context_budget_fit(4096, 8192, 0, "system", messages, "[]", NULL, &in, &out));
    assert(in == baseline && in + out == 4096);
    assert(claw_context_budget_fit(4096, 8192, 123, "system", messages, "[]", NULL, &in, &out) && out == 123);
    assert(claw_context_budget_fit(4096, 100, 1000, "system", messages, "[]", NULL, &in, &out) && out == 100);
    assert(claw_context_budget_fit(4096, 8192, 0, "\320\220\320\221\320\222\320\223\320\224\320\225", messages, "[]", NULL, &in, &out) && in > baseline);
    cJSON *image = cJSON_Parse("{\"paths\":[\"/x.png\"]}");
    assert(image);
    assert(claw_context_budget_fit(16384, 8192, 0, "system", messages, "[]", image, &in, &out));
    assert(in == baseline + CLAW_CONTEXT_IMAGE_RESERVE);
    cJSON_Delete(image);
    image = cJSON_Parse("{\"paths\":[\"a\",\"b\",\"c\",\"d\"]}");
    assert(!claw_context_budget_fit(8192, 8192, 0, "system", messages, "[]", image, &in, &out) && out == 0);
    cJSON_Delete(image);
    image = cJSON_Parse("{\"paths\":[1]}");
    assert(!claw_context_budget_fit(16384, 8192, 0, "system", messages, NULL, image, &in, &out));
    cJSON_Delete(image);
    char *huge = malloc(20000);
    assert(huge);
    memset(huge, 'a', 19999); huge[19999] = 0;
    assert(!claw_context_budget_fit(4096, 8192, 0, huge, messages, NULL, NULL, &in, &out) && out == 0);
    assert(!claw_context_budget_fit(4096, 8192, 0, "system", messages, huge, NULL, &in, &out));
    free(huge);
    char deep[100]; memset(deep, '[', 49); deep[49] = '0'; memset(deep + 50, ']', 49); deep[99] = 0;
    cJSON *nested = cJSON_Parse(deep);
    assert(nested);
    assert(!claw_context_budget_fit(131072, 8192, 0, "system", nested, NULL, NULL, &in, &out));
    cJSON_Delete(nested);
    char *after = cJSON_PrintUnformatted(messages);
    assert(after && strcmp(before, after) == 0);
    cJSON_free(before); cJSON_free(after); cJSON_Delete(messages);
    puts("PASS: context target validation, output reserve, text/tool/image estimation, oversized/deep rejection and unchanged messages");
    return 0;
}
