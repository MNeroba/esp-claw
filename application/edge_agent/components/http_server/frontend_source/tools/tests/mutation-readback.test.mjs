#!/usr/bin/env node
// Host regression for UI-04 unknown-write reconciliation. Executes the
// production TypeScript through Node's type stripping with a mocked device
// HTTP API; no browser, firmware or board is involved. Run from
// frontend_source:
//
//   node --test tools/tests/mutation-readback.test.mjs
//
// Each scenario checks the bounded readback policy: normal success and
// confirmed 4xx errors keep their original one-request behavior, while
// timeouts, network failures and 5xx responses trigger exactly one readback
// and never replay the mutation.
import assert from 'node:assert/strict';
import { registerHooks } from 'node:module';
import { afterEach, test } from 'node:test';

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
afterEach(() => {
  globalThis.fetch = originalFetch;
});

const {
  deleteAutomation,
  deletePath,
  deleteWebimSession,
  renameWebimSession,
  runAutomationAction,
  saveConfigPatch,
  saveFileContent,
  setWebimSessionPinned,
} = await import('../../src/api/client.ts');
const { MutationOutcomeError, reconcileMutation } = await import('../../src/api/mutation.ts');

function json(body, status = 200) {
  return new Response(JSON.stringify(body), {
    status,
    headers: { 'content-type': 'application/json' },
  });
}

function text(body, status = 200) {
  return new Response(body, {
    status,
    headers: { 'content-type': 'text/plain; charset=utf-8' },
  });
}

const timeoutError = () => new DOMException('timed out', 'TimeoutError');
const networkError = () => new TypeError('fetch failed');

/** Install a finite fetch sequence and record every request. */
function installFetch(steps) {
  const calls = [];
  globalThis.fetch = async (input, init = {}) => {
    const method = init.method ?? 'GET';
    calls.push({ url: String(input), method, body: init.body });
    const step = steps.shift();
    if (!step) throw new Error(`Unexpected fetch: ${method} ${input}`);
    if (step instanceof Error || step instanceof DOMException) throw step;
    if (typeof step === 'function') return step(input, init);
    return step;
  };
  return calls;
}

function assertOutcome(error, outcome, reason) {
  assert.ok(error instanceof MutationOutcomeError, `expected MutationOutcomeError, got ${error}`);
  assert.equal(error.outcome, outcome);
  assert.equal(error.reason, reason);
  return true;
}

const mutations = (calls) => calls.filter((call) => call.method !== 'GET');

test('config save: normal success keeps one request and no readback', async () => {
  const calls = installFetch([json({ ok: true, applied: 1 })]);

  const result = await saveConfigPatch({ llm_model: 'qwen3' });

  assert.deepEqual(result, { ok: true, applied: 1 });
  assert.equal(calls.length, 1);
  assert.equal(calls[0].method, 'POST');
  assert.equal(calls[0].url, '/api/config');
});

test('config save: confirmed 4xx is a failure without readback', async () => {
  const calls = installFetch([json({ error: 'invalid_request' }, 400)]);

  await assert.rejects(
    saveConfigPatch({ llm_model: 'bad' }),
    (error) => error.name === 'HttpError' && error.status === 400,
  );
  assert.equal(calls.length, 1);
});

test('config save: timeout followed by a matching readback is reconciled', async () => {
  const calls = installFetch([
    timeoutError(),
    json({ llm_model: 'qwen3', wifi_ssid: 'unchanged' }),
  ]);

  const result = await saveConfigPatch({ llm_model: 'qwen3' });

  assert.deepEqual(result, { ok: true, applied: 1 });
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
  assert.equal(calls[1].method, 'GET');
  assert.equal(calls[1].url, '/api/config');
});

