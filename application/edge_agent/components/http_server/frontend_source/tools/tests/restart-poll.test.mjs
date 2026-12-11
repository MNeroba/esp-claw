#!/usr/bin/env node
// Host regression for UI-02 (restart lifetime verification). Executes the
// production TypeScript through Node's type stripping with a mocked device
// status stream; no browser, firmware or board is involved. Run from
// frontend_source:
//
//   node --test tools/tests/restart-poll.test.mjs
//
// Covered: an old boot ID answering HTTP 200 never closes the overlay, a late
// restart succeeds only after a usable status with a new boot ID, the overall
// deadline and per-request bound stop the loop, an expired session is terminal,
// and malformed/partial status payloads cannot confirm a restart.
import assert from 'node:assert/strict';
import { registerHooks } from 'node:module';
import { test } from 'node:test';

// Source imports are extensionless because Vite resolves them. Teach Node the
// same resolution for this test process only.
registerHooks({
  resolve(specifier, context, nextResolve) {
    if (
      (specifier.startsWith('./') || specifier.startsWith('../')) &&
      !/\.[a-z0-9]+$/i.test(specifier)
    ) {
      return nextResolve(`${specifier}.ts`, context);
    }
    return nextResolve(specifier, context);
  },
});

const {
  classifyRestartStatus,
  isUsableStatus,
  pollRestartLifetime,
  RESTART_ATTEMPT_TIMEOUT_MS,
  RESTART_DEADLINE_MS,
  RESTART_POLL_INTERVAL_MS,
} = await import('../../src/utils/restartPoll.ts');
const { fetchStatus: productionFetchStatus, HttpError } = await import('../../src/api/client.ts');

const originalFetch = globalThis.fetch;

/** Install mocked HTTP responses for the production fetchStatus client. */
function installHttpStatusResponses(script) {
  const calls = [];
  globalThis.fetch = async (input, init = {}) => {
    calls.push({ url: String(input), signal: init.signal });
    if (script.length === 0) throw new Error(`Unexpected fetch: ${input}`);
    const next = script.shift();
    return new Response(JSON.stringify(next.body), {
      status: next.status ?? 200,
      headers: { 'content-type': 'application/json' },
    });
  };
  return calls;
}

const OLD_BOOT = '0123456789abcdef';
const NEW_BOOT = 'fedcba9876543210';

function usableStatus(bootId, overrides = {}) {
  return {
    schema_version: 2,
    boot_id: bootId,
    snapshot: {
      captured_uptime_ms: 1500,
      captured_unix_seconds: 1765000000,
      age_ms: 100,
      stale: false,
    },
    device: {
      board: 'esp32_s3_n16r8',
      firmware_version: 'test',
      uptime_seconds: 1,
    },
    ...overrides,
  };
}

/** Virtual wall clock: sleep() advances time without waiting. */
function virtualClock() {
  let now = 1_000_000;
  return {
    start: now,
    now: () => now,
    advance(ms) {
      now += ms;
    },
    async sleep(ms, signal) {
      if (signal?.aborted) throw new DOMException('Aborted', 'AbortError');
      now += ms;
      if (signal?.aborted) throw new DOMException('Aborted', 'AbortError');
    },
  };
}

/** Fetch implementation that returns the scripted step once per call. */
function scriptedFetch(steps) {
  const calls = [];
  const fetchStatus = async (signal) => {
    calls.push({ aborted: signal.aborted });
    if (steps.length === 0) throw new Error('unexpected /api/status request');
    const step = steps.shift();
    if (step instanceof Error) throw step;
    return step;
  };
  return { fetchStatus, calls };
}

function repeatingFetch(value) {
  const calls = [];
  const fetchStatus = async () => {
    calls.push(1);
    return value;
  };
  return { fetchStatus, calls };
}

