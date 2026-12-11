#!/usr/bin/env python3
"""Exercise the production context budget estimator using real cJSON."""
import ctypes.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
HERE = Path(__file__).resolve().parent
CORE = ROOT / 'components/claw_modules/claw_core'

# Public cJSON struct layout and signatures for the system-library fallback.
SYSTEM_CJSON = '''#pragma once
#include <stddef.h>
typedef struct cJSON {
    struct cJSON *next, *prev, *child;
    int type;
    char *valuestring;
    int valueint;
    double valuedouble;
    char *string;
} cJSON;
cJSON *cJSON_Parse(const char *);
char *cJSON_PrintUnformatted(const cJSON *);
void cJSON_Delete(cJSON *);
void cJSON_free(void *);
int cJSON_IsArray(const cJSON *);
int cJSON_IsObject(const cJSON *);
int cJSON_IsString(const cJSON *);
int cJSON_IsNumber(const cJSON *);
int cJSON_IsRaw(const cJSON *);
int cJSON_IsBool(const cJSON *);
int cJSON_IsNull(const cJSON *);
cJSON *cJSON_GetObjectItemCaseSensitive(const cJSON *, const char *);
int cJSON_GetArraySize(const cJSON *);
#define cJSON_ArrayForEach(element, array) for (element = (array) ? (array)->child : NULL; element != NULL; element = element->next)
'''


def main():
    cc = os.environ.get('CC', 'cc')
    flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-g',
             '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
             '-I', str(CORE / 'include')]
    env = dict(os.environ)
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    with tempfile.TemporaryDirectory(prefix='esp-claw-context-') as name:
        work = Path(name)
        binary = work / 'test'
        bundled = ROOT / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
        idf = os.environ.get('IDF_PATH')
        sdk = Path(idf) / 'components/json/cJSON' if idf else None
        if sdk and (sdk / 'cJSON.c').is_file():
            sdk = sdk
        elif (bundled / 'cJSON.c').is_file():
            sdk = bundled
        else:
            sdk = None
        if sdk:
            cjson_obj = work / 'cJSON.o'
            cjson_flags = [cc, *flags, '-I', str(sdk)]
            if sys.platform == 'darwin':
                cjson_flags.append('-Wno-deprecated-declarations')
            subprocess.run(cjson_flags + ['-c', str(sdk / 'cJSON.c'), '-o', str(cjson_obj)], check=True)
            extra = ['-I', str(sdk), str(cjson_obj)]
        else:
            library = ctypes.util.find_library('cjson')
            if not library:
                raise RuntimeError('Set IDF_PATH, install libcjson, or fetch managed cJSON')
            (work / 'cJSON.h').write_text(SYSTEM_CJSON, encoding='utf-8')
            extra = ['-I', str(work), library if os.path.isabs(library) else '-l:' + library]
        subprocess.run([cc, *flags, str(CORE / 'src/claw_context_budget.c'),
                        str(HERE / 'test_context_budget.c'), *extra, '-o', str(binary)], check=True)
        subprocess.run([str(binary)], env=env, check=True)


if __name__ == '__main__':
    main()
