#!/usr/bin/env node
// Host regression for saved IDs that are unavailable in the current firmware.
// Run from frontend_source: node tools/visual-check/selection-contract.mjs
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import vm from 'node:vm';
import ts from 'typescript';

async function loadFunctions(page, names) {
  const file = new URL(`../../src/pages/${page}`, import.meta.url);
  const source = ts.createSourceFile(
    file.pathname,
    await readFile(file, 'utf8'),
    ts.ScriptTarget.Latest,
    true,
    ts.ScriptKind.TSX,
  );
  const definitions = names.map((name) => {
    const node = source.statements.find(
      (statement) => ts.isFunctionDeclaration(statement) && statement.name?.text === name,
    );
    assert.ok(node, `Production function ${name} is missing`);
    return node.getText(source);
  });
  const code = ts.transpileModule(`const SENTINEL_NONE = '__none__';\n${definitions.join('\n')}`, {
    compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.CommonJS },
  }).outputText;
  const context = vm.createContext({});
  vm.runInContext(code, context);
  return Object.fromEntries(names.map((name) => [name, context[name]]));
}

const lua = await loadFunctions('SkillsPage.tsx', ['parseModules', 'serializeModules']);
const capability = await loadFunctions('CapabilitiesPage.tsx', [
  'parseSelection',
  'serializeSelection',
]);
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
const modules = ids.map((module_id) => ({ module_id }));
const unavailable = ['adc', 'gpio', 'i2c', 'ledc', 'mcpwm', 'pcnt', 'rmt', 'touch'];
const before = [...unavailable, ...ids.slice(0, 6)];
const selected = [...before, ids[6]];

assert.deepEqual([...lua.parseModules('', modules, true)], ids);
assert.deepEqual([...lua.parseModules('__none__', modules, true)], []);
assert.deepEqual([...lua.parseModules(before.join(','), modules, true)], before);
assert.equal(lua.serializeModules(ids, modules), '');
assert.equal(lua.serializeModules([], modules), '__none__');
assert.equal(selected.length, modules.length);
assert.equal(
  lua.serializeModules(selected, modules),
  selected.join(','),
  'Equal counts must not turn a mixed known/unknown selection into default-all',
);
assert.equal(
  lua.serializeModules([...ids, 'old_module'], modules),
  [...ids, 'old_module'].join(','),
);
const onlyUnknown = ids.map((_, i) => `old_${i}`);
assert.equal(lua.serializeModules(onlyUnknown, modules), onlyUnknown.join(','));

const groups = [
  { group_id: 'cap_lua', default_llm_visible: true },
  { group_id: 'cap_system', default_llm_visible: true },
  { group_id: 'cap_im_platform', default_llm_visible: false },
];
const groupIds = groups.map((group) => group.group_id);
const mixedGroups = ['old_a', 'old_b', 'cap_lua'];
const defaults = (group) => group.default_llm_visible;
assert.deepEqual([...capability.parseSelection('', groups, true)], groupIds);
assert.deepEqual([...capability.parseSelection('__none__', groups, true)], []);
assert.deepEqual([...capability.parseSelection(mixedGroups.join(','), groups, false)], mixedGroups);
assert.equal(capability.serializeSelection(groupIds, groups, 'all'), '');
assert.equal(capability.serializeSelection([], groups, 'all'), '__none__');
assert.equal(capability.serializeSelection(mixedGroups, groups, 'all'), mixedGroups.join(','));
assert.equal(
  capability.serializeSelection(['cap_lua', 'cap_system'], groups, 'default', defaults),
  '',
);
assert.equal(
  capability.serializeSelection(['old_a', 'cap_lua'], groups, 'default', defaults),
  'old_a,cap_lua',
);

console.log(
  'PASS: production Lua/capability selection preserves unknown IDs without enabling default-all',
);
