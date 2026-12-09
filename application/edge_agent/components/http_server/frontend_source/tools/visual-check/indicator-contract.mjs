#!/usr/bin/env node
// From frontend_source after installing dependencies: node tools/visual-check/indicator-contract.mjs
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import vm from 'node:vm';
import ts from 'typescript';

const source = await readFile(new URL('../../src/utils/indicator.ts', import.meta.url), 'utf8');
const code = ts.transpileModule(source, {
  compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.CommonJS },
}).outputText;
const module = { exports: {} };
vm.runInNewContext(code, { exports: module.exports, module });
const { decodeIndicator, encodeIndicator, indicatorDefault, INDICATOR_DEFAULT, INDICATOR_PHASES } = module.exports;
const config = indicatorDefault();
const comparable = (value) => JSON.parse(JSON.stringify(value));
assert.equal(encodeIndicator(config), INDICATOR_DEFAULT);
assert.equal(config.mode, 'off');
assert.equal(config.brightness, 10);
assert.equal(config.palette.idle, '#22c55e');
for (let i = 0; i < INDICATOR_DEFAULT.length; ++i) {
  assert.equal(decodeIndicator(INDICATOR_DEFAULT.slice(0, i)), null);
}
for (const value of ['', '2' + INDICATOR_DEFAULT.slice(1), INDICATOR_DEFAULT + ',',
  ...['101', '-1', '1.0', '1000'].map(n => INDICATOR_DEFAULT.replace(',10,', ',' + n + ',')),
  INDICATOR_DEFAULT.replace('22c55e', '12345g')]) {
  assert.equal(decodeIndicator(value), null);
}
for (const mode of ['off', 'auto', 'manual']) {
  for (const brightness of [0, 1, 10, 50, 100]) {
    const next = { ...config, mode, brightness, manual: '#abcdef',
      palette: Object.fromEntries(INDICATOR_PHASES.map((phase, i) => [phase, '#' + String(i).repeat(6)])) };
    assert.deepEqual(comparable(decodeIndicator(encodeIndicator(next))), comparable(next));
  }
}
assert.throws(() => encodeIndicator({ ...config, brightness: 101 }));
console.log('PASS: production indicator codec; defaults, truncations, malformed fields, 15 mode/brightness round trips');
