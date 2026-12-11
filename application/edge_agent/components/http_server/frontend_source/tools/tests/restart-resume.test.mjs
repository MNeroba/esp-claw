#!/usr/bin/env node
// Host regression for UI-02 post-login resumption. Executes the production
// restart-intent state and resume helper through Node's type stripping; no
// browser, firmware or board is involved. Run from frontend_source:
//
//   node --test tools/tests/restart-resume.test.mjs
//
// Covered: auth expiry -> login -> new boot (one resumed poll, intended tab
// kept), auth expiry -> login -> timeout at the original deadline, a stale
// intent that expires during login (no status read), and no resumption after a
// normal successful restart.
import assert from 'node:assert/strict';
import { registerHooks } from 'node:module';
import { afterEach, beforeEach, test } from 'node:test';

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

const originalFetch = globalThis.fetch;

const { pollRestartLifetime, RESTART_DEADLINE_MS } = await import('../../src/utils/restartPoll.ts');
const { fetchStatus: productionFetchStatus, HttpError } = await import('../../src/api/client.ts');
const { clearRestartIntent, rememberRestartIntent, restartIntentState } =
  await import('../../src/state/restartIntent.ts');
const { resumePendingRestart } = await import('../../src/utils/restartResume.ts');

beforeEach(() => {
  clearRestartIntent();
});

afterEach(() => {
  globalThis.fetch = originalFetch;
  clearRestartIntent();
});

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

