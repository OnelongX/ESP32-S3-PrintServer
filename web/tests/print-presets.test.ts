import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  loadPresets,
  MAX_NAME,
  MAX_PRESETS,
  parsePresets,
  PRESET_STORAGE_KEY,
  removePreset,
  sanitizeName,
  storePresets,
  upsertPreset,
  type PrintPreset,
  type PresetStorage,
} from '../src/lib/print-presets.ts';

const preset = (name: string, over: Partial<PrintPreset> = {}): PrintPreset => ({
  name,
  paper: 'a4',
  fit: 'fit',
  orientation: 'auto',
  gray: false,
  dpi: 600,
  ...over,
});

function fakeStorage(value: string | null = null): PresetStorage & { value: string | null } {
  return {
    value,
    getItem() {
      return this.value;
    },
    setItem(_key: string, next: string) {
      this.value = next;
    },
  };
}

test('names are trimmed, collapsed and capped', () => {
  assert.equal(sanitizeName('  作业   双面  '), '作业 双面');
  assert.equal(sanitizeName('x'.repeat(100)).length, MAX_NAME);
  assert.equal(sanitizeName('   '), '');
});

test('parsing rejects junk and fills defaults', () => {
  assert.deepEqual(parsePresets(null), []);
  assert.deepEqual(parsePresets('not json'), []);
  assert.deepEqual(parsePresets('{"a":1}'), []);

  const list = parsePresets(JSON.stringify([
    { name: ' 作业 ', paper: 'letter', fit: 'fill', orientation: 'landscape', gray: true, dpi: 300 },
    { name: '', paper: 'a4' },
    { name: '默认', paper: 'a5', fit: 'weird', orientation: 'sideways', gray: 'yes', dpi: 1200 },
  ]));
  assert.equal(list.length, 2);
  assert.deepEqual(list[0], {
    name: '作业', paper: 'letter', fit: 'fill', orientation: 'landscape', gray: true, dpi: 300,
  });
  assert.deepEqual(list[1], {
    name: '默认', paper: 'a4', fit: 'fit', orientation: 'auto', gray: false, dpi: 600,
  });
});

test('upsert replaces by name and moves the newest to the front', () => {
  let list = [preset('A'), preset('B')];
  list = upsertPreset(list, preset('A', { gray: true }));
  assert.deepEqual(list.map((p) => p.name), ['A', 'B']);
  assert.equal(list[0].gray, true);

  list = upsertPreset(list, preset('C'));
  assert.deepEqual(list.map((p) => p.name), ['C', 'A', 'B']);
  assert.equal(list.length, 3);
});

test('the list is capped and the oldest entries drop off', () => {
  let list: PrintPreset[] = [];
  for (let i = 0; i < MAX_PRESETS + 3; i++) list = upsertPreset(list, preset(`p${i}`));
  assert.equal(list.length, MAX_PRESETS);
  assert.equal(list[0].name, `p${MAX_PRESETS + 2}`);
  assert.equal(list.some((p) => p.name === 'p0'), false);
});

test('removing a preset keeps the rest', () => {
  const list = removePreset([preset('A'), preset('B')], 'A');
  assert.deepEqual(list.map((p) => p.name), ['B']);
});

test('storage round-trips through the preset key', () => {
  const store = fakeStorage();
  storePresets([preset('作业'), preset('照片', { paper: 'letter', gray: false })], store);
  const saved = loadPresets(store);
  assert.deepEqual(saved.map((p) => p.name), ['作业', '照片']);
  assert.equal(saved[1].paper, 'letter');

  const key = fakeStorage();
  const original = key.getItem;
  key.getItem = (k: string) => {
    assert.equal(k, PRESET_STORAGE_KEY);
    return original.call(key, k);
  };
  loadPresets(key);
});

test('a broken store does not throw', () => {
  const exploding: PresetStorage = {
    getItem() {
      throw new Error('denied');
    },
    setItem() {
      throw new Error('denied');
    },
  };
  assert.deepEqual(loadPresets(exploding), []);
  assert.doesNotThrow(() => storePresets([preset('A')], exploding));
  assert.doesNotThrow(() => loadPresets());
  assert.doesNotThrow(() => storePresets([]));
});
