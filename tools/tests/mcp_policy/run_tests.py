#!/usr/bin/env python3
"""Host regressions for the MCP allowlist, request parser and response seam.

Use the ESP-IDF cJSON sources when IDF_PATH is set, then the repository's
managed cJSON component, then an installed libcjson (with a minimal header).
No SDK or network transport is involved: synthetic callback payloads and
JSON-RPC envelopes exercise the production parser.
"""
import ctypes.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
HERE = Path(__file__).resolve().parent
CLIENT = ROOT / 'components/claw_capabilities/cap_mcp_client'

OPAQUE_CJSON = '''#pragma once
#include <stddef.h>
typedef struct cJSON cJSON;
cJSON *cJSON_Parse(const char *);
cJSON *cJSON_ParseWithOpts(const char *, const char **, int);
void cJSON_Delete(cJSON *);
int cJSON_IsObject(const cJSON *);
int cJSON_IsArray(const cJSON *);
int cJSON_IsString(const cJSON *);
int cJSON_IsBool(const cJSON *);
int cJSON_IsTrue(const cJSON *);
int cJSON_IsNull(const cJSON *);
int cJSON_IsNumber(const cJSON *);
int cJSON_GetArraySize(const cJSON *);
cJSON *cJSON_GetArrayItem(const cJSON *, int);
cJSON *cJSON_GetObjectItemCaseSensitive(const cJSON *, const char *);
char *cJSON_GetStringValue(const cJSON *);
cJSON *cJSON_CreateObject(void);
cJSON *cJSON_AddStringToObject(cJSON *, const char *, const char *);
cJSON *cJSON_DetachItemViaPointer(cJSON *, cJSON *);
#define cJSON_ArrayForEach(element, array) \\
    for (int cjson_iter__ = 0, cjson_count__ = cJSON_GetArraySize(array); \\
         cjson_iter__ < cjson_count__ && \\
         ((element) = cJSON_GetArrayItem((array), cjson_iter__)) != NULL; \\
         ++cjson_iter__)
'''

ESP_ERR_STUB = '''#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_INVALID_SIZE 0x104
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_NOT_SUPPORTED 0x106
#define ESP_ERR_TIMEOUT 0x107
#define ESP_ERR_INVALID_RESPONSE 0x108
#define ESP_ERR_NOT_ALLOWED 0x10d
const char *esp_err_to_name(int code);
'''


def cjson_args(work, cc, flags):
    """Return compiler arguments providing cJSON for the host binaries."""
    idf = os.environ.get('IDF_PATH')
    sdk = Path(idf) / 'components/json/cJSON' if idf else None
    source = sdk if sdk and (sdk / 'cJSON.c').is_file() else None
    if source is None:
        managed = (ROOT / 'application/edge_agent/managed_components/'
                   'espressif__cjson/cJSON')
        source = managed if (managed / 'cJSON.c').is_file() else None
    if source is not None:
        # Apple SDK headers deprecate sprintf(3); suppress that third-party
        # notice only while compiling the vendored cJSON translation unit.
        cjson_object = work / 'cJSON.o'
        cjson_flags = flags + (['-Wno-deprecated-declarations'] if sys.platform == 'darwin' else [])
        subprocess.run([cc, *cjson_flags, '-I', str(source), '-c', str(source / 'cJSON.c'),
                                      '-o', str(cjson_object)], check=True)
        return ['-I', str(source), str(cjson_object)]

    library = ctypes.util.find_library('cjson')
    if not library:
        raise RuntimeError('Set IDF_PATH, provide the managed cJSON source, '
                           'or install libcjson')
    known = [
        Path('/usr/include/cjson'),
        Path('/usr/local/include/cjson'),
        Path('/opt/homebrew/include/cjson'),
        Path('/opt/local/include/cjson'),
    ]
    for include in known:
        if (include / 'cJSON.h').is_file():
            link = library if os.path.isabs(library) else '-l:' + library
            return ['-I', str(include), link]
    (work / 'cJSON.h').write_text(OPAQUE_CJSON, encoding='utf-8')
    link = library if os.path.isabs(library) else '-l:' + library
    return ['-I', str(work), link]


def main():
    cc = os.environ.get('CC', 'cc')
    flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-g',
             '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
             '-I', str(CLIENT / 'include'),
             '-I', str(CLIENT / 'src/priv_include')]
    policy = str(CLIENT / 'src/cap_mcp_policy.c')
    response = str(CLIENT / 'src/cap_mcp_response.c')
    env = dict(os.environ)
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    env.setdefault('UBSAN_OPTIONS', 'halt_on_error=1')

    with tempfile.TemporaryDirectory(prefix='esp-claw-mcp-') as name:
        work = Path(name)
        stub = work / 'stub'
        stub.mkdir()
        (stub / 'esp_err.h').write_text(ESP_ERR_STUB, encoding='utf-8')
        stub_flags = ['-I', str(stub)]
        cjson = cjson_args(work, cc, flags)

        def build_run(binary, sources, extra=()):
            command = [cc, *flags, '-I', str(work), *stub_flags, *extra,
                       *sources, *cjson, '-lm', '-o', str(binary)]
            subprocess.run(command, check=True)
            subprocess.run([str(binary)], env=env, check=True)

        build_run(work / 'policy', [policy, str(HERE / 'test_mcp_policy.c')])

        source = (CLIENT / 'src/cap_mcp_client_core.c').read_text(encoding='utf-8')
        start = source.index('static char s_policy[')
        stop = source.index('/* --- response callback host-test seam', start)
        (work / 'mcp_input.inc').write_text(source[start:stop], encoding='utf-8')
        build_run(work / 'input', [policy, str(HERE / 'test_mcp_input.c')])

        build_run(work / 'response',
                  [response, str(HERE / 'test_mcp_response.c')])

        start = source.index('/* --- response callback host-test seam')
        stop = source.index('/* --- end response callback host-test seam', start)
        (work / 'mcp_callback.inc').write_text(source[start:stop], encoding='utf-8')
        build_run(work / 'callback',
                  [response, str(HERE / 'test_mcp_callback.c')])


if __name__ == '__main__':
    main()