/** Install mocked /api/status responses for the production fetchStatus client. */
function installStatusResponses(script) {
  const calls = [];
  globalThis.fetch = async (input, init = {}) => {
    calls.push({ url: String(input), method: init.method ?? 'GET' });
    // Any restart POST would be a replay; make it fail loudly.
    if (String(input) !== '/api/status') throw new Error(`Unexpected fetch: ${input}`);
    if (script.length === 0) throw new Error('Unexpected /api/status request');
    const next = script.shift();
    return new Response(JSON.stringify(next.body), {
      status: next.status ?? 200,
      headers: { 'content-type': 'application/json' },
    });
  };
  return calls;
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

function resume(clock, fetchStatus, overrides = {}) {
  return resumePendingRestart({
    signal: new AbortController().signal,
    fetchStatus,
    now: clock.now,
    sleep: clock.sleep,
    ...overrides,
  });
}

test('auth expiry -> login -> new boot confirms once and keeps the intended tab', async () => {
  const clock = virtualClock();
  const deadlineAt = clock.start + RESTART_DEADLINE_MS;
  // App.stopForExpiredSession() stores this when the restart poll sees 401.
  assert.equal(
    rememberRestartIntent(
      { previousBootId: OLD_BOOT, deadlineAt, targetTab: 'system' },
      clock.start,
    ),
    true,
  );
  assert.equal(restartIntentState(clock.start).status, 'live');

  // The user needs 8 s to sign in; the original deadline must not move.
  clock.advance(8_000);
  const calls = installStatusResponses([
    { body: usableStatus(OLD_BOOT) },
    { body: usableStatus(NEW_BOOT) },
  ]);

  const result = await resume(clock, productionFetchStatus);

  assert.equal(result.kind, 'confirmed');
  assert.equal(result.bootId, NEW_BOOT);
  assert.equal(result.status.boot_id, NEW_BOOT);
  assert.equal(result.attempts, 2);
  assert.equal(result.targetTab, 'system');
  assert.equal(calls.length, 2);
  assert.ok(calls.every((call) => call.url === '/api/status' && call.method === 'GET'));
  assert.equal(restartIntentState(clock.now()).status, 'none');

  // A later login/visibility refresh cannot replay the confirmation or the
  // restart request (the mock would throw on any non-status URL).
  const later = await resume(clock, productionFetchStatus);
  assert.equal(later.kind, 'none');
  assert.equal(calls.length, 2);
});

test('auth expiry -> login -> timeout stops at the original deadline', async () => {
  const clock = virtualClock();
  const deadlineAt = clock.start + RESTART_DEADLINE_MS;
  assert.equal(
    rememberRestartIntent({ previousBootId: OLD_BOOT, deadlineAt, targetTab: null }, clock.start),
    true,
  );

  // Sign-in completes after six seconds; twenty-four seconds of the original
  // window remain for the resumed poll.
  clock.advance(6_000);
  const { fetchStatus, calls } = repeatingFetch(usableStatus(OLD_BOOT));

  const result = await resume(clock, fetchStatus);

  assert.equal(result.kind, 'timeout');
  assert.equal(result.lastFailure.kind, 'old-lifetime');
  assert.ok(result.attempts > 1);
  assert.equal(calls.length, result.attempts);
  assert.equal(clock.now(), deadlineAt);
  assert.ok(clock.now() <= deadlineAt);
  assert.equal(restartIntentState(clock.now()).status, 'none');

  const later = await resume(clock, fetchStatus);
  assert.equal(later.kind, 'none');
  assert.equal(calls.length, result.attempts);
});

test('closing the resumed overlay aborts its poll without another request', async () => {
  const clock = virtualClock();
  assert.equal(
    rememberRestartIntent(
      { previousBootId: OLD_BOOT, deadlineAt: clock.start + RESTART_DEADLINE_MS, targetTab: null },
      clock.start,
    ),
    true,
  );

  const controller = new AbortController();
  let calls = 0;
  const result = await resume(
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

  assert.equal(result.kind, 'cancelled');
  assert.equal(calls, 1);
  assert.equal(restartIntentState(clock.now()).status, 'none');
});

test('a stale intent is cleared during login without any status read', async () => {
  const clock = virtualClock();
  const deadlineAt = clock.start + RESTART_DEADLINE_MS;
  assert.equal(
    rememberRestartIntent(
      { previousBootId: OLD_BOOT, deadlineAt, targetTab: 'basic' },
      clock.start,
    ),
    true,
  );

  // Login finishes at or after the original deadline.
  clock.advance(RESTART_DEADLINE_MS);
  let calls = 0;
  const result = await resume(clock, async () => {
    calls += 1;
    return usableStatus(NEW_BOOT);
  });

  assert.equal(result.kind, 'stale');
  assert.equal(calls, 0);
  assert.equal(restartIntentState(clock.now()).status, 'none');

  const later = await resume(clock, async () => {
    calls += 1;
    return usableStatus(NEW_BOOT);
  });
  assert.equal(later.kind, 'none');
  assert.equal(calls, 0);
});

test('a pending intent can never outlive one restart window', () => {
  const clock = virtualClock();
  // A caller-supplied deadline ten windows away is clamped to one window.
  assert.equal(
    rememberRestartIntent(
      { previousBootId: OLD_BOOT, deadlineAt: clock.start + 10 * RESTART_DEADLINE_MS },
      clock.start,
    ),
    true,
  );
  assert.equal(restartIntentState(clock.start + RESTART_DEADLINE_MS - 1).status, 'live');
  assert.equal(restartIntentState(clock.start + RESTART_DEADLINE_MS).status, 'expired');
  // An already-expired intent is not accepted at all.
  assert.equal(
    rememberRestartIntent(
      { previousBootId: OLD_BOOT, deadlineAt: clock.start + RESTART_DEADLINE_MS },
      clock.start + RESTART_DEADLINE_MS,
    ),
    false,
  );
  assert.equal(restartIntentState(clock.now()).status, 'none');
});

test('a normal restart success leaves nothing to resume after login', async () => {
  const clock = virtualClock();
  const deadlineAt = clock.start + RESTART_DEADLINE_MS;
  const { fetchStatus, calls } = scriptedFetch([usableStatus(NEW_BOOT)]);

  const normal = await pollRestartLifetime({
    previousBootId: OLD_BOOT,
    deadlineAt,
    signal: new AbortController().signal,
    fetchStatus,
    now: clock.now,
    sleep: clock.sleep,
  });
  assert.equal(normal.kind, 'confirmed');
  assert.equal(normal.bootId, NEW_BOOT);
  assert.equal(calls.length, 1);

  // Normal success closes the overlay, which is the public clear path.
  clearRestartIntent();
  assert.equal(restartIntentState(clock.now()).status, 'none');

  let resumeCalls = 0;
  const resumed = await resume(clock, async () => {
    resumeCalls += 1;
    throw new Error('resumption must not poll after a normal success');
  });

  assert.equal(resumed.kind, 'none');
  assert.equal(resumeCalls, 0);
  assert.equal(calls.length, 1);
});

test('a resumed 401 is reported without confirming and without a POST', async () => {
  const clock = virtualClock();
  const deadlineAt = clock.start + RESTART_DEADLINE_MS;
  assert.equal(
    rememberRestartIntent({ previousBootId: OLD_BOOT, deadlineAt, targetTab: null }, clock.start),
    true,
  );
  clock.advance(2_000);

  const calls = installStatusResponses([
    { body: { error: 'Authentication required' }, status: 401 },
  ]);
  const result = await resume(clock, productionFetchStatus);

  assert.equal(result.kind, 'auth-required');
  assert.equal(result.attempts, 1);
  assert.ok(result.error instanceof HttpError);
  assert.equal(result.error.status, 401);
  assert.equal(calls.length, 1);
  assert.equal(calls[0].url, '/api/status');
  // The consumed intent is gone; a second trigger cannot loop on its own.
  assert.equal(restartIntentState(clock.now()).status, 'none');
});
