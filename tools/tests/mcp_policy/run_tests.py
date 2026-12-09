#!/usr/bin/env python3
"""Host regressions for the MCP allowlist and the production request parser.

Use the SDK cJSON sources if IDF_PATH is set, otherwise use installed libcjson.
"""
import ctypes.util
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]
HERE = Path(__file__).resolve().parent
CLIENT = ROOT / 'components/claw_capabilities/cap_mcp_client'

OPAQUE_CJSON = '''#pragma once
#include <stddef.h>
typedef struct cJSON cJSON;
cJSON *cJSON_ParseWithOpts(const char *, const char **, int);
void cJSON_Delete(cJSON *);
int cJSON_IsObject(const cJSON *);
cJSON *cJSON_GetObjectItemCaseSensitive(const cJSON *, const char *);
char *cJSON_GetStringValue(const cJSON *);
cJSON *cJSON_CreateObject(void);
cJSON *cJSON_DetachItemViaPointer(cJSON *, cJSON *);
'''


def main():
    cc = os.environ.get('CC', 'cc')
    flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-g',
             '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
             '-I', str(CLIENT / 'include')]
    policy = str(CLIENT / 'src/cap_mcp_policy.c')
    env = dict(os.environ)
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    with tempfile.TemporaryDirectory(prefix='esp-claw-mcp-') as name:
        work = Path(name)
        binary = work / 'test'
        subprocess.run([cc, *flags, policy, str(HERE / 'test_mcp_policy.c'),
                        '-o', str(binary)], check=True)
        subprocess.run([str(binary)], env=env, check=True)

        source = (CLIENT / 'src/cap_mcp_client_core.c').read_text(encoding='utf-8')
        start = source.index('static char s_policy[')
        stop = source.index('static esp_err_t cap_mcp_mgr_response_cb(', start)
        (work / 'mcp_input.inc').write_text(source[start:stop], encoding='utf-8')
        extra = []
        idf = os.environ.get('IDF_PATH')
        sdk = Path(idf) / 'components/json/cJSON' if idf else None
        if sdk and (sdk / 'cJSON.c').is_file():
            extra = ['-I', str(sdk), str(sdk / 'cJSON.c')]
        else:
            library = ctypes.util.find_library('cjson')
            if not library:
                raise RuntimeError('Set IDF_PATH or install libcjson')
            (work / 'cJSON.h').write_text(OPAQUE_CJSON, encoding='utf-8')
            extra = ['-l:' + library] if not os.path.isabs(library) else [library]
        subprocess.run([cc, *flags, '-I', str(work), policy,
                        str(HERE / 'test_mcp_input.c'), *extra, '-o', str(binary)], check=True)
        subprocess.run([str(binary)], env=env, check=True)


if __name__ == '__main__':
    main()