function poll(clock, fetchStatus, overrides = {}) {
  return pollRestartLifetime({
    previousBootId: OLD_BOOT,
    deadlineAt: clock.start + RESTART_DEADLINE_MS,
    signal: new AbortController().signal,
    fetchStatus,
    now: clock.now,
    sleep: clock.sleep,
    ...overrides,
  });
}

test('poll bounds stay at the documented 30 s / 2 s / 5 s values', () => {
  assert.equal(RESTART_DEADLINE_MS, 30_000);
  assert.equal(RESTART_POLL_INTERVAL_MS, 2_000);
  assert.equal(RESTART_ATTEMPT_TIMEOUT_MS, 5_000);
});

test('classifyRestartStatus distinguishes old, new, missing and partial status', () => {
  assert.deepEqual(classifyRestartStatus(usableStatus(OLD_BOOT), OLD_BOOT), {
    kind: 'old-lifetime',
    bootId: OLD_BOOT,
  });
  assert.equal(classifyRestartStatus(usableStatus(NEW_BOOT), OLD_BOOT).kind, 'new-lifetime');
  assert.equal(
    classifyRestartStatus({ ...usableStatus(NEW_BOOT), boot_id: '' }, OLD_BOOT).kind,
    'missing-boot-id',
  );
  assert.equal(classifyRestartStatus({ boot_id: NEW_BOOT }, OLD_BOOT).kind, 'malformed-status');
  assert.equal(
    classifyRestartStatus({ boot_id: NEW_BOOT, schema_version: 2 }, OLD_BOOT).kind,
    'malformed-status',
  );
  assert.equal(classifyRestartStatus(null, OLD_BOOT).kind, 'malformed-status');
  assert.equal(classifyRestartStatus('not a status object', OLD_BOOT).kind, 'malformed-status');
});

test('usable status accepts current and legacy payloads but rejects fragments', () => {
  assert.equal(isUsableStatus(usableStatus(NEW_BOOT)), true);
  assert.equal(
    isUsableStatus({
      boot_id: NEW_BOOT,
      updated_uptime_ms: 1234,
      wifi_connected: true,
    }),
    true,
  );
  assert.equal(isUsableStatus({ boot_id: NEW_BOOT }), false);
  assert.equal(isUsableStatus({ boot_id: NEW_BOOT, schema_version: 2 }), false);
  assert.equal(isUsableStatus({ boot_id: NEW_BOOT, device: {} }), false);
  assert.equal(isUsableStatus({ boot_id: NEW_BOOT, snapshot: {} }), false);
  assert.equal(isUsableStatus({ boot_id: NEW_BOOT, device: { board: null } }), false);
});

test('an old boot ID answering HTTP 200 repeatedly is never success', async () => {
  const clock = virtualClock();
  const { fetchStatus, calls } = repeatingFetch(usableStatus(OLD_BOOT));
  const outcome = await poll(clock, fetchStatus);

  assert.equal(outcome.kind, 'timeout');
  assert.equal(outcome.lastFailure.kind, 'old-lifetime');
  assert.equal(outcome.lastFailure.bootId, OLD_BOOT);
  assert.ok(outcome.attempts > 1);
  assert.equal(calls.length, outcome.attempts);
  assert.ok(clock.now() <= clock.start + RESTART_DEADLINE_MS);
});

test('a late restart succeeds only after the new boot ID appears', async () => {
  const clock = virtualClock();
  const { fetchStatus, calls } = scriptedFetch([
    usableStatus(OLD_BOOT),
    usableStatus(OLD_BOOT),
    usableStatus(NEW_BOOT),
  ]);
  const outcome = await poll(clock, fetchStatus);

  assert.equal(outcome.kind, 'confirmed');
  assert.equal(outcome.bootId, NEW_BOOT);
  assert.equal(outcome.attempts, 3);
  assert.equal(calls.length, 3);
  // The first two old-lifetime responses caused exactly two inter-poll waits.
  assert.equal(clock.now(), clock.start + 2 * RESTART_POLL_INTERVAL_MS);
});

