#!/usr/bin/env python3
"""Host regression for SEC-05: WebSocket subscriptions bound to login lifetime.

Run from the repository root:

    python3 tools/tests/http_ws_auth_lease/run_tests.py

Compiles the production bounded-lease helper with ASan/UBSan. The test covers
the fail-closed decisions that the firmware uses when it queues, cancels and
sends `sessions.changed` notifications: bounded metadata, expiry deadline,
logout revocation, per-session scoping, stale queued events, FD reuse and
generation refresh after reconnect. No ESP-IDF build, network, NVS or
credential is involved.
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

    with tempfile.TemporaryDirectory(prefix='esp-claw-ws-lease-') as name:
        binary = Path(name) / 'test_http_server_ws_lease'
        command = [
            compiler,
            *flags,
            str(HTTP_SERVER / 'http_server_ws_lease.c'),
            str(HERE / 'test_http_server_ws_lease.c'),
            '-o', str(binary),
        ]
        subprocess.run(command, check=True)
        subprocess.run([str(binary)], env=env, check=True)


if __name__ == '__main__':
    main()
