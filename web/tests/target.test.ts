import { test } from 'node:test';
import assert from 'node:assert/strict';
import { driverLabel, validateNetScanTarget, validateNetTarget } from '../src/lib/target.ts';

test('validateNetTarget accepts LAN IPs/hostnames and rejects unsafe targets', () => {
  assert.equal(validateNetTarget('192.168.1.50', 9100), null);
  assert.equal(validateNetTarget('brother-7360n.local', 9100), null);
  assert.equal(validateNetTarget('printer.internal', 631), null);

  assert.ok(validateNetTarget('', 9100));
  assert.ok(validateNetTarget('http://192.168.1.50', 9100));
  assert.ok(validateNetTarget('192.168.1.50:9100', 9100));
  assert.ok(validateNetTarget('localhost', 9100));
  assert.ok(validateNetTarget('127.0.0.1', 9100));
  assert.ok(validateNetTarget('0.0.0.0', 9100));
  assert.ok(validateNetTarget('224.0.0.1', 9100));
  assert.ok(validateNetTarget('192.168.1.50', 0));
  assert.ok(validateNetTarget('192.168.1.50', 70000));
});

test('driverLabel formats generic and known drivers', () => {
  assert.match(driverLabel('generic-pcl5e'), /PCL5e/);
  assert.match(driverLabel('generic-pclxl'), /PCL 6/);
  assert.match(driverLabel('generic-pclxl-color'), /PCL 6 Color/);
  assert.match(driverLabel('generic-ps'), /PostScript/);
  assert.match(driverLabel('generic-pclm'), /PCLm/);
  assert.match(driverLabel('generic-ipp-pwg'), /IPP.*PWG/);
  assert.match(driverLabel('generic-brlaser'), /Brother/);
  assert.match(driverLabel('epson-escpr'), /ESC\/P-R/);
  assert.match(driverLabel('generic-spl2'), /SPL2/);
  assert.match(driverLabel('hp-zjstream'), /1020|ZjStream/);
  assert.match(driverLabel('hp-zjstream-pro'), /P1102|ZjStream Pro/);
  assert.match(driverLabel('hp-xqx'), /P1005|XQX/);
  assert.match(driverLabel('canon-capt'), /LBP2900|CAPT/);
  assert.match(driverLabel('canon-capt-lbp3000'), /LBP3000/);
  assert.match(driverLabel('canon-capt-v3'), /LBP3010|CAPT v3/);
  assert.match(driverLabel('canon-capt-lbp6000'), /LBP6000/);
  assert.match(driverLabel('thermal-tspl'), /TSPL/);
  assert.match(driverLabel('thermal-zpl'), /ZPL/);
  assert.match(driverLabel('thermal-escpos-80'), /80mm.*ESC\/POS/);
  assert.match(driverLabel('thermal-escpos-58'), /58mm.*ESC\/POS/);
  assert.equal(driverLabel('custom-id', 'Custom Model'), 'Custom Model');
});

test('validateNetScanTarget checks eSCL host, port, and root path', () => {
  assert.equal(validateNetScanTarget('192.168.1.60', 80, '/eSCL'), null);
  assert.equal(validateNetScanTarget('scanner.local', 8080, '/eSCL/'), null);
  assert.ok(validateNetScanTarget('127.0.0.1', 80, '/eSCL'));
  assert.ok(validateNetScanTarget('192.168.1.60', 80, 'eSCL'));
  assert.ok(validateNetScanTarget('192.168.1.60', 80, '/eSCL/../admin'));
});
