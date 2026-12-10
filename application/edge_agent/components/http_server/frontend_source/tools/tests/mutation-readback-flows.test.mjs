#!/usr/bin/env node
// Host regression for the remaining UI-04 unknown-write flows: upload, folder
// create, automation create/update, draft actions, session create, and message
// send/cancel. Executes the production TypeScript through Node's type
// stripping with a mocked device HTTP API; no browser, firmware or board is
// involved. Run from frontend_source:
//
//   node --test tools/tests/mutation-readback-flows.test.mjs
//
// Every scenario enforces the same policy as the original reconciliation
// suite: a normal success and a confirmed 4xx keep their one-request behavior,
// while timeouts, network failures and 5xx responses trigger exactly one
// bounded readback of the intended object and never replay the mutation.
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
  cancelWebimRequest,
  createAutomation,
  createFolder,
  createWebimSession,
  runAutomationDraftAction,
  sendWebimMessage,
  updateAutomation,
  uploadFile,
} = await import('../../src/api/client.ts');
const { MutationOutcomeError } = await import('../../src/api/mutation.ts');

function json(body, status = 200) {
  return new Response(JSON.stringify(body), {
    status,
    headers: { 'content-type': 'application/json' },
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

function urlOf(call) {
  return new URL(call.url, 'http://device');
}

const mutations = (calls) => calls.filter((call) => call.method !== 'GET');
const readbacks = (calls) => calls.filter((call) => call.method === 'GET');

function assertOutcome(error, outcome, reason) {
  assert.ok(error instanceof MutationOutcomeError, `expected MutationOutcomeError, got ${error}`);
  assert.equal(error.outcome, outcome);
  assert.equal(error.reason, reason);
  return true;
}

/* ── uploadFile ───────────────────────────────────────────────────────────── */

const uploadFileBody = () => new File(['hello'], 'hello.txt');

test('upload: normal success keeps one request and no readback', async () => {
  const calls = installFetch([json({ ok: true })]);

  const result = await uploadFile('/notes/hello.txt', uploadFileBody());

  assert.deepEqual(result, { ok: true });
  assert.equal(calls.length, 1);
  assert.equal(calls[0].method, 'POST');
  assert.equal(urlOf(calls[0]).pathname, '/api/files/upload');
  assert.equal(urlOf(calls[0]).searchParams.get('path'), '/notes/hello.txt');
});

test('upload: confirmed 4xx is a failure without readback', async () => {
  const calls = installFetch([json({ error: 'Parent directory not found' }, 400)]);

  await assert.rejects(
    uploadFile('/missing/hello.txt', uploadFileBody()),
    (error) => error.name === 'HttpError' && error.status === 400,
  );
  assert.equal(calls.length, 1);
});

test('upload: a matching listing recovers a lost acknowledgement without re-uploading', async () => {
  const calls = installFetch([
    timeoutError(),
    json({
      path: '/notes',
      entries: [{ name: 'hello.txt', path: '/notes/hello.txt', is_dir: false, size: 5 }],
      has_more: false,
    }),
  ]);

  const result = await uploadFile('/notes/hello.txt', uploadFileBody());

  assert.deepEqual(result, { ok: true });
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1, 'the upload body must never be re-sent');
  assert.equal(urlOf(calls[1]).pathname, '/api/files');
  assert.equal(urlOf(calls[1]).searchParams.get('path'), '/notes');
  assert.equal(urlOf(calls[1]).searchParams.get('limit'), '200');
});

test('upload: a different listed size proves the old file is still there', async () => {
  const calls = installFetch([
    networkError(),
    json({
      path: '/notes',
      entries: [{ name: 'hello.txt', path: '/notes/hello.txt', is_dir: false, size: 1 }],
      has_more: false,
    }),
  ]);

  await assert.rejects(uploadFile('/notes/hello.txt', uploadFileBody()), (error) =>
    assertOutcome(error, 'failed', 'not-applied'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('upload: a directory at the target path proves the upload did not apply', async () => {
  const calls = installFetch([
    timeoutError(),
    json({
      path: '/notes',
      entries: [{ name: 'hello.txt', path: '/notes/hello.txt', is_dir: true, size: 0 }],
      has_more: false,
    }),
  ]);

  await assert.rejects(uploadFile('/notes/hello.txt', uploadFileBody()), (error) =>
    assertOutcome(error, 'failed', 'not-applied'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('upload: an incomplete parent listing leaves the outcome unknown', async () => {
  const calls = installFetch([
    timeoutError(),
    json({ path: '/notes', entries: [], has_more: true }),
  ]);

  await assert.rejects(uploadFile('/notes/hello.txt', uploadFileBody()), (error) =>
    assertOutcome(error, 'unknown', 'unverifiable'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('upload: a failed readback reports an explicit unknown', async () => {
  const calls = installFetch([timeoutError(), json({ error: 'busy' }, 503)]);

  await assert.rejects(uploadFile('/notes/hello.txt', uploadFileBody()), (error) =>
    assertOutcome(error, 'unknown', 'readback-failed'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

/* ── createFolder ─────────────────────────────────────────────────────────── */

test('folder create: normal success keeps one request and no readback', async () => {
  const calls = installFetch([json({ ok: true })]);

  const result = await createFolder('/notes/archive');

  assert.deepEqual(result, { ok: true });
  assert.equal(calls.length, 1);
  assert.equal(calls[0].method, 'POST');
  assert.equal(urlOf(calls[0]).pathname, '/api/files/mkdir');
  assert.deepEqual(JSON.parse(calls[0].body), { path: '/notes/archive' });
});

test('folder create: the recursive flag is still sent unchanged', async () => {
  const calls = installFetch([json({ ok: true })]);

  await createFolder('/inbox/webim', { recursive: true });

  assert.deepEqual(JSON.parse(calls[0].body), { path: '/inbox/webim', recursive: true });
  assert.equal(calls.length, 1);
});

test('folder create: confirmed 4xx is a failure without readback', async () => {
  const calls = installFetch([json({ error: 'Invalid path' }, 400)]);

  await assert.rejects(createFolder('/notes/archive'), (error) =>
    error.name === 'HttpError' && error.status === 400,
  );
  assert.equal(calls.length, 1);
});

test('folder create: an existing directory proves the mkdir applied', async () => {
  const calls = installFetch([
    timeoutError(),
    json({
      path: '/notes',
      entries: [{ name: 'archive', path: '/notes/archive', is_dir: true, size: 0 }],
      has_more: false,
    }),
  ]);

  const result = await createFolder('/notes/archive');

  assert.deepEqual(result, { ok: true });
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('folder create: a file at the path is a confirmed failure', async () => {
  const calls = installFetch([
    timeoutError(),
    json({
      path: '/notes',
      entries: [{ name: 'archive', path: '/notes/archive', is_dir: false, size: 3 }],
      has_more: false,
    }),
  ]);

  await assert.rejects(createFolder('/notes/archive'), (error) =>
    assertOutcome(error, 'failed', 'not-applied'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('folder create: a missing entry in a complete listing is a confirmed failure', async () => {
  const calls = installFetch([
    networkError(),
    json({ path: '/notes', entries: [], has_more: false }),
  ]);

  await assert.rejects(createFolder('/notes/archive'), (error) =>
    assertOutcome(error, 'failed', 'not-applied'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

/* ── automation create ────────────────────────────────────────────────────── */

const automationDefinition = () => ({
  name: 'Night report',
  description: 'Summarize the day',
  type: 'agent_task',
  enabled: true,
  paused: false,
  revision: 1,
  schedule: {
    kind: 'daily',
    at_ms: 0,
    time: '09:00',
    weekdays: [],
    interval_ms: 0,
    cron: '',
    start_at_ms: 0,
    end_at_ms: 0,
    max_runs: 0,
  },
  capability: '',
  input: {},
  delivery: { channel: 'web', chat_id: '', policy: 'always' },
  limits: {
    timeout_ms: 60000,
    token_budget: 8000,
    max_output_tokens: 2000,
    max_tool_calls: 20,
    max_iterations: 10,
    retries: 1,
  },
  misfire: 'skip',
  compare: { op: '', threshold: 0, path: '' },
  tools: [],
});

const automationItem = (definition, id, overrides = {}) => ({
  ...definition,
  id,
  scheduler_status: 0,
  ...overrides,
});

test('automation create: normal success keeps one request and returns the id', async () => {
  const calls = installFetch([json({ ok: true, id: 'a_new' })]);

  const result = await createAutomation(automationDefinition(), 'instruction');

  assert.equal(result.id, 'a_new');
  assert.equal(calls.length, 1);
  assert.equal(calls[0].method, 'POST');
  assert.equal(urlOf(calls[0]).pathname, '/api/automations');
});

test('automation create: a matching definition recovers the lost id', async () => {
  const definition = automationDefinition();
  const created = automationItem(definition, 'a_recovered');
  const calls = installFetch([
    timeoutError(),
    json({ items: [created], offset: 0, limit: 100 }),
  ]);

  const result = await createAutomation(definition, 'instruction');

  assert.equal(result.id, 'a_recovered');
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1, 'the create must never be replayed');
  assert.equal(urlOf(calls[1]).pathname, '/api/automations');
  assert.equal(urlOf(calls[1]).searchParams.get('query'), 'Night report');
  assert.equal(urlOf(calls[1]).searchParams.get('limit'), '100');
});

test('automation create: a supplied id is read back directly', async () => {
  const definition = { ...automationDefinition(), id: 'a_fixed' };
  const calls = installFetch([
    timeoutError(),
    json(automationItem(definition, 'a_fixed')),
  ]);

  const result = await createAutomation(definition, 'instruction');

  assert.equal(result.id, 'a_fixed');
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
  assert.equal(urlOf(calls[1]).searchParams.get('id'), 'a_fixed');
});

test('automation create: no matching definition is a confirmed failure', async () => {
  const calls = installFetch([
    timeoutError(),
    json({ items: [], offset: 0, limit: 100 }),
  ]);

  await assert.rejects(createAutomation(automationDefinition(), 'instruction'), (error) =>
    assertOutcome(error, 'failed', 'not-applied'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('automation create: a full readback page cannot prove absence', async () => {
  const definition = automationDefinition();
  const items = Array.from({ length: 100 }, (_, index) =>
    automationItem(definition, `a_${index}`, { name: `Other ${index}` }),
  );
  const calls = installFetch([
    timeoutError(),
    json({ items, offset: 0, limit: 100 }),
  ]);

  await assert.rejects(createAutomation(definition, 'instruction'), (error) =>
    assertOutcome(error, 'unknown', 'unverifiable'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('automation create: confirmed 4xx keeps its original error', async () => {
  const calls = installFetch([json({ ok: false, error: 'ESP_ERR_INVALID_ARG' }, 400)]);

  await assert.rejects(createAutomation(automationDefinition(), 'instruction'), (error) =>
    error.name === 'HttpError' && error.status === 400,
  );
  assert.equal(calls.length, 1);
});

/* ── automation update ────────────────────────────────────────────────────── */

test('automation update: normal success keeps one request and no readback', async () => {
  const calls = installFetch([json({ ok: true, id: 'a1' })]);

  const result = await updateAutomation('a1', automationDefinition(), 'instruction', 3);

  assert.deepEqual(result, { ok: true, id: 'a1' });
  assert.equal(calls.length, 1);
  assert.equal(calls[0].method, 'PUT');
});

test('automation update: an advanced revision with matching fields is applied', async () => {
  const definition = automationDefinition();
  definition.name = 'Night report v2';
  const calls = installFetch([
    timeoutError(),
    json(automationItem(definition, 'a1', { revision: 4 })),
  ]);

  const result = await updateAutomation('a1', definition, 'instruction', 3);

  assert.deepEqual(result, { ok: true, id: 'a1' });
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
  assert.equal(urlOf(calls[0]).pathname, '/api/automations');
  assert.equal(calls[0].method, 'PUT');
  assert.equal(urlOf(calls[1]).searchParams.get('id'), 'a1');
});

test('automation update: an unchanged revision proves the update did not commit', async () => {
  const definition = automationDefinition();
  const calls = installFetch([
    timeoutError(),
    json(automationItem(definition, 'a1', { revision: 3 })),
  ]);

  await assert.rejects(updateAutomation('a1', definition, 'instruction', 3), (error) =>
    assertOutcome(error, 'failed', 'not-applied'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('automation update: a deleted definition is a confirmed failure', async () => {
  const calls = installFetch([timeoutError(), json({ error: 'not found' }, 404)]);

  await assert.rejects(
    updateAutomation('a1', automationDefinition(), 'instruction', 3),
    (error) => assertOutcome(error, 'failed', 'not-applied'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('automation update: a superseding write with other fields is unknown', async () => {
  const definition = automationDefinition();
  const calls = installFetch([
    timeoutError(),
    json(automationItem(definition, 'a1', { revision: 4, name: 'Another edit' })),
  ]);

  await assert.rejects(updateAutomation('a1', definition, 'instruction', 3), (error) =>
    assertOutcome(error, 'unknown', 'unverifiable'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('automation update: a 409 revision conflict keeps its original error', async () => {
  const calls = installFetch([json({ ok: false, error: 'ESP_ERR_INVALID_STATE' }, 409)]);

  await assert.rejects(
    updateAutomation('a1', automationDefinition(), 'instruction', 3),
    (error) => error.name === 'HttpError' && error.status === 409,
  );
  assert.equal(calls.length, 1);
});

/* ── automation draft actions ─────────────────────────────────────────────── */

const draftDefinition = () => ({ ...automationDefinition(), enabled: false });

test('draft confirm: a normal success keeps one request and returns the id', async () => {
  const calls = installFetch([json({ ok: true, id: 'a_confirmed' })]);

  const result = await runAutomationDraftAction(
    'dr_1',
    'confirm',
    'abc123',
    draftDefinition(),
  );

  assert.equal(result.id, 'a_confirmed');
  assert.equal(calls.length, 1);
  assert.equal(calls[0].method, 'POST');
});

test('draft confirm: a matching created automation recovers the lost id', async () => {
  const definition = draftDefinition();
  // Confirm always publishes the automation as enabled.
  const created = automationItem({ ...definition, enabled: true }, 'a_confirmed');
  const calls = installFetch([
    timeoutError(),
    json({ items: [created], offset: 0, limit: 100 }),
  ]);

  const result = await runAutomationDraftAction('dr_1', 'confirm', 'abc123', definition);

  assert.equal(result.id, 'a_confirmed');
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1, 'the confirm must never be replayed');
  assert.equal(urlOf(calls[0]).pathname, '/api/automations/drafts/action');
  assert.equal(urlOf(calls[1]).pathname, '/api/automations');
  assert.equal(urlOf(calls[1]).searchParams.get('query'), 'Night report');
});

test('draft confirm: no matching automation is a confirmed failure', async () => {
  const calls = installFetch([
    timeoutError(),
    json({ items: [], offset: 0, limit: 100 }),
  ]);

  await assert.rejects(
    runAutomationDraftAction('dr_1', 'confirm', 'abc123', draftDefinition()),
    (error) => assertOutcome(error, 'failed', 'not-applied'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('draft confirm without an expected definition stays unknown, never duplicate', async () => {
  const calls = installFetch([
    timeoutError(),
    json({ items: [], offset: 0, limit: 100 }),
  ]);

  await assert.rejects(
    runAutomationDraftAction('dr_1', 'confirm', 'abc123'),
    (error) => assertOutcome(error, 'unknown', 'unverifiable'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
  assert.equal(urlOf(calls[1]).pathname, '/api/automations/drafts');
  assert.equal(urlOf(calls[1]).searchParams.get('session'), 'abc123');
});

test('draft cancel: a normal success keeps one request', async () => {
  const calls = installFetch([json({ ok: true })]);

  const result = await runAutomationDraftAction('dr_1', 'cancel', 'abc123');

  assert.deepEqual(result, { ok: true });
  assert.equal(calls.length, 1);
  assert.equal(calls[0].method, 'POST');
});

test('draft cancel: a vanished draft proves the cancel applied', async () => {
  const calls = installFetch([timeoutError(), json({ items: [] })]);

  const result = await runAutomationDraftAction('dr_1', 'cancel', 'abc123');

  assert.deepEqual(result, { ok: true });
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
  assert.equal(urlOf(calls[1]).pathname, '/api/automations/drafts');
});

test('draft cancel: a still-pending draft is a confirmed failure', async () => {
  const calls = installFetch([
    networkError(),
    json({ items: [{ id: 'dr_1', def: draftDefinition(), owner: 'abc123' }] }),
  ]);

  await assert.rejects(runAutomationDraftAction('dr_1', 'cancel', 'abc123'), (error) =>
    assertOutcome(error, 'failed', 'not-applied'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('draft action: confirmed 4xx keeps its original error', async () => {
  const calls = installFetch([json({ ok: false, error: 'ESP_ERR_NOT_FOUND' }, 404)]);

  await assert.rejects(
    runAutomationDraftAction('dr_1', 'confirm', 'abc123', draftDefinition()),
    (error) => error.name === 'HttpError' && error.status === 404,
  );
  assert.equal(calls.length, 1);
});

/* ── createWebimSession ───────────────────────────────────────────────────── */

test('session create: normal success keeps one request', async () => {
  const calls = installFetch([json({ session: 'abc123', run_state: 'idle' }, 201)]);

  const created = await createWebimSession();

  assert.equal(created.session, 'abc123');
  assert.equal(calls.length, 1);
  assert.equal(calls[0].method, 'POST');
});

test('session create: an ambiguous create is an explicit unknown, never a duplicate', async () => {
  const calls = installFetch([
    timeoutError(),
    json({ items: [], has_more: false, next_cursor: 0, boot_id: 'boot-1' }),
  ]);

  await assert.rejects(createWebimSession(), (error) =>
    assertOutcome(error, 'unknown', 'unverifiable'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1, 'the session must not be created twice');
  assert.equal(urlOf(calls[1]).pathname, '/api/webim/sessions');
});

test('session create: a failed readback reports readback-failed', async () => {
  const calls = installFetch([timeoutError(), json({ error: 'busy' }, 503)]);

  await assert.rejects(createWebimSession(), (error) =>
    assertOutcome(error, 'unknown', 'readback-failed'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('session create: confirmed 4xx keeps its original error', async () => {
  const calls = installFetch([json({ error: 'invalid_request' }, 400)]);

  await assert.rejects(createWebimSession(), (error) =>
    error.name === 'HttpError' && error.status === 400,
  );
  assert.equal(calls.length, 1);
});

/* ── sendWebimMessage ─────────────────────────────────────────────────────── */

const historyPage = (overrides = {}) => ({
  messages: [],
  total: 0,
  revision: 0,
  has_more: false,
  next_before: 0,
  run_state: 'idle',
  boot_id: 'boot-2',
  ...overrides,
});

test('send: normal success keeps one request', async () => {
  const calls = installFetch([json({ run_id: 7, boot_id: 'boot-1' }, 202)]);

  const receipt = await sendWebimMessage('abc123', 'msg-1', 'hello');

  assert.deepEqual(receipt, { run_id: 7, boot_id: 'boot-1' });
  assert.equal(calls.length, 1);
  assert.equal(calls[0].method, 'POST');
  assert.equal(urlOf(calls[0]).pathname, '/api/webim/send');
  assert.deepEqual(JSON.parse(calls[0].body), {
    session: 'abc123',
    client_message_id: 'msg-1',
    text: 'hello',
    files: [],
  });
});

test('send: a persisted user record recovers the lost receipt', async () => {
  const calls = installFetch([
    timeoutError(),
    json(historyPage({
      messages: [{ seq: 1, role: 'user', text: 'hello' }],
      total: 1,
      revision: 1,
      run_state: 'running',
    })),
  ]);

  const receipt = await sendWebimMessage('abc123', 'msg-1', 'hello');

  assert.deepEqual(receipt, { run_id: 0, boot_id: 'boot-2' });
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1, 'the message must never be re-sent');
  assert.equal(urlOf(calls[1]).pathname, '/api/webim/sessions/abc123/messages');
});

test('send: a matching record above the observed seq is applied', async () => {
  const calls = installFetch([
    timeoutError(),
    json(historyPage({
      messages: [{ seq: 6, role: 'user', text: 'hello' }],
      run_state: 'running',
    })),
  ]);

  const receipt = await sendWebimMessage('abc123', 'msg-1', 'hello', [], { afterSeq: 5 });

  assert.deepEqual(receipt, { run_id: 0, boot_id: 'boot-2' });
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('send: an older identical record is not attributed to this send', async () => {
  const calls = installFetch([
    timeoutError(),
    json(historyPage({
      messages: [{ seq: 5, role: 'user', text: 'hello' }],
      run_state: 'idle',
    })),
  ]);

  await assert.rejects(
    sendWebimMessage('abc123', 'msg-1', 'hello', [], { afterSeq: 5 }),
    (error) => assertOutcome(error, 'failed', 'not-applied'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('send: file references are compared in the device canonical form', async () => {
  const calls = installFetch([
    timeoutError(),
    json(historyPage({
      messages: [{ seq: 1, role: 'user', text: 'look\n/files/inbox/a.png' }],
      run_state: 'queued',
    })),
  ]);

  const receipt = await sendWebimMessage('abc123', 'msg-2', 'look', ['/inbox/a.png']);

  assert.deepEqual(receipt, { run_id: 0, boot_id: 'boot-2' });
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('send: an idle session without the record proves the send did not apply', async () => {
  const calls = installFetch([timeoutError(), json(historyPage())]);

  await assert.rejects(sendWebimMessage('abc123', 'msg-1', 'hello'), (error) =>
    assertOutcome(error, 'failed', 'not-applied'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('send: an active run without the record stays unknown', async () => {
  const calls = installFetch([timeoutError(), json(historyPage({ run_state: 'running' }))]);

  await assert.rejects(sendWebimMessage('abc123', 'msg-1', 'hello'), (error) =>
    assertOutcome(error, 'unknown', 'unverifiable'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('send: a failed history readback reports readback-failed', async () => {
  const calls = installFetch([timeoutError(), json({ error: 'storage_error' }, 503)]);

  await assert.rejects(sendWebimMessage('abc123', 'msg-1', 'hello'), (error) =>
    assertOutcome(error, 'unknown', 'readback-failed'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('send: confirmed 4xx keeps its original error', async () => {
  const calls = installFetch([json({ error: 'attachment_invalid' }, 400)]);

  await assert.rejects(sendWebimMessage('abc123', 'msg-1', 'hello'), (error) =>
    error.name === 'HttpError' && error.status === 400,
  );
  assert.equal(calls.length, 1);
});

/* ── cancelWebimRequest ───────────────────────────────────────────────────── */

const sessionState = (overrides = {}) => ({
  session: 'abc123',
  title: 'Chat',
  source: 'local',
  chat_id: 'web-ui',
  alias: '',
  activity_order: 1,
  reply_channel: 'web',
  can_send: true,
  run_state: 'idle',
  ...overrides,
});

test('cancel: normal success keeps one request and no readback', async () => {
  const calls = installFetch([json({ ok: true })]);

  const result = await cancelWebimRequest('abc123');

  assert.deepEqual(result, { ok: true });
  assert.equal(calls.length, 1);
  assert.equal(calls[0].method, 'POST');
});

test('cancel: an idle session readback proves the cancel applied', async () => {
  const calls = installFetch([timeoutError(), json(sessionState())]);

  const result = await cancelWebimRequest('abc123');

  assert.deepEqual(result, { ok: true });
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1, 'the cancel must never be replayed');
  assert.equal(urlOf(calls[1]).pathname, '/api/webim/sessions/abc123');
});

test('cancel: a still-running session readback stays unknown', async () => {
  const calls = installFetch([timeoutError(), json(sessionState({ run_state: 'running' }))]);

  await assert.rejects(cancelWebimRequest('abc123'), (error) =>
    assertOutcome(error, 'unknown', 'unverifiable'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('cancel: a vanished session proves no cancel was accepted', async () => {
  const calls = installFetch([timeoutError(), json({ error: 'session_not_found' }, 404)]);

  await assert.rejects(cancelWebimRequest('abc123'), (error) =>
    assertOutcome(error, 'failed', 'not-applied'),
  );
  assert.equal(calls.length, 2);
  assert.equal(mutations(calls).length, 1);
});

test('cancel: a 409 not-running response keeps its original error', async () => {
  const calls = installFetch([json({ ok: false, error: 'not_running' }, 409)]);

  await assert.rejects(cancelWebimRequest('abc123'), (error) =>
    error.name === 'HttpError' && error.status === 409,
  );
  assert.equal(calls.length, 1);
});