test('HTTP 200 with the old boot ID is not success; a later 200 with a new ID is', async () => {
  const clock = virtualClock();
  const calls = installHttpStatusResponses([
    { body: usableStatus(OLD_BOOT) },
    { body: usableStatus(OLD_BOOT) },
    { body: usableStatus(NEW_BOOT) },
  ]);
  try {
    const outcome = await poll(clock, productionFetchStatus);
    assert.equal(outcome.kind, 'confirmed');
    assert.equal(outcome.bootId, NEW_BOOT);
    assert.equal(calls.length, 3);
    assert.ok(calls.every((call) => call.url === '/api/status'));
  } finally {
    globalThis.fetch = originalFetch;
  }
});

test('a real HTTP 401 ends verification as an expired session', async () => {
  const clock = virtualClock();
  const calls = installHttpStatusResponses([
    { body: usableStatus(OLD_BOOT) },
    { body: { error: 'Authentication required' }, status: 401 },
  ]);
  try {
    const outcome = await poll(clock, productionFetchStatus);
    assert.equal(outcome.kind, 'auth-required');
    assert.equal(outcome.attempts, 2);
    assert.equal(outcome.error.status, 401);
    assert.equal(outcome.error.message, 'Authentication required');
    assert.equal(calls.length, 2);
  } finally {
    globalThis.fetch = originalFetch;
  }
});

test('polling stops at the overall deadline without confirming', async () => {
  const clock = virtualClock();
  const { fetchStatus, calls } = repeatingFetch(usableStatus(OLD_BOOT));
  const deadlineAt = clock.start + 5_000;
  const outcome = await poll(clock, fetchStatus, { deadlineAt });

  assert.equal(outcome.kind, 'timeout');
  assert.equal(outcome.lastFailure.kind, 'old-lifetime');
  assert.equal(outcome.attempts, 3); // t=0, t=2 s, t=4 s; the wake-up at 5 s is too late
  assert.equal(calls.length, 3);
  assert.equal(clock.now(), deadlineAt);
});

test('a hung status request is bounded by the attempt timeout and deadline', async () => {
  const clock = virtualClock();
  let sawAbort = false;
  const outcome = await poll(
    clock,
    (signal) =>
      new Promise((_resolve, reject) => {
        signal.addEventListener(
          'abort',
          () => {
            sawAbort = true;
            reject(new DOMException('Aborted', 'AbortError'));
          },
          { once: true },
        );
      }),
    { deadlineAt: clock.start + 80, attemptTimeoutMs: 20 },
  );

  assert.equal(sawAbort, true);
  assert.equal(outcome.kind, 'timeout');
  assert.equal(outcome.attempts, 1);
  assert.equal(outcome.lastFailure.kind, 'request-timeout');
});

test('an expired session is terminal and cannot confirm a restart', async () => {
  const clock = virtualClock();
  const { fetchStatus, calls } = scriptedFetch([
    usableStatus(OLD_BOOT),
    usableStatus(OLD_BOOT),
    new HttpError('Authentication required', 401),
  ]);
  const outcome = await poll(clock, fetchStatus);

  assert.equal(outcome.kind, 'auth-required');
  assert.equal(outcome.attempts, 3);
  assert.equal(calls.length, 3);
  assert.equal(outcome.error.status, 401);
  assert.equal(outcome.error.message, 'Authentication required');
});

test('a forbidden response is not treated as an expired session', async () => {
  const clock = virtualClock();
  const { fetchStatus } = scriptedFetch([
    new HttpError('Request origin is not allowed', 403),
    usableStatus(NEW_BOOT),
  ]);
  const outcome = await poll(clock, fetchStatus);

  assert.equal(outcome.kind, 'confirmed');
  assert.equal(outcome.bootId, NEW_BOOT);
  assert.equal(outcome.attempts, 2);
});

