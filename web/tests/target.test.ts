import { test } from 'node:test';
import assert from 'node:assert/strict';
import { driverLabel, printerFwMessage, printerFwSelection, uploadPrinterFw, validateNetScanTarget, validateNetTarget, type PrinterFwStatus } from '../src/lib/target.ts';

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


const fw: PrinterFwStatus = {
  supported: true, stored: false, vid: 0, pid: 0, name: '', size: 0, crc32: '00000000',
  usb_needs_fw: true, last_upload: 'idle', last_error: '',
  models: [{pid: 0x2b17, name: 'LaserJet 1020'}, {pid: 0x4117, name: 'LaserJet 1018'}],
};

test('cold-start firmware selection locks to the detected model and never defaults to any printer', () => {
  assert.equal(printerFwSelection(fw, 0), 0);
  assert.equal(printerFwSelection(fw, 0x4117), 0x4117);
  assert.equal(printerFwSelection(fw, 1), 0);
  assert.equal(printerFwSelection({...fw, usb_connected: true, usb_pid: 0x2b17}, 0x4117), 0x2b17);
  assert.equal(printerFwSelection({...fw, usb_connected: true, usb_pid: 0}, 0x2b17), 0);
  assert.equal(printerFwSelection({...fw, supported: false, usb_pid: 0x2b17}, 0x2b17), 0);
  assert.equal(printerFwSelection({...fw, models: undefined}, 0x2b17), 0);
});

test('cold-start status distinguishes transferred from confirmed ready', () => {
  assert.match(printerFwMessage({...fw, last_upload: 'verifying'}), /正在确认/);
  assert.match(printerFwMessage({...fw, last_upload: 'unconfirmed'}), /未确认/);
  assert.match(printerFwMessage({...fw, last_upload: 'failed', last_error: 'wrong_model'}), /不匹配/);
  assert.match(printerFwMessage({...fw, last_upload: 'ok'}), /已确认就绪/);
});

test('cold-start upload refuses missing, zero and malformed model binding before fetching', async () => {
  const file = new File(['test'], 'test.dl');
  await assert.rejects(uploadPrinterFw(file, 0), /请选择/);
  await assert.rejects(uploadPrinterFw(file, 0x10000), /请选择/);
  await assert.rejects(uploadPrinterFw(file, 3.4), /请选择/);
});