test('config save: 5xx followed by a matching readback is reconciled', async () => {
  const calls = installFetch([json({ error: 'save_failed' }, 500), json({ llm_model: 'qwen3' })]);

  const result = await saveConfigPatch({ llm_model: 'qwen3' });

  assert.deepEqual(result, { ok: true, applied: 1 });
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('config save: timeout followed by a different value is a confirmed failure', async () => {
  const calls = installFetch([networkError(), json({ llm_model: 'old' })]);

  await assert.rejects(saveConfigPatch({ llm_model: 'qwen3' }), (error) =>
    assertOutcome(error, 'failed', 'not-applied'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('config save: failed readback reports an explicit unknown', async () => {
  const calls = installFetch([timeoutError(), json({ error: 'status unavailable' }, 503)]);

  await assert.rejects(saveConfigPatch({ llm_model: 'qwen3' }), (error) =>
    assertOutcome(error, 'unknown', 'readback-failed'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('config save: a masked secret cannot be verified, so the result is unknown', async () => {
  const calls = installFetch([timeoutError(), json({ llm_api_key: '********' })]);

  await assert.rejects(saveConfigPatch({ llm_api_key: 'new-secret' }), (error) =>
    assertOutcome(error, 'unknown', 'unverifiable'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('config save: an explicit secret clear is verifiable from the mask', async () => {
  const calls = installFetch([timeoutError(), json({ wifi_password: '' })]);

  const result = await saveConfigPatch({ wifi_password: '' });

  assert.deepEqual(result, { ok: true, applied: 1 });
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('config save: an unapplied secret clear is a confirmed failure', async () => {
  const calls = installFetch([timeoutError(), json({ wifi_password: '********' })]);

  await assert.rejects(saveConfigPatch({ wifi_password: '' }), (error) =>
    assertOutcome(error, 'failed', 'not-applied'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('session rename: a matching readback recovers a lost acknowledgement', async () => {
  const calls = installFetch([
    timeoutError(),
    json({ session: 'abc123', title: 'New title', pinned: false }),
  ]);

  const session = await renameWebimSession('abc123', 'New title');

  assert.equal(session.title, 'New title');
  assert.equal(calls.length, 2);
  assert.equal(calls[0].url, '/api/webim/sessions/abc123');
  assert.equal(calls[0].method, 'PATCH');
  assert.equal(calls[1].method, 'GET');
});

test('session pin: a different pinned state is a confirmed failure', async () => {
  const calls = installFetch([
    timeoutError(),
    json({ session: 'abc123', title: 'Title', pinned: false }),
  ]);

  await assert.rejects(setWebimSessionPinned('abc123', true), (error) =>
    assertOutcome(error, 'failed', 'not-applied'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('session delete: a 404 readback proves the session is gone', async () => {
  const calls = installFetch([timeoutError(), json({ error: 'session_not_found' }, 404)]);

  const result = await deleteWebimSession('abc123');

  assert.deepEqual(result, { ok: true });
  assert.equal(calls.length, 2);
  assert.equal(calls[0].method, 'DELETE');
  assert.equal(calls[1].method, 'GET');
});

test('automation disable: a matching definition recovers a lost acknowledgement', async () => {
  const calls = installFetch([timeoutError(), json({ id: 'a1', enabled: false, paused: false })]);

  const result = await runAutomationAction('disable', { id: 'a1' });

  assert.deepEqual(result, { ok: true });
  assert.equal(calls.length, 2);
  assert.equal(calls[0].url, '/api/automations/action');
  assert.equal(calls[1].url, '/api/automations?id=a1');
  assert.equal(mutations(calls).length, 1);
});

test('automation delete: a 404 readback proves the definition is gone', async () => {
  const calls = installFetch([timeoutError(), json({ error: 'not_found' }, 404)]);

  const result = await deleteAutomation('a1');

  assert.deepEqual(result, { ok: true });
  assert.equal(calls.length, 2);
  assert.equal(calls[0].method, 'DELETE');
  assert.equal(calls[1].url, '/api/automations?id=a1');
});

test('automation run: a finished execution is unknown, never a failure replay', async () => {
  const calls = installFetch([
    timeoutError(),
    json({
      items: [],
      runtime: { active: null, queue: [], queue_depth: 0, slot_blocked: false },
    }),
  ]);

  await assert.rejects(runAutomationAction('run', { id: 'a1' }), (error) =>
    assertOutcome(error, 'unknown', 'unverifiable'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('file save: a matching readback recovers a lost acknowledgement', async () => {
  const calls = installFetch([timeoutError(), text('updated body')]);

  const result = await saveFileContent('/notes/a.txt', 'updated body');

  assert.deepEqual(result, { ok: true });
  assert.equal(calls.length, 2);
  assert.equal(calls[0].method, 'POST');
  assert.equal(calls[1].url, '/files/notes/a.txt');
});

test('file save: stale readback content is a confirmed failure', async () => {
  const calls = installFetch([timeoutError(), text('old body')]);

  await assert.rejects(saveFileContent('/notes/a.txt', 'updated body'), (error) =>
    assertOutcome(error, 'failed', 'not-applied'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('file delete: a complete parent listing without the entry proves deletion', async () => {
  const calls = installFetch([
    timeoutError(),
    json({
      path: '/notes',
      entries: [{ name: 'other.txt', path: '/notes/other.txt', is_dir: false, size: 3 }],
      has_more: false,
    }),
  ]);

  const result = await deletePath('/notes/gone.txt');

  assert.deepEqual(result, { ok: true });
  assert.equal(calls.length, 2);
  assert.equal(calls[0].method, 'DELETE');
  assert.equal(calls[1].method, 'GET');
  assert.match(calls[1].url, /^\/api\/files\?path=%2Fnotes/);
});

test('file delete: a still-listed entry is a confirmed failure', async () => {
  const calls = installFetch([
    timeoutError(),
    json({
      path: '/notes',
      entries: [{ name: 'gone.txt', path: '/notes/gone.txt', is_dir: false, size: 3 }],
      has_more: false,
    }),
  ]);

  await assert.rejects(deletePath('/notes/gone.txt'), (error) =>
    assertOutcome(error, 'failed', 'not-applied'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('file delete: an incomplete listing cannot prove deletion', async () => {
  const calls = installFetch([
    timeoutError(),
    json({
      path: '/notes',
      entries: [],
      has_more: true,
    }),
  ]);

  await assert.rejects(deletePath('/notes/gone.txt'), (error) =>
    assertOutcome(error, 'unknown', 'unverifiable'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('readback has a hard bound and never replays the mutation', async () => {
  let writes = 0;
  const started = Date.now();

  await assert.rejects(
    reconcileMutation({
      write: async () => {
        writes += 1;
        throw new TypeError('fetch failed');
      },
      // Deliberately ignores the abort signal to prove the helper's own bound.
      readback: () => new Promise(() => {}),
      verify: () => 'applied',
      timeoutMs: 25,
    }),
    (error) => assertOutcome(error, 'unknown', 'readback-failed'),
  );

  assert.equal(writes, 1);
  assert.ok(Date.now() - started < 1_000, 'readback bound should be enforced');
});
