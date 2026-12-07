#!/usr/bin/env node
/*
 * Static server for the built Web UI plus mock `/api/*` responses.
 *
 * Purpose: reproducible visual checks of the System Status page without a
 * device. Serves `dist/` and answers the handful of endpoints the shell needs.
 *
 * Usage:
 *   node mock-api.mjs --fixture status-live.json --port 4173
 *   (then open http://127.0.0.1:4173/?lang=ru)
 */
import { createServer } from 'node:http';
import { readFile, stat } from 'node:fs/promises';
import { extname, join, resolve } from 'node:path';
import { parseArgs } from 'node:util';

const HERE = new URL('.', import.meta.url).pathname;
const DEFAULT_DIST = resolve(HERE, '..', '..', 'dist');
const FIXTURES = resolve(HERE, 'fixtures');

const { values } = parseArgs({
  options: {
    port: { type: 'string', default: '4173' },
    fixture: { type: 'string', default: 'status-live.json' },
    dist: { type: 'string', default: DEFAULT_DIST },
  },
});

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.woff2': 'font/woff2',
  '.json': 'application/json; charset=utf-8',
  '.gz': 'application/gzip',
};

const DIST = resolve(values.dist);
const status = JSON.parse(await readFile(join(FIXTURES, values.fixture), 'utf8'));

const routes = new Map([
  ['/api/auth/status', { configured: true, authenticated: true }],
  ['/api/status', status],
  ['/api/capabilities', { groups: [] }],
  ['/api/config', {}],
  ['/api/lua-modules', { modules: [] }],
  ['/api/im', {}],
  ['/api/skills', { skills: [] }],
  ['/api/files', { entries: [] }],
  ['/api/llm/models', { models: [] }],
]);

const server = createServer(async (req, res) => {
  const url = new URL(req.url ?? '/', 'http://127.0.0.1');
  const api = routes.get(url.pathname);
  if (api !== undefined) {
    const body = JSON.stringify(api);
    res.writeHead(200, {
      'content-type': 'application/json; charset=utf-8',
      'cache-control': 'no-store',
      'content-length': Buffer.byteLength(body),
    });
    res.end(body);
    return;
  }
  if (url.pathname.startsWith('/api/')) {
    res.writeHead(404, { 'content-type': 'application/json' });
    res.end('{"error":"not mocked"}');
    return;
  }
  let file = join(DIST, url.pathname === '/' ? 'index.html' : url.pathname);
  try {
    const info = await stat(file);
    if (info.isDirectory()) file = join(file, 'index.html');
    const data = await readFile(file);
    res.writeHead(200, {
      'content-type': MIME[extname(file)] ?? 'application/octet-stream',
      'content-length': data.length,
    });
    res.end(data);
  } catch {
    if (url.pathname === '/' || url.pathname.endsWith('.html') || !extname(url.pathname)) {
      const html = await readFile(join(DIST, 'index.html'));
      res.writeHead(200, { 'content-type': MIME['.html'], 'content-length': html.length });
      res.end(html);
      return;
    }
    res.writeHead(404);
    res.end();
  }
});

server.listen(Number(values.port), '127.0.0.1', () => {
  console.log(`mock api on http://127.0.0.1:${values.port} (fixture ${values.fixture})`);
});
