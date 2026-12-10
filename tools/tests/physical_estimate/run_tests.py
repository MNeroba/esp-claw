#!/usr/bin/env python3
import pathlib, re, subprocess, sys, tempfile, os
ROOT = pathlib.Path(__file__).resolve().parents[3]
SRC = ROOT / "components/claw_modules/claw_core/src/llm/claw_llm_runtime.c"
CJSON = ROOT / "application/edge_agent/managed_components/espressif__cjson/cJSON"
text = SRC.read_text()
def excerpt(start, end):
    a = text.index(start); b = text.index(end, a)
    return text[a:b]
helpers = excerpt("static size_t size_add_sat", "static size_t estimate_text_request")
test = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
typedef struct { const char *system_prompt; const char *tools_json; cJSON *messages; } claw_llm_chat_request_t;
''' + helpers + r'''
static void check(cJSON *root)
{
    size_t estimate = cjson_estimate(root, 0);
    char *serialized = cJSON_PrintUnformatted(root);
    assert(serialized);
    size_t actual = strlen(serialized);
    if (estimate != SIZE_MAX) {
        assert(estimate >= actual);
    }
    free(serialized);
    cJSON_Delete(root);
}

int main(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "short", "v");
    check(root);
    root = cJSON_CreateObject();
    cJSON_AddStringToObject(root,
        "a_very_long_property_name_that_is_not_charged_by_node_only_estimators", "v");
    check(root);
    root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "quotes", "\"\"\"\"\\n\\t\\r\\u0001");
    check(root);
    root = cJSON_CreateArray();
    for (int i = 0; i < 20; i++) {
        cJSON *child = cJSON_CreateObject();
        cJSON_AddStringToObject(child, "nested_key_name", "nested value");
        cJSON_AddItemToArray(root, child);
    }
    check(root);
    /* Depth beyond the supported bound must be rejected, not undercounted. */
    root = cJSON_CreateArray();
    cJSON *cursor = root;
    for (int i = 0; i < 70; i++) {
        cJSON *next = cJSON_CreateArray();
        cJSON_AddItemToArray(cursor, next);
        cursor = next;
    }
    assert(cjson_estimate(root, 0) == SIZE_MAX);
    cJSON_Delete(root);
    puts("PASS: physical JSON estimate covers names/escaping/depth and is conservative");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="claw-estimate-") as td:
    td = pathlib.Path(td); src = td / "test.c"; src.write_text(test)
    exe = td / "test"
    cjson_object = td / "cJSON.o"
    compiler = os.environ.get("CC", "cc")
    # Apple SDK headers deprecate sprintf(3); this notice belongs to the
    # vendored cJSON source, not to the project code compiled below.
    cjson_flags = [compiler, "-std=gnu11", "-g", "-fsanitize=address,undefined",
                   "-fno-omit-frame-pointer", "-I", str(CJSON)]
    cjson_flags += ["-Wno-deprecated-declarations"] if sys.platform == "darwin" else []
    subprocess.run(cjson_flags + ["-c", str(CJSON / "cJSON.c"), "-o", str(cjson_object)], check=True)
    subprocess.run([compiler, "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                    "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                    "-I", str(CJSON), str(src), str(cjson_object), "-lm", "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True, env={**os.environ, "ASAN_OPTIONS": "halt_on_error=1"})
