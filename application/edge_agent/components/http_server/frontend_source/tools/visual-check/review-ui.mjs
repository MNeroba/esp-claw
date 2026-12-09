#!/usr/bin/env node
/*
 * Production-bundle interaction regression and bilingual README previews.
 * Uses local synthetic API data only; all page HTTP traffic outside localhost
 * is intercepted. No device, Telegram or LLM requests are made.
 *
 * From frontend_source, after pnpm build:
 *   node tools/visual-check/review-ui.mjs --browser /path/to/chrome
 *   Add --screenshots ../../../../../docs/readme to refresh README images.
 * Results and default images are written to /tmp/esp-claw-ui-review.
 * Requires Node 22+ (built-in WebSocket), no additional package dependencies.
 */
import { createServer } from 'node:http';
import { readFile, writeFile, mkdir, mkdtemp, rm } from 'node:fs/promises';
import { dirname, resolve, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { tmpdir } from 'node:os';
import { parseArgs } from 'node:util';
import { createHash } from 'node:crypto';
import { gunzipSync } from 'node:zlib';
import { spawn } from 'node:child_process';
import assert from 'node:assert/strict';
const { values } = parseArgs({
  options: {
    browser: { type: 'string' },
    out: { type: 'string', default: join(tmpdir(), 'esp-claw-ui-review') },
    screenshots: { type: 'string' },
    port: { type: 'string', default: '4187' },
    debugPort: { type: 'string', default: '9343' },
  },
});
if (!values.browser)
  throw Error('Pass --browser /path/to/chrome (Node 22+ and dist/index.html.gz required)');
const FRONT = resolve(dirname(fileURLToPath(import.meta.url)), '../..');
const OUT = resolve(values.out);
const SHOTS = resolve(values.screenshots || join(OUT, 'screenshots'));
const ORIGIN = `http://127.0.0.1:${values.port}`;
const DEBUG = `http://127.0.0.1:${values.debugPort}`;
await mkdir(OUT, { recursive: true });
await mkdir(SHOTS, { recursive: true });
const profile = await mkdtemp(join(tmpdir(), 'esp-claw-ui-review-'));

const html = gunzipSync(await readFile(FRONT + '/dist/index.html.gz'));
const status = JSON.parse(
  await readFile(FRONT + '/tools/visual-check/fixtures/status-live.json', 'utf8'),
);
status.boot_id = 'demo-only-20261209';
status.report = { redacted: true };
status.ip = '192.0.2.10';
status.network = {
  ...status.network,
  ssid: 'ESP-Claw Demo',
  ip: '192.0.2.10',
  mac: '02:00:00:00:00:01',
  gateway: '192.0.2.1',
  dns: '192.0.2.1',
};
status.device = {
  ...status.device,
  git_version: 'Web UI 2.2 · demo',
  git_commit: 'demo-only',
  git_dirty: false,
  build_id: 'Synthetic preview',
  build_date: '09 Dec 2026',
};
status.agent.model = 'deepseek-v4.1-flash';
status.llm.supports_vision = true;
status.llm.capabilities.configured.vision = true;
status.llm.capabilities.verified = { tools: null, vision: null };
status.llm.capabilities.verified_at_unix_seconds = null;
status.llm.last_error = '';
const ids = [
  'board_manager',
  'button',
  'ble',
  'capability',
  'delay',
  'display',
  'event_publisher',
  'http_server',
  'json',
  'mqtt',
  'image',
  'thread',
  'led_strip',
  'storage',
  'system',
];
const old = ['adc', 'gpio', 'i2c', 'ledc', 'mcpwm', 'pcnt', 'rmt', 'touch', ...ids.slice(0, 6)];
let config = {
  wifi_ssid: 'ESP-Claw Demo',
  wifi_password: '********',
  ap_ssid: 'ESP-Claw Setup',
  ap_password: '********',
  ap_behavior: 'keep',
  llm_api_key: '********',
  llm_backend_type: 'openai_compatible',
  llm_endpoint_provider: 'static',
  llm_model: 'deepseek-v4.1-flash',
  llm_base_url: 'https://opencode.ai/inference/go/openai/v1',
  llm_auth_type: 'bearer',
  llm_timeout_ms: '120000',
  llm_max_tokens: '4096',
  llm_default_image_max_bytes: '524288',
  llm_max_tokens_field: 'max_tokens',
  llm_reasoning_effort: 'max',
  llm_supports_tools: 'true',
  llm_supports_vision: 'true',
  llm_image_remote_url_only: 'false',
  image_quality: 'balanced',
  image_auto_optimize: 'true',
  tg_bot_token: '********',
  tg_admin_user_id: '123456789',
  tg_language: 'auto',
  tg_live_progress: 'true',
  tg_notifications: 'true',
  tg_quick_actions: 'true',
  tg_auto_register: 'true',
  tg_send_reasoning: 'false',
  session_retention_days: '0',
  memory_mode: 'smart',
  recent_messages: '12',
  auto_compaction: 'false',
  context_target_tokens: '8192',
  summary_budget: '512',
  search_provider: 'brave',
  search_brave_key: '********',
  search_tavily_key: '',
  search_http_allowlist: '',
  enabled_cap_groups: '',
  llm_visible_cap_groups: '',
  enabled_lua_modules: old.join(','),
  time_timezone: 'EET-2EEST,M3.5.0/3,M10.5.0/4',
};
const postBodies = [];
const requests = [];
let lang = 'en';
const session = {
  session: '11111111111111111111111111111111',
  title: 'Getting started · demo',
  source: 'web',
  chat_id: 'demo',
  alias: 'demo',
  activity_order: 3,
  updated_at: 1796817600000,
  last_message_at: 1796817600000,
  pinned: true,
  reply_channel: 'web',
  can_send: true,
  run_state: 'idle',
};
const demoMessages = () =>
  lang === 'ru'
    ? [
        { seq: 1, role: 'user', text: 'Что умеет ESP-Claw?', ts_ms: 1796817300000 },
        {
          seq: 2,
          role: 'assistant',
          text: '### Персональный агент на ESP32-S3\n\nОбщайтесь через **Telegram** или этот веб-интерфейс.\n\n- Анализируйте изображения с поддерживаемой LLM.\n- Сохраняйте профиль, знания и историю диалогов.\n- Настраивайте автоматизации, Skills и Lua.\n\nЭто демонстрационный диалог; реальные запросы не выполнялись.',
          ts_ms: 1796817360000,
        },
      ]
    : [
        { seq: 1, role: 'user', text: 'What can I do with ESP-Claw?', ts_ms: 1796817300000 },
        {
          seq: 2,
          role: 'assistant',
          text: '### A personal agent on your ESP32-S3\n\nTalk to your agent through **Telegram** or this web console.\n\n- Analyze images with a compatible LLM.\n- Keep a personal profile, memory and conversation history.\n- Configure automations, Skills and Lua modules.\n\nThis is a demo conversation. No live model or device requests were made.',
          ts_ms: 1796817360000,
        },
      ];
const json = (res, data) => {
  res.writeHead(200, { 'content-type': 'application/json', 'cache-control': 'no-store' });
  res.end(JSON.stringify(data));
};
const sockets = new Set();
const server = createServer(async (req, res) => {
  const u = new URL(req.url, 'http://127.0.0.1');
  requests.push(u.pathname);
  if (u.searchParams.has('lang')) lang = u.searchParams.get('lang');
  if (u.pathname === '/api/auth/status')
    return json(res, { configured: true, authenticated: true });
  if (u.pathname === '/api/status') return json(res, status);
  if (u.pathname === '/api/config') {
    if (req.method === 'POST') {
      let b = '';
      for await (const p of req) b += p;
      const patch = JSON.parse(b);
      postBodies.push(patch);
      Object.assign(config, patch);
      return json(res, { ok: true });
    }
    return json(res, config);
  }
  if (u.pathname === '/api/lua-modules')
    return json(res, { items: ids.map((module_id) => ({ module_id, display_name: module_id })) });
  if (u.pathname === '/api/capabilities')
    return json(res, {
      items: [
        { group_id: 'cap_lua', display_name: 'Lua runtime', default_llm_visible: true },
        { group_id: 'cap_system', display_name: 'System', default_llm_visible: true },
        { group_id: 'cap_files', display_name: 'Files', default_llm_visible: true },
      ],
    });
  if (u.pathname === '/api/im/telegram')
    return json(res, {
      commands: [
        {
          id: 'help',
          category: 'core',
          description_en: 'Show commands',
          description_ru: 'Список команд',
          available: true,
          in_menu: true,
        },
      ],
      running: 'true',
      bot_username: 'esp_claw_demo_bot',
      registration: { state: 'ok', uptime_ms: 6000 },
    });
  if (u.pathname === '/api/webim/sessions')
    return json(res, {
      items: [{ ...session, title: lang === 'ru' ? 'Знакомство с агентом · демо' : session.title }],
      has_more: false,
      next_cursor: 0,
      boot_id: status.boot_id,
    });
  if (u.pathname === `/api/webim/sessions/${session.session}`) return json(res, session);
  if (u.pathname === `/api/webim/sessions/${session.session}/messages`)
    return json(res, {
      messages: demoMessages(),
      total: 2,
      revision: 1,
      has_more: false,
      next_before: 0,
      run_state: 'idle',
      boot_id: status.boot_id,
    });
  if (u.pathname === '/api/automations/drafts') return json(res, { items: [] });
  if (u.pathname === '/api/files') return json(res, { entries: [], path: '/' });
  if (u.pathname.startsWith('/files/memory/')) {
    res.writeHead(200, { 'content-type': 'text/plain' });
    return res.end('# Demo profile\n\nSynthetic content for interface review.');
  }
  if (u.pathname.startsWith('/api/')) return json(res, { items: [], ok: true });
  if (u.pathname === '/favicon.ico') {
    res.writeHead(204);
    return res.end();
  }
  res.writeHead(200, { 'content-type': 'text/html' });
  res.end(html);
});
server.on('connection', (s) => {
  sockets.add(s);
  s.on('close', () => sockets.delete(s));
});
server.on('upgrade', (req, s) => {
  const a = createHash('sha1')
    .update(req.headers['sec-websocket-key'] + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11')
    .digest('base64');
  s.write(
    'HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ' +
      a +
      '\r\n\r\n',
  );
});
await new Promise((r) => server.listen(Number(values.port), '127.0.0.1', r));
const browser = spawn(
  values.browser,
  [
    '--headless=new',
    '--no-sandbox',
    '--disable-dev-shm-usage',
    '--disable-gpu',
    '--no-first-run',
    '--disable-extensions',
    '--remote-allow-origins=*',
    '--disable-background-networking',
    '--disable-component-update',
    `--user-data-dir=${profile}`,
    `--remote-debugging-port=${values.debugPort}`,
    'about:blank',
  ],
  { stdio: 'ignore' },
);
process.on('exit', () => {
  browser.kill('SIGKILL');
  for (const s of sockets) s.destroy();
  server.close();
});
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
async function waitHttp(url) {
  for (let i = 0; i < 100; i++) {
    try {
      return await (await fetch(url)).json();
    } catch {}
    await sleep(100);
  }
  throw Error('Browser launch timeout');
}
await waitHttp(DEBUG + '/json/version');
const page = await (await fetch(DEBUG + '/json/new?about:blank', { method: 'PUT' })).json();
const ws = new WebSocket(page.webSocketDebuggerUrl);
await new Promise((resolve, reject) => {
  ws.addEventListener('open', resolve);
  ws.addEventListener('error', reject);
});
let seq = 0;
const waiting = new Map();
const exceptions = [];
const send = (method, params = {}) =>
  new Promise((resolve, reject) => {
    const id = ++seq;
    waiting.set(id, { resolve, reject });
    ws.send(JSON.stringify({ id, method, params }));
  });
ws.addEventListener('message', async (event) => {
  const m = JSON.parse(event.data);
  if (m.id) {
    const p = waiting.get(m.id);
    waiting.delete(m.id);
    if (m.error) p.reject(m.error);
    else p.resolve(m.result);
  } else if (m.method === 'Runtime.exceptionThrown') {
    exceptions.push(m.params.exceptionDetails);
  } else if (m.method === 'Fetch.requestPaused') {
    const { requestId, request } = m.params;
    if (request.url.startsWith(ORIGIN + '/')) await send('Fetch.continueRequest', { requestId });
    else {
      const data = {
        data: [
          {
            id: 'deepseek-v4.1-flash',
            name: 'DeepSeek V4.1 Flash',
            type: 'chat',
            modalities: { input: ['text', 'image'] },
            capabilities: {
              tools: { supported: true },
              reasoning: { supported: true, effort: ['none', 'low', 'medium', 'high', 'max'] },
            },
          },
        ],
      };
      await send('Fetch.fulfillRequest', {
        requestId,
        responseCode: 200,
        responseHeaders: [
          { name: 'Content-Type', value: 'application/json' },
          { name: 'Access-Control-Allow-Origin', value: '*' },
        ],
        body: Buffer.from(JSON.stringify(data)).toString('base64'),
      });
    }
  }
});
await send('Page.enable');
await send('Runtime.enable');
await send('Emulation.setTimezoneOverride', { timezoneId: 'Europe/Riga' });
await send('Fetch.enable', { patterns: [{ urlPattern: 'http*' }] });
const evaluate = async (expression) => {
  const r = await send('Runtime.evaluate', { expression, returnByValue: true, awaitPromise: true });
  if (r.exceptionDetails) throw Error(JSON.stringify(r.exceptionDetails));
  return r.result.value;
};
async function waitFor(expression) {
  for (let i = 0; i < 100; i++) {
    if (await evaluate(expression)) return;
    await sleep(50);
  }
  throw Error('waitFor ' + expression);
}
async function nav(route, language = 'en', width = 1440, height = 960) {
  await send('Emulation.setLocaleOverride', { locale: language === 'ru' ? 'ru-RU' : 'en-GB' });
  await send('Emulation.setDeviceMetricsOverride', {
    width,
    height,
    deviceScaleFactor: 1,
    mobile: width < 700,
  });
  await send('Page.navigate', { url: `${ORIGIN}/?lang=${language}#${route}` });
  await waitFor(
    "!!document.querySelector('main') && !document.body.innerText.includes('Loading configuration')",
  );
  await sleep(450);
}
const visible =
  "e.getClientRects().length && getComputedStyle(e).visibility !== 'hidden' && !e.closest('[hidden]')";
async function click(text) {
  await evaluate(
    `(()=>{const e=[...document.querySelectorAll('button')].find(e=>${visible}&&(e.textContent.trim()===${JSON.stringify(text)}||e.getAttribute('aria-label')===${JSON.stringify(text)}));if(!e)throw Error('Button missing: '+${JSON.stringify(text)});e.click();})()`,
  );
  await sleep(100);
}
async function setInput(label, value) {
  await evaluate(
    `(()=>{const l=[...document.querySelectorAll('label[for]')].find(e=>${visible}&&e.textContent.trim()===${JSON.stringify(label)});const e=l&&document.getElementById(l.htmlFor);if(!e)throw Error('Input missing');e.value=${JSON.stringify(value)};e.dispatchEvent(new Event('input',{bubbles:true}));})()`,
  );
}
async function overflow() {
  return evaluate('document.documentElement.scrollWidth-document.documentElement.clientWidth');
}
const report = [];
try {
  await nav('skills');
  await waitFor("document.querySelectorAll('tr input[type=checkbox]').length===15");
  const count = await evaluate(
    "[...document.querySelectorAll('tr input[type=checkbox]')].filter(e=>e.checked).length",
  );
  assert.equal(count, 6);
  report.push({
    check: 'Saved unavailable Lua IDs render only six available selections',
    result: 'PASS',
  });
  await evaluate(
    "[...document.querySelectorAll('tr')].find(e=>e.innerText.includes('event_publisher')).querySelector('input').click()",
  );
  await click('Save');
  await waitFor("document.body.innerText.includes('Restart required')");
  assert.equal(postBodies.at(-1).enabled_lua_modules, [...old, ids[6]].join(','));
  report.push({
    check: 'Mixed Lua selection saves explicit15IDs/7available; no default-all',
    result: 'PASS',
  });
  await nav('network');
  assert.equal(await evaluate('location.hash'), '#basic');
  await setInput('Wi-Fi SSID', 'Draft network');
  await click('System');
  await waitFor("!!document.querySelector('[role=dialog]')");
  await click('Continue');
  assert.equal(await evaluate('location.hash'), '#system');
  await click('Network');
  assert.equal(
    await evaluate(
      "[...document.querySelectorAll('label[for]')].find(e=>e.textContent==='Wi-Fi SSID').nextElementSibling.querySelector('input').value",
    ),
    'Draft network',
  );
  const beforePost = postBodies.length;
  await click('Save');
  await waitFor("document.body.innerText.includes('Restart required')");
  assert.equal(postBodies.length, beforePost + 1);
  assert.deepEqual(postBodies.at(-1), { wifi_ssid: 'Draft network' });
  report.push({
    check: 'Network draft survives navigation; save posts changed field only',
    result: 'PASS',
  });
  await nav('network');
  await setInput('Wi-Fi SSID', 'History draft');
  await click('System');
  await click('Continue');
  await evaluate('history.back()');
  await waitFor("location.hash==='#basic'");
  await evaluate('history.forward()');
  await waitFor("!!document.querySelector('[role=dialog]')");
  await click('Keep editing');
  await waitFor("location.hash==='#basic'");
  await evaluate('history.forward()');
  await waitFor("!!document.querySelector('[role=dialog]')");
  await click('Continue');
  await waitFor("location.hash==='#system'");
  report.push({
    check: 'Back/Forward cancel and continue preserve history and draft',
    result: 'PASS',
  });
  await nav('lua');
  assert.equal(await evaluate('location.hash'), '#skills');
  await nav('developer');
  assert.equal(await evaluate('location.hash'), '#capabilities');
  await nav('telegram');
  assert.equal(await evaluate('location.hash'), '#im');
  assert.equal(await evaluate("document.body.innerText.includes('Session retention')"), false);
  await nav('memory');
  assert.equal(await evaluate("document.body.innerText.includes('Telegram gateway')"), true);
  report.push({
    check: 'Legacy aliases and Session Retention placement/gateway note',
    result: 'PASS',
  });
  await nav('ai-models');
  assert.equal(await evaluate('location.hash'), '#llm');
  assert.equal(
    await evaluate(
      "document.body.innerText.includes('Image quality') && document.body.innerText.includes('Automatically optimize images')",
    ),
    true,
  );
  await click('Toggle sidebar');
  assert.equal(await evaluate("localStorage.getItem('esp-claw-sidebar-collapsed')"), '1');
  assert.equal(await overflow(), 0);
  await click('Toggle sidebar');
  report.push({
    check: 'AI image settings visible; collapsed desktop navigation has no horizontal overflow',
    result: 'PASS',
  });
  for (const language of ['en', 'ru'])
    for (const route of ['basic', 'system', 'llm', 'im', 'memory', 'skills', 'webim']) {
      await nav(route, language, 390, 844);
      assert.equal(await overflow(), 0, `${language}/${route} overflow`);
      report.push({ check: `Mobile390 ${language}/${route} horizontal layout`, result: 'PASS' });
    }
  for (const language of ['en', 'ru']) {
    await nav('llm', language, 390, 844);
    const openLabel = language === 'ru' ? 'Открыть меню навигации' : 'Open navigation menu';
    await click(openLabel);
    assert.equal(
      await evaluate(
        `document.querySelector('button[aria-label="${openLabel}"]').getAttribute('aria-expanded')`,
      ),
      'true',
    );
    await click(language === 'ru' ? 'Сеть' : 'Network');
    await waitFor("location.hash==='#basic'");
    assert.equal(
      await evaluate(
        `document.querySelector('button[aria-label="${openLabel}"]').getAttribute('aria-expanded')`,
      ),
      'false',
    );
    report.push({
      check: `Mobile390 ${language} menu opens, navigates and closes`,
      result: 'PASS',
    });
  }
  // Measure the visible panel against its workspace, including clipped overflow.
  for (const language of ['en', 'ru']) {
    for (const [width, height, compact] of [[320, 640, false], [768, 1024, false], [1280, 800, false], [1920, 1080, true]]) {
      for (const route of ['webim', 'automations', 'memory', 'skillcatalog', 'status', 'files', 'basic', 'llm', 'im', 'webreq', 'system', 'capabilities', 'skills']) {
        await nav(route, language, width, height);
        await waitFor("[...document.querySelectorAll('.workspace-content .page-shell,.workspace-content .web-chat')].some(e=>e.getClientRects().length&&!e.closest('[hidden]'))");
        if (width >= 1024) {
          const collapsed = await evaluate("document.querySelector('.app-sidebar').classList.contains('lg:w-16')");
          if (collapsed !== compact) {
            await evaluate("document.querySelector('.app-sidebar > div > button').click()");
            await sleep(100);
          }
        }
        const bounds = await evaluate(`(() => {
          const main = document.querySelector('.app-workspace');
          const content = main.querySelector('.workspace-content');
          const panel = [...content.querySelectorAll('.page-shell,.web-chat')].find(e => e.getClientRects().length && !e.closest('[hidden]'));
          if (!panel) return null;
          const m = main.getBoundingClientRect(), p = panel.getBoundingClientRect();
          const gutter = parseFloat(getComputedStyle(content).paddingInlineStart);
          return { left: p.left - m.left, right: m.left + main.clientWidth - p.right, gutter, overflow: content.scrollWidth - content.clientWidth };
        })()`);
        assert.ok(bounds, `${language}/${route}/${width}: visible panel`);
        assert.ok(Math.abs(bounds.left - bounds.gutter) <= 2 && Math.abs(bounds.right - bounds.gutter) <= 2, JSON.stringify({language, route, width, compact, bounds}));
        assert.ok(bounds.overflow <= 1, JSON.stringify({language, route, width, compact, bounds}));
        if (route === 'webim') {
          const chat = await evaluate(`(() => {
            const timeline = document.querySelector('.chat-message-column');
            const composer = document.querySelector('.web-chat .chat-column.relative');
            const t = timeline.getBoundingClientRect(), c = composer.getBoundingClientRect();
            const style = getComputedStyle(composer);
            return { left: t.left - c.left - parseFloat(style.paddingLeft), right: c.right - parseFloat(style.paddingRight) - t.right };
          })()`);
          assert.ok(Math.abs(chat.left) <= 8 && Math.abs(chat.right) <= 8, JSON.stringify({language, width, compact, chat}));
        }
        report.push({ check: `Shared workspace ${language}/${route}/${width}/${compact ? 'compact' : 'expanded'}`, result: 'PASS' });
      }
    }
  }
  // Restore expanded navigation for the README preview.
  await nav('webim', 'en', 1440, 960);
  if (await evaluate("document.querySelector('.app-sidebar').classList.contains('lg:w-16')")) {
    await evaluate("document.querySelector('.app-sidebar > div > button').click()");
    await sleep(100);
  }
  await waitFor("document.body.innerText.includes('This is a demo conversation')");
  const chatBounds = async () =>
    evaluate(`(() => {
    const items = [...document.querySelectorAll('article[data-role], main header button')];
    return items.filter(e => e.getClientRects().length).map(e => {
      const {x, right, width} = e.getBoundingClientRect();
      return {x, right, width};
    });
  })()`);
  for (const rect of await chatBounds()) assert.ok(rect.x >= 0 && rect.right <= 1440);
  await send('Page.captureScreenshot', { format: 'png', captureBeyondViewport: false }).then((s) =>
    writeFile(join(SHOTS, 'web-ui-en.png'), Buffer.from(s.data, 'base64')),
  );
  await nav('webim', 'ru', 1440, 960);
  await waitFor("document.body.innerText.includes('Это демонстрационный диалог')");
  for (const rect of await chatBounds()) assert.ok(rect.x >= 0 && rect.right <= 1440);
  await send('Page.captureScreenshot', { format: 'png', captureBeyondViewport: false }).then((s) =>
    writeFile(join(SHOTS, 'web-ui-ru.png'), Buffer.from(s.data, 'base64')),
  );
  assert.equal(exceptions.length, 0, JSON.stringify(exceptions));
  report.push({ check: 'Browser Runtime exceptions', result: 'PASS', count: 0 });
  await writeFile(
    OUT + '/report.json',
    JSON.stringify(
      {
        browser: (await waitHttp(DEBUG + '/json/version')).Browser,
        report,
        postBodies,
        requests: requests.length,
      },
      null,
      2,
    ),
  );
  console.log(
    JSON.stringify(
      {
        checks: report.length,
        report: OUT + '/report.json',
        screenshots: [join(SHOTS, 'web-ui-en.png'), join(SHOTS, 'web-ui-ru.png')],
      },
      null,
      2,
    ),
  );
} finally {
  ws.close();
  browser.kill('SIGKILL');
  for (const s of sockets) s.destroy();
  server.close();
  await rm(profile, { recursive: true, force: true });
}
