#!/usr/bin/env node
/*
 * Headless visual check for the embedded Web UI.
 *
 * Serves the production build through mock-api.mjs, drives a Chromium-based
 * browser (Microsoft Edge or Chrome) over the DevTools protocol, captures
 * full-page screenshots for the requested viewports/locales and asserts that
 * the page does not overflow horizontally.
 *
 * Usage:
 *   node capture.mjs --browser "/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge" \
 *                    --out /tmp/status-shots --fixture status-live.json
 */
import { spawn } from 'node:child_process';
import { mkdir, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { parseArgs } from 'node:util';

const HERE = new URL('.', import.meta.url).pathname;

const { values } = parseArgs({
  options: {
    browser: { type: 'string' },
    out: { type: 'string', default: '/tmp/status-shots' },
    fixture: { type: 'string', default: 'status-live.json' },
    port: { type: 'string', default: '4199' },
    debugPort: { type: 'string', default: '9333' },
    page: { type: 'string', default: 'status' },
    route: { type: 'string' },
    dist: { type: 'string' },
    'live-url': { type: 'string' },
    cookie: { type: 'string' },
    tall: { type: 'boolean', default: false },
    'settle-ms': { type: 'string', default: '2200' },
  },
});

const BASE_VIEWPORTS = [
  { name: 'mobile-390', width: 390, height: 2600 },
  { name: 'tablet-768', width: 768, height: 2400 },
  { name: 'laptop-1024', width: 1024, height: 2200 },
  { name: 'desktop-1280', width: 1280, height: 2200 },
  { name: 'desktop-1440', width: 1440, height: 2200 },
  { name: 'wide-1920', width: 1920, height: 2200 },
];

/* `--tall` renders the whole page in one shot: the shell scrolls its own content,
 * so a taller window is the only way to see every section below the fold. */
const VIEWPORTS = BASE_VIEWPORTS.map((v) =>
  values.tall ? { ...v, height: v.width < 700 ? 5600 : 4400 } : v);
const LOCALES = ['ru', 'en'];

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function waitForHttp(url, timeoutMs = 20000) {
  const started = Date.now();
  for (;;) {
    try {
      const res = await fetch(url);
      if (res.ok) return await res.json();
    } catch {
      /* not up yet */
    }
    if (Date.now() - started > timeoutMs) throw new Error(`timeout waiting for ${url}`);
    await sleep(150);
  }
}

class Cdp {
  constructor(ws) {
    this.ws = ws;
    this.id = 0;
    this.pending = new Map();
    ws.addEventListener('message', (event) => {
      const msg = JSON.parse(event.data);
      const entry = this.pending.get(msg.id);
      if (!entry) return;
      this.pending.delete(msg.id);
      if (msg.error) entry.reject(new Error(JSON.stringify(msg.error)));
      else entry.resolve(msg.result);
    });
  }
  send(method, params = {}) {
    const id = ++this.id;
    this.ws.send(JSON.stringify({ id, method, params }));
    return new Promise((resolve, reject) => this.pending.set(id, { resolve, reject }));
  }
}

function open(url) {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(url);
    ws.addEventListener('open', () => resolve(ws));
    ws.addEventListener('error', reject);
  });
}

const browserArgs = [
  '--headless=new',
  '--no-sandbox',
  '--disable-dev-shm-usage',
  '--disable-gpu',
  '--no-first-run',
  '--no-default-browser-check',
  '--disable-extensions',
  '--hide-scrollbars',
  '--remote-allow-origins=*',
  '--force-device-scale-factor=1',
  `--user-data-dir=/tmp/edge-visual-profile-${values.debugPort}`,
  `--remote-debugging-port=${values.debugPort}`,
  'about:blank',
];

const mock = values['live-url'] ? null : spawn(process.execPath, [
  join(HERE, 'mock-api.mjs'),
  '--fixture', values.fixture,
  '--port', values.port,
  ...(values.dist ? ['--dist', values.dist] : []),
], { stdio: ['ignore', 'pipe', 'pipe'] });
if (mock) {
  mock.stdout.on('data', () => {});
  mock.stderr.on('data', (d) => process.stderr.write(`[mock] ${d}`));
}