test('a connection reset between the old and new boot is retried', async () => {
  const clock = virtualClock();
  const { fetchStatus } = scriptedFetch([
    usableStatus(OLD_BOOT),
    new TypeError('fetch failed'),
    usableStatus(NEW_BOOT),
  ]);
  const outcome = await poll(clock, fetchStatus);

  assert.equal(outcome.kind, 'confirmed');
  assert.equal(outcome.bootId, NEW_BOOT);
  assert.equal(outcome.attempts, 3);
});

test('partial status with a new boot ID never confirms', async () => {
  const clock = virtualClock();
  const partial = { boot_id: NEW_BOOT };
  const { fetchStatus, calls } = repeatingFetch(partial);
  const deadlineAt = clock.start + 3_000;
  const outcome = await poll(clock, fetchStatus, { deadlineAt });

  assert.equal(outcome.kind, 'timeout');
  assert.equal(outcome.lastFailure.kind, 'malformed-status');
  assert.equal(outcome.attempts, 2);
  assert.equal(calls.length, 2);
});

test('missing boot ID is reported as such and never confirms', async () => {
  const clock = virtualClock();
  const { fetchStatus } = repeatingFetch({ ...usableStatus(NEW_BOOT), boot_id: null });
  const deadlineAt = clock.start + 3_000;
  const outcome = await poll(clock, fetchStatus, { deadlineAt });

  assert.equal(outcome.kind, 'timeout');
  assert.equal(outcome.lastFailure.kind, 'missing-boot-id');
});

test('a partial status followed by a complete new-lifetime status recovers', async () => {
  const clock = virtualClock();
  const { fetchStatus } = scriptedFetch([
    { boot_id: NEW_BOOT },
    usableStatus(OLD_BOOT),
    usableStatus(NEW_BOOT),
  ]);
  const outcome = await poll(clock, fetchStatus);

  assert.equal(outcome.kind, 'confirmed');
  assert.equal(outcome.bootId, NEW_BOOT);
  assert.equal(outcome.attempts, 3);
});

test('closing the overlay aborts the loop without another request', async () => {
  const clock = virtualClock();
  const controller = new AbortController();
  let calls = 0;
  const outcome = await poll(
    clock,
    async () => {
      calls += 1;
      return usableStatus(OLD_BOOT);
    },
    {
      signal: controller.signal,
      sleep: async (ms, signal) => {
        clock.advance(ms);
        controller.abort();
        if (signal.aborted) throw new DOMException('Aborted', 'AbortError');
      },
    },
  );

  assert.equal(outcome.kind, 'cancelled');
  assert.equal(calls, 1);
});

test('the production clock and sleep path still stops at a short deadline', async () => {
  const { fetchStatus } = repeatingFetch(usableStatus(OLD_BOOT));
  const startedAt = Date.now();
  const outcome = await pollRestartLifetime({
    previousBootId: OLD_BOOT,
    deadlineAt: startedAt + 40,
    signal: new AbortController().signal,
    fetchStatus,
  });

  assert.equal(outcome.kind, 'timeout');
  assert.equal(outcome.lastFailure.kind, 'old-lifetime');
  assert.ok(Date.now() - startedAt < 1_000);
});

test('aborting an in-flight probe cancels without a verdict', async () => {
  const clock = virtualClock();
  const controller = new AbortController();
  let calls = 0;
  const outcome = await poll(
    clock,
    (signal) =>
      new Promise((_resolve, reject) => {
        calls += 1;
        signal.addEventListener('abort', () => reject(new DOMException('Aborted', 'AbortError')), {
          once: true,
        });
        queueMicrotask(() => controller.abort());
      }),
    { signal: controller.signal },
  );

  assert.equal(outcome.kind, 'cancelled');
  assert.equal(calls, 1);
});

test('a missing pre-restart boot ID refuses to verify', async () => {
  const clock = virtualClock();
  let calls = 0;
  const outcome = await poll(
    clock,
    async () => {
      calls += 1;
      return usableStatus(NEW_BOOT);
    },
    { previousBootId: '   ' },
  );

  assert.equal(outcome.kind, 'unverifiable-previous');
  assert.equal(calls, 0);
});
