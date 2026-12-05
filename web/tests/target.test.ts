import { test } from 'node:test';
import assert from 'node:assert/strict';
import { driverLabel, printerFwMessage, uploadPrinterFw, validateNetScanTarget, validateNetTarget } from '../src/lib/target.ts';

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


test('printer firmware upload rejects absent, wildcard and unreviewed targets before fetch', async () => {
  const original = globalThis.fetch;
  let calls = 0;
  globalThis.fetch = async () => { calls++; return new Response('{}'); };
  try {
    const file = new File(['not firmware'], 'sihp1020.dl');
    for (const pid of [undefined, 0, -1, 0x4817, 0x4917, 0x14117, NaN, 0x4117 + 0.5]) {
      await assert.rejects(() => uploadPrinterFw(file, pid as number), /型号/);
    }
    assert.equal(calls, 0);
  } finally { globalThis.fetch = original; }
});

test('printer firmware upload always binds the explicit target, never the filename', async () => {
  const original = globalThis.fetch;
  const urls: string[] = [];
  globalThis.fetch = async (url, init) => {
    urls.push(String(url));
    assert.equal(init?.method, 'POST');
    return new Response('{"stored":true}');
  };
  try {
    for (const pid of [0x4117, 0x2b17]) {
      await uploadPrinterFw(new File(['fixture'], 'untrusted-model-name.dl'), pid);
      assert.equal(new URL(urls.at(-1)!, 'http://test').searchParams.get('pid'), pid.toString(16));
    }
  } finally { globalThis.fetch = original; }
});


test('printer firmware errors describe why the slot is blocked or preserved', async () => {
  assert.match(printerFwMessage('legacy wildcard firmware blocked'), /未绑定型号.*禁止自动下发/);
  assert.match(printerFwMessage('firmware SHA-256 not reviewed for selected model'), /已核验版本.*禁止自动下发/);
  assert.match(printerFwMessage('firmware model not reviewed'), /尚未核验/);
  assert.match(printerFwMessage('USB attachment changed or no longer needs firmware'), /USB.*变化/);
  assert.match(printerFwMessage('invalid firmware slot'), /缓存.*无效/);
  assert.match(printerFwMessage('cannot spawn upload task'), /创建.*任务/);
  const original = globalThis.fetch;
  globalThis.fetch = async () => new Response('{"error":"incomplete or unreviewed firmware for selected model; old firmware preserved"}', { status: 400 });
  try {
    await assert.rejects(() => uploadPrinterFw(new File(['bad'], 'sihp1018.dl'), 0x4117), /原缓存未更改/);
  } finally { globalThis.fetch = original; }
});


test('automatic firmware controls use authenticated empty POST and never send a source URL', async () => {
  const api = await import('../src/lib/target.ts');
  assert.equal(typeof api.setPrinterFwAuto, 'function');
  assert.equal(typeof api.retryPrinterFw, 'function');
  const original = globalThis.fetch;
  const requests: string[] = [];
  globalThis.fetch = async (url, init) => {
    requests.push(String(url));
    assert.equal(init?.method, 'POST');
    assert.equal(init?.body, undefined);
    assert.ok(!String(url).includes('url='));
    return new Response('{"auto_enabled":true}');
  };
  try {
    await api.setPrinterFwAuto(true);
    await api.setPrinterFwAuto(false);
    await api.retryPrinterFw();
    assert.deepEqual(requests, ['/api/printer-fw/auto?enabled=1', '/api/printer-fw/auto?enabled=0', '/api/printer-fw/retry']);
    await assert.rejects(() => api.setPrinterFwAuto('yes' as unknown as boolean), /开关/);
    assert.equal(requests.length, 3);
  } finally { globalThis.fetch = original; }
});

test('online firmware failures explain safe fallback and consent persistence errors', async () => {
  assert.match(printerFwMessage('download incomplete'), /下载.*完整.*手动上传/);
  assert.match(printerFwMessage('download canceled'), /取消/);
  assert.match(printerFwMessage('download HTTP status rejected (redirects disabled)'), /下载源/);
  assert.match(printerFwMessage('automatic firmware setting save failed'), /保存.*失败/);
  const api = await import('../src/lib/target.ts');
  const original = globalThis.fetch;
  globalThis.fetch = async () => new Response('{"error":"automatic firmware setting save failed"}', { status: 500 });
  try { await assert.rejects(() => api.setPrinterFwAuto(true), /保存.*失败/); }
  finally { globalThis.fetch = original; }
});


test('firmware delivery status distinguishes cache acquisition from historical USB transmission', async () => {
  const api = await import('../src/lib/target.ts');
  assert.equal(typeof api.printerFwDeliveryLabel, 'function');
  const base = { last_upload: 'idle', usb_needs_fw: true } as import('../src/lib/target.ts').PrinterFwStatus;
  assert.match(api.printerFwDeliveryLabel(base), /当前连接仍需固件/);
  assert.match(api.printerFwDeliveryLabel({...base, last_upload:'uploading'}), /正在.*USB.*下发/);
  assert.match(api.printerFwDeliveryLabel({...base, last_upload:'failed'}), /最近.*未成功/);
  const done = api.printerFwDeliveryLabel({...base, last_upload:'ok', usb_needs_fw:false});
  assert.match(done, /最近一次 USB 固件传输完成/);
  assert.match(done, /不代表打印机已接受或打印成功/);
  assert.doesNotMatch(done, /等待.*下发/);
  // A previous success must not conceal the needs flag of a new attachment.
  assert.match(api.printerFwDeliveryLabel({...base, last_upload:'ok'}), /当前连接仍需固件/);
  assert.doesNotMatch(api.printerFwDeliveryLabel({...base, last_upload:'idle', usb_needs_fw:false}), /传输完成/);
  assert.match(api.printerFwMessage('upload timed out; old firmware preserved'), /上传超时.*原缓存未更改/);
});