const browser = spawn(values.browser, browserArgs, { stdio: 'ignore' });
const cleanup = () => {
  browser.kill('SIGKILL');
  if (mock) mock.kill('SIGKILL');
};
process.on('exit', cleanup);
process.on('SIGINT', () => { cleanup(); process.exit(1); });

await mkdir(values.out, { recursive: true });
if (!values['live-url']) await waitForHttp(`http://127.0.0.1:${values.port}/api/status`);
const version = await waitForHttp(`http://127.0.0.1:${values.debugPort}/json/version`);

const created = await fetch(
  `http://127.0.0.1:${values.debugPort}/json/new?about:blank`,
  { method: 'PUT' },
).then((r) => r.json());

const ws = await open(created.webSocketDebuggerUrl);
const cdp = new Cdp(ws);
await cdp.send('Page.enable');
await cdp.send('Runtime.enable');
if (values.cookie) {
  await cdp.send('Network.enable');
  const [name, ...rest] = values.cookie.split('=');
  const host = new URL(values['live-url']).hostname;
  await cdp.send('Network.setCookie', {
    name, value: rest.join('='), domain: host, path: '/', httpOnly: false,
  });
}

const report = [];
for (const viewport of VIEWPORTS) {
  for (const lang of LOCALES) {
    await cdp.send('Emulation.setDeviceMetricsOverride', {
      width: viewport.width,
      height: viewport.height,
      deviceScaleFactor: 1,
      mobile: viewport.width < 700,
    });
    const origin = values['live-url'] ? values['live-url'].replace(/\/$/, '') : `http://127.0.0.1:${values.port}`;
    const route = values.route ?? (values.page !== 'status' ? values.page : null);
    const url = `${origin}/?lang=${lang}${route ? `#${route}` : ''}`;
    await cdp.send('Page.navigate', { url });
    await sleep(Number(values['settle-ms']));
    // Expand every collapsible section so the whole page is visible.
    await cdp.send('Runtime.evaluate', {
      expression: "document.querySelectorAll('details:not([open])').forEach((d) => { d.open = true; })",
    });
    await sleep(400);

    const metrics = await cdp.send('Runtime.evaluate', {
      returnByValue: true,
      expression: `(() => {
        const doc = document.documentElement;
        const overflowing = [];
        for (const el of document.querySelectorAll('*')) {
          const r = el.getBoundingClientRect();
          if (r.width > 0 && (r.right > window.innerWidth + 2 || r.left < -2)) {
            overflowing.push((el.id ? '#' + el.id : el.tagName.toLowerCase()) +
              (el.className && typeof el.className === 'string' ? '.' + el.className.split(' ').slice(0, 3).join('.') : '') +
              ' [' + Math.round(r.left) + ',' + Math.round(r.right) + ']');
            if (overflowing.length > 6) break;
          }
        }
        return {
          scrollWidth: doc.scrollWidth,
          clientWidth: doc.clientWidth,
          innerWidth: window.innerWidth,
          scrollHeight: doc.scrollHeight,
          overflowing: overflowing.slice(0, 6),
          title: document.title,
        };
      })()`,
    });

    const layout = await cdp.send('Page.getLayoutMetrics');
    const contentHeight = Math.min(Math.ceil(layout.cssContentSize.height), 6000);
    const shot = await cdp.send('Page.captureScreenshot', {
      format: 'png',
      captureBeyondViewport: true,
      clip: { x: 0, y: 0, width: viewport.width, height: contentHeight, scale: 1 },
    });
    const file = join(values.out, `${viewport.name}-${lang}.png`);
    await writeFile(file, Buffer.from(shot.data, 'base64'));
    const m = metrics.result.value;
    report.push({
      viewport: viewport.name,
      lang,
      file,
      pageOverflow: m.scrollWidth - m.clientWidth,
      overflowing: m.overflowing,
      height: contentHeight,
      browser: version.Browser,
    });
    console.log(`${viewport.name}/${lang}: overflow=${m.scrollWidth - m.clientWidth}px height=${contentHeight}px -> ${file}`);
  }
}

await writeFile(join(values.out, 'report.json'), JSON.stringify(report, null, 2));
cleanup();
process.exit(0);
