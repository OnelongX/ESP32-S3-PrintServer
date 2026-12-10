import test from 'node:test';
import assert from 'node:assert/strict';
import { diagnose } from './diagnose.js';

const report = (over = {}) => ({
  printer: { vid: 0x04a9, pid: 0x176d, driver: '', ...(over.printer || {}) },
  diagnostics: { claimed: true, events: [], ...(over.diagnostics || {}) },
});

test('a read_image failure is diagnosed as the known scan USB fault', () => {
  const d = diagnose(report({ diagnostics: { events: [{ kind: 'scan_failed', a: -1, b: 136, label: 'read_image' }] } }));
  assert.equal(d.id, 'scan-read-image');
  assert.equal(d.severity, 'high');
  assert.ok(d.steps.length >= 2);
});

test('a StartJob failure gets its own advice', () => {
  assert.equal(diagnose(report({ diagnostics: { events: [{ kind: 'scan_failed', label: 'StartJob' }] } })).id, 'scan-startjob');
});

test('USB transfer errors and flapping are recognized', () => {
  assert.equal(diagnose(report({ diagnostics: { events: [{ kind: 'transfer', a: 136, b: 1 }] } })).id, 'usb-transfer-error');
  const flapping = report({ diagnostics: { events: [
    { kind: 'attach' }, { kind: 'detach' }, { kind: 'attach' }, { kind: 'detach' }, { kind: 'attach' },
  ] } });
  assert.equal(diagnose(flapping).id, 'usb-flapping');
});

test('a printer with no driver is flagged for the catalog', () => {
  assert.equal(diagnose(report()).id, 'unsupported-model');
});

test('a claimed, matched, quiet device is ok', () => {
  const d = diagnose(report({ printer: { driver: 'canon-mg2500' } }));
  assert.equal(d.id, 'ok');
  assert.equal(d.severity, 'ok');
});

test('a detached, unclaimed device is diagnosed', () => {
  const d = diagnose(report({ diagnostics: { claimed: false, events: [{ kind: 'attach' }, { kind: 'detach' }] } }));
  assert.equal(d.id, 'usb-detached');
});
