#!/usr/bin/env node
// Host regression: execute the actual partition presentation helpers without
// mounting the Solid app or contacting a board. Run from frontend_source:
// node tools/visual-check/storage-contract.mjs
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import vm from 'node:vm';
import ts from 'typescript';

const file = new URL('../../src/components/status/StorageSection.tsx', import.meta.url);
const source = ts.createSourceFile(file.pathname, await readFile(file, 'utf8'), ts.ScriptTarget.Latest, true, ts.ScriptKind.TSX);
const names = ['partitionPercent', 'partitionFree', 'partitionLevel', 'partitionRole', 'partitionState', 'partitionUsedText', 'partitionFreeText'];
const definitions = names.map(name => {
  const node = source.statements.find(s => ts.isFunctionDeclaration(s) && s.name?.text === name);
  assert.ok(node, `Missing production helper ${name}`);
  return node.getText(source);
});
// Isolate presentation semantics from locale-specific number rendering.
const context = vm.createContext({
  percentOf: (used, total) => Number.isFinite(used) && Number.isFinite(total) && total > 0 ? Math.min(100, Math.max(0, used / total * 100)) : null,
  difference: (a, b) => Number.isFinite(a) && Number.isFinite(b) ? Math.max(0, a - b) : null,
  percentLevel: value => Number.isFinite(value) ? value >= 92 ? 'critical' : value >= 80 ? 'warning' : 'ok' : null,
  levelLabel: value => value,
  levelTone: value => ({ ok: 'good', warning: 'warn', critical: 'bad' })[value],
  tr: key => key,
  tf: (key, vars) => `${key}:${vars.count}`,
  formatCount: value => String(value),
  formatBytes: value => `${value} B`,
});
const compiled = ts.transpileModule(definitions.join('\n'), { compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.CommonJS }, reportDiagnostics: true });
assert.equal(compiled.diagnostics?.length ?? 0, 0);
vm.runInContext(compiled.outputText, context);
const { partitionPercent: percent, partitionFree: free, partitionRole: role, partitionState: state, partitionUsedText: usedText, partitionFreeText: freeText } = context;
const nvs = { label: 'nvs', size_bytes: 24576, nvs: { used_entries: 400, available_entries: 100, total_entries: 630 } };
assert.equal(percent(nvs), 400 / 630 * 100);
assert.equal(free(nvs), null);
assert.equal(usedText(nvs), 'statusNvsEntryCount:400');
assert.equal(freeText(nvs), 'statusNvsEntryCount:100');
assert.equal(freeText({ ...nvs, nvs: { available_entries: 0 } }), 'statusNvsEntryCount:0');
assert.equal(percent({ ...nvs, nvs: {} }), null);
assert.equal(usedText({ ...nvs, nvs: {} }), null);
assert.equal(freeText({ ...nvs, nvs: {} }), null);
const data = { label: 'storage', size_bytes: 3000, used_bytes: 1000, free_bytes: 2000, used_percent: 33.3, volume_total_bytes: 2900, volume_free_bytes: 1900 };
assert.equal(percent(data), 1000 / 2900 * 100);
assert.equal(free(data), 1900);
assert.equal(percent({ label: 'storage', size_bytes: 3000, used_bytes: 1000, used_percent: 33.3 }), 33.3);
const system = { label: 'system', size_bytes: 2500, used_percent: 96, status: 'critical' };
assert.equal(role(system), 'read_only');
assert.equal(state(system, role(system)).tone, 'neutral');
for (const label of ['otadata', 'phy_init']) {
  assert.equal(role({ label }), 'reserved');
  assert.equal(state({ label }, 'reserved').tone, 'neutral');
}
const app = { label: 'ota_0', kind: 'app' };
assert.equal(role(app, 'ota_0'), 'active');
assert.equal(role(app, 'ota_1'), 'inactive_unchecked');
assert.equal(role({ ...app, active: false, image_verified: false }, 'ota_1'), 'inactive_unverified');
assert.equal(role({ ...app, active: false, image_verified: true }, 'ota_1'), 'inactive_verified');
assert.equal(role(app), 'unknown_app');
assert.equal(free(app), null);
assert.equal(percent(app), null);
assert.equal(state(app, 'unknown_app'), null);
console.log('PASS: partition roles, NVS entries and unknown values, FATFS usable capacity, legacy API compatibility');
