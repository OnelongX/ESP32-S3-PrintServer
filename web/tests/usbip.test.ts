import assert from 'node:assert/strict';
import test from 'node:test';
import { parseUsbIpStatus, usbIpAddress, usbIpExclusive } from '../src/lib/usbip.ts';

const ready = { state: 'ready', listening: true, port: 3240, busid: '1-1' };
test('USB/IP state preserves a validated service report and rejects stale-schema or inconsistent fields', () => {
  assert.deepEqual(parseUsbIpStatus(ready), ready);
  const failed = { ...ready, state: 'start_failed', listening: false };
  assert.deepEqual(parseUsbIpStatus(failed), failed);
  for (const data of [undefined, null, 'ready', {}, { ...ready, state: 'future' },
    { ...ready, listening: false }, { ...ready, state: 'disabled' }, { ...ready, port: 0 },
    { ...ready, port: 65536 }, { ...ready, port: '3240' }, { ...ready, busid: '1-1; exit' }]) {
    assert.equal(parseUsbIpStatus(data), null);
  }
});

test('USB/IP connection commands use only a usable literal IPv4', () => {
  assert.equal(usbIpAddress('192.168.3.151'), '192.168.3.151');
  for (const ip of [undefined, '', '0.0.0.0', '127.0.0.1', '224.1.2.3', '192.168.1.256',
    '192.168.001.1', '192.168.1.1:3240', '192.168.1.1 ', 'printer.local']) assert.equal(usbIpAddress(ip), null);
});

test('USB/IP optional diagnostics preserve current state and ignore unknown details', () => {
  const live = { ...ready, discovery: true, lastError: 'tcp_write_timeout', lastDenied: 'allowlist' };
  assert.deepEqual(parseUsbIpStatus(live), live);
  assert.deepEqual(parseUsbIpStatus({ ...ready, discovery: 'yes', lastError: 'future', lastDenied: {} }), ready);
  const disabled = { ...ready, listening: false, state: 'disabled' };
  assert.deepEqual(parseUsbIpStatus({ ...disabled, discovery: true }), { ...disabled, discovery: false });
});

test('USB/IP accepts the port-reset and local-handback diagnostics', () => {
  for (const lastError of ['port_reset', 'local_handback']) {
    const live = { ...ready, lastError };
    assert.deepEqual(parseUsbIpStatus(live), live);
  }
});

test('automatic sharing keeps local operations admitted while legacy exclusive firmware stays guarded', () => {
  for (const state of ['ready', 'waiting', 'attached', 'restoring']) {
    const status = parseUsbIpStatus({ ...ready, state, enabled: true, automatic: true });
    assert.ok(status);
    assert.equal(usbIpExclusive(status), false);
  }
  assert.equal(usbIpExclusive(parseUsbIpStatus(ready)), true);
  assert.equal(usbIpExclusive(null), false);
  const disabled = {...ready, listening:false, state:'disabled', enabled:false, automatic:true};
  assert.deepEqual(parseUsbIpStatus(disabled), disabled);
  const zeroUsb = {...ready, listening:false, state:'disabled', supported:false, enabled:false, automatic:false};
  assert.deepEqual(parseUsbIpStatus(zeroUsb), zeroUsb);
});
