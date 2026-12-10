import test from 'node:test';
import assert from 'node:assert/strict';
import {identityFor, driverSpecs} from './driver-check.js';
import {matchDrivers, registryRows} from './driver-registry.js';

const report = (changes = {}) => {
  const printer = {
    vid: 0x04a9, pid: 0x183b, mfg: 'Canon', mdl: 'G3010 series',
    cmd: 'IVEC', driver: '', ...changes,
  };
  printer.identity = identityFor(printer);
  return {
    cupsFallback: true,
    printer,
    diagnostics: {claimed: true, vid: printer.vid, pid: printer.pid, driver: printer.driver},
  };
};

const ref = id => ({
  signature: driverSpecs[id].signature,
  ppdSha256: 'a'.repeat(64),
  outputSha256: 'b'.repeat(64),
});

test('registry has stable tier labels and exact reviewed entries', () => {
  const rows = registryRows();
  assert.deepEqual(rows.map(r => r.id), ['canon-g3010-ivec', 'hp-laserjet-m125-m126', 'brother-mfc7470d']);
  assert.equal(rows[0].tierName, 'vendor');
  assert.equal(rows[2].tierName, 'open-source');
});

test('reviewed exact match is usable only with a matching reference', () => {
  const routed = matchDrivers(report(), {'canon-g3010-ivec': ref('canon-g3010-ivec')});
  assert.equal(routed[0].id, 'canon-g3010-ivec');
  assert.equal(routed[0].usable, true);
  assert.equal(routed[0].reference, true);
  assert.equal(matchDrivers(report(), {})[0].usable, false);
});

test('Brother candidate is recorded but never usable without review', () => {
  const p = {vid: 0x04f9, pid: 0x0271, mfg: 'Brother', mdl: 'MFC-7470D', cmd: 'PJL,PCL,PCLXL', driver: ''};
  const r = report(p);
  const hits = matchDrivers(r, {'brother-mfc7470d': ref('brother-mfc7470d')});
  assert.equal(hits[0].id, 'brother-mfc7470d');
  assert.equal(hits[0].status, 'candidate');
  assert.equal(hits[0].usable, false);
  assert.equal(hits[0].tier, 2);
});

test('inconsistent or missing identity produces no route', () => {
  assert.deepEqual(matchDrivers(null), []);
  const r = report();
  r.printer.identity = '0'.repeat(64);
  assert.deepEqual(matchDrivers(r, {'canon-g3010-ivec': ref('canon-g3010-ivec')}), []);
  const conflict = report({mfg: 'Other'});
  assert.deepEqual(matchDrivers(conflict, {'canon-g3010-ivec': ref('canon-g3010-ivec')}), []);
});
