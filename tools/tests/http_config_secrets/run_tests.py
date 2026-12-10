#!/usr/bin/env python3
"""Host regression for fail-closed secret presentation (SEC-04).

Run from the repository root:

    python3 tools/tests/http_config_secrets/run_tests.py

The test compiles the production pure-C masking helper with ASan/UBSan. It
exercises every presentation path (empty, short, normal, boundary-length and
oversized values, truncated output buffers), the centralized secret field list
and the placeholder/keep/clear decision used by config POST. No ESP-IDF build,
network, NVS or real credential is involved.
"""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]
HERE = Path(__file__).resolve().parent
HTTP_SERVER = ROOT / 'application/edge_agent/components/http_server'


def main():
    compiler = os.environ.get('CC', 'cc')
    flags = [
        '-std=gnu11',
        '-Wall',
        '-Wextra',
        '-Werror',
        '-g',
        '-fsanitize=address,undefined',
        '-fno-omit-frame-pointer',
        '-I', str(HTTP_SERVER),
    ]
    env = dict(os.environ)
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    env.setdefault('UBSAN_OPTIONS', 'halt_on_error=1')

    with tempfile.TemporaryDirectory(prefix='esp-claw-secrets-') as name:
        binary = Path(name) / 'test_http_server_secrets'
        command = [
            compiler,
            *flags,
            str(HTTP_SERVER / 'http_server_secrets.c'),
            str(HERE / 'test_http_server_secrets.c'),
            '-o', str(binary),
        ]
        subprocess.run(command, check=True)
        subprocess.run([str(binary)], env=env, check=True)


if __name__ == '__main__':
    main()
