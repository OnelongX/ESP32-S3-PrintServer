import test from 'node:test';
import assert from 'node:assert/strict';
import { createHash, generateKeyPairSync, randomUUID, sign } from 'node:crypto';
import { mkdtemp, mkdir, writeFile, rm, readFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const hash = x => createHash('sha256').update(x).digest('hex');
const admin = 'a'.repeat(64), device = 'b'.repeat(64);

// The HP firmware roots are read from the environment when the module loads.
const hpDir = await mkdtemp(join(tmpdir(), 'oneprint-hp-'));
process.env.HP_FIRMWARE_DIRS = hpDir;
const { control, validReport } = await import('./server.js');

const report = () => ({
  version: '0.3.36', uptime: 12, heap: 70000, rssi: -54, otaValid: true,
  allowOta: true, allowProfile: true,
  printer: { vid: 0x04e8, pid: 0x3297, mfg: 'Samsung', mdl: 'ML-191x Series', cmd: 'SPL',
    driver: 'generic-spl2', identity: hash('04e8:3297\nSamsung\nML-191x Series\nSPL') },
  print: 'aborted', scan: 'idle',
  diagnostics: { capacity: 32, overwritten: 0, claimed: true, vid: 0x04e8, pid: 0x3297,
    driver: 'generic-spl2', events: [] },
  result: null,
});

test('validReport accepts the downloaded receipt and rejects unknown states', () => {
  const id = randomUUID();
  const r = report();
  assert.ok(validReport(r));
  assert.ok(validReport({ ...r, result: { id, state: 'downloaded' } }));
  assert.ok(validReport({ ...r, result: { id, state: 'failed' } }));
  assert.equal(validReport({ ...r, result: { id, state: 'installed' } }), true);
  assert.equal(validReport({ ...r, result: { id, state: 'bogus' } }), false);
  assert.equal(validReport({ ...r, result: { id: 'nope', state: 'downloaded' } }), false);
});

test('firmware_delete removes a published package and reports a missing one', async () => {
  const dir = await mkdtemp(join(tmpdir(), 'oneprint-fw-'));
  const app = control({ allowLegacyAdmin: true, dbPath: join(dir, 'db'), adminHash: hash(admin), dataDir: dir });
  await new Promise(r => app.listen(0, '127.0.0.1', r));
  const url = `http://127.0.0.1:${app.address().port}/api/v1/control/`;
  const action = b => fetch(url + 'admin/action', {
    method: 'POST', headers: { Authorization: `Bearer ${admin}`, 'Content-Type': 'application/json' },
    body: JSON.stringify(b) });
  const sha = hash(Buffer.from('package'));
  const file = join(dir, 'ota', 'esp32s3-n16r8', sha + '.espota');
  try {
    await mkdir(join(dir, 'ota', 'esp32s3-n16r8'), { recursive: true });
    await writeFile(file, 'package');
    assert.equal((await action({ action: 'firmware_delete', id: 'firmware', sha256: sha })).status, 200);
    await assert.rejects(readFile(file));
    assert.equal((await action({ action: 'firmware_delete', id: 'firmware', sha256: sha })).status, 404);
    assert.equal((await action({ action: 'firmware_delete', id: 'firmware', sha256: '../../x' })).status, 400);
  } finally {
    await new Promise(r => app.close(r));
    await rm(dir, { recursive: true, force: true });
  }
});

test('delete removes the device with its task, diagnostic and pending rows', async () => {
  const dir = await mkdtemp(join(tmpdir(), 'oneprint-del-'));
  const app = control({ allowLegacyAdmin: true, dbPath: join(dir, 'db'), adminHash: hash(admin), dataDir: dir });
  await new Promise(r => app.listen(0, '127.0.0.1', r));
  const url = `http://127.0.0.1:${app.address().port}/api/v1/control/`;
  const call = (p, t, b) => fetch(url + p, {
    headers: { Authorization: `Bearer ${t}`, ...(b ? { 'Content-Type': 'application/json' } : {}) },
    method: b ? 'POST' : 'GET', body: b ? JSON.stringify(b) : undefined });
  const action = b => call('admin/action', admin, b);
  try {
    assert.equal((await action({ action: 'enroll', id: 'desk', enrollment: hash(device) })).status, 200);
    assert.equal((await call('poll', device, report())).status, 200);
    assert.equal((await action({ action: 'diagnostics', id: 'desk' })).status, 200);
    assert.equal((await action({ action: 'delete', id: 'desk' })).status, 200);
    assert.equal((await action({ action: 'delete', id: 'desk' })).status, 404);
    const view = await (await call('admin/devices', admin)).json();
    assert.equal(view.devices.length, 0);
    assert.equal(view.tasks.length, 0);
    assert.equal(view.pending.length, 0);
  } finally {
    await new Promise(r => app.close(r));
    await rm(dir, { recursive: true, force: true });
  }
});

test('admin lists and downloads HP firmware from the configured roots', async () => {
  const dl = Buffer.concat([Buffer.from('HPFW'), Buffer.alloc(200, 7)]);
  const sha = hash(dl);
  const dir = await mkdtemp(join(tmpdir(), 'oneprint-control-'));
  try {
    await mkdir(join(hpDir, 'firmware'), { recursive: true });
    await writeFile(join(hpDir, 'firmware', 'sihp1020.dl'), dl);
    const app = control({ allowLegacyAdmin: true, dbPath: join(dir, 'db'), adminHash: hash(admin), dataDir: dir });
    await new Promise(r => app.listen(0, '127.0.0.1', r));
    const url = `http://127.0.0.1:${app.address().port}/api/v1/control/`;
    const call = p => fetch(url + p, { headers: { Authorization: `Bearer ${admin}` } });
    try {
      const list = await (await call('admin/hp_firmware')).json();
      assert.equal(list.files.length, 1);
      assert.equal(list.files[0].name, 'sihp1020.dl');
      assert.equal(list.files[0].sha256, sha);
      assert.equal(list.files[0].size, dl.length);
      const res = await call('admin/hp_firmware/' + sha);
      assert.equal(res.status, 200);
      assert.deepEqual(Buffer.from(await res.arrayBuffer()), dl);
      assert.equal((await call('admin/hp_firmware/' + '0'.repeat(64))).status, 404);
    } finally {
      await new Promise(r => app.close(r));
    }
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
});

const pair = generateKeyPairSync('ec', { namedCurve: 'prime256v1' });
const sig = b => sign('sha256', b, { key: pair.privateKey, dsaEncoding: 'ieee-p1363' });
function image() {
  const img = Buffer.alloc(4096);
  img[0] = 0xe9; img[23] = 1; img.writeUInt16LE(9, 12); img.writeUInt32LE(0xabcd5432, 32);
  img.write('0.3.37', 48); img.write('usb_host_probe', 80); img.write('ESPPRINT/N16R8/1\0', 288);
  Buffer.from(hash(img.subarray(0, -32)), 'hex').copy(img, img.length - 32);
  const head = Buffer.alloc(76);
  head.write('ESPSIGN1'); img.copy(head, 8, 48, 80); head.writeUInt32LE(img.length, 40);
  img.copy(head, 44, img.length - 32);
  return Buffer.concat([head, sig(head), img]);
}

test('firmware upload validates the package, stores it and re-lists it', async () => {
  const dir = await mkdtemp(join(tmpdir(), 'oneprint-up-'));
  const app = control({ allowLegacyAdmin: true, dbPath: join(dir, 'db'), adminHash: hash(admin), dataDir: dir, otaKey: async () => pair.publicKey });
  await new Promise(r => app.listen(0, '127.0.0.1', r));
  const url = `http://127.0.0.1:${app.address().port}/api/v1/control/`;
  const pkg = image(), sha = hash(pkg);
  const upload = (body, type = 'application/octet-stream') => fetch(url + 'admin/firmware', {
    method: 'POST', headers: { Authorization: `Bearer ${admin}`, 'Content-Type': type }, body });
  try {
    const ok = await upload(pkg);
    assert.equal(ok.status, 200);
    assert.equal((await ok.json()).sha256, sha);
    assert.equal((await upload(Buffer.from('garbage'))).status, 400);
    assert.equal((await upload(pkg, 'text/plain')).status, 400);
    const list = await (await fetch(url + 'admin/firmware', { headers: { Authorization: `Bearer ${admin}` } })).json();
    assert.ok(list.firmware.some(f => f.sha === sha && f.version === '0.3.37'));
    const del = await fetch(url + 'admin/action', {
      method: 'POST', headers: { Authorization: `Bearer ${admin}`, 'Content-Type': 'application/json' },
      body: JSON.stringify({ action: 'firmware_delete', id: 'firmware', sha256: sha }) });
    assert.equal(del.status, 200);
  } finally {
    await new Promise(r => app.close(r));
    await rm(dir, { recursive: true, force: true });
  }
});

test('admin static routes serve the hashed asset and 404 unknown views', async () => {
  const app = control({ allowLegacyAdmin: true, dbPath: ':memory:', adminHash: hash(admin) });
  await new Promise(r => app.listen(0, '127.0.0.1', r));
  const base = `http://127.0.0.1:${app.address().port}`;
  try {
    const page = await (await fetch(base + '/control/')).text();
    const asset = /app\.[0-9a-f]{12}\.js/.exec(page)?.[0];
    assert.ok(asset);
    assert.equal((await fetch(base + '/control/' + asset)).status, 200);
    assert.equal((await fetch(base + '/control/drivers')).status, 200);
    assert.equal((await fetch(base + '/control/nope')).status, 404);
  } finally {
    await new Promise(r => app.close(r));
  }
});
test('dl task: dispatch by SHA, verify the receipt state and reject unknown firmware', async () => {
  const dir = await mkdtemp(join(tmpdir(), 'oneprint-dl-'));
  const dl = Buffer.concat([Buffer.from('HPFW'), Buffer.alloc(256, 3)]);
  const sha = hash(dl);
  await mkdir(join(hpDir, 'dl'), { recursive: true });
  await writeFile(join(hpDir, 'dl', 'sihp1020.dl'), dl);
  let time = 1800000000000;
  const app = control({ allowLegacyAdmin: true, dbPath: join(dir, 'db'), adminHash: hash(admin), dataDir: dir, now: () => time });
  await new Promise(r => app.listen(0, '127.0.0.1', r));
  const url = `http://127.0.0.1:${app.address().port}/api/v1/control/`;
  const call = (p, t, b) => fetch(url + p, {
    headers: { Authorization: `Bearer ${t}`, ...(b ? { 'Content-Type': 'application/json' } : {}) },
    method: b ? 'POST' : 'GET', body: b ? JSON.stringify(b) : undefined });
  const action = b => call('admin/action', admin, b);
  const poll = async r => {
    time += 30000;
    const res = await call('poll', device, r);
    assert.equal(res.status, 200);
    return res.text();
  };
  const view = async () => (await call('admin/devices', admin)).json();
  try {
    assert.equal((await action({ action: 'enroll', id: 'desk', enrollment: hash(device) })).status, 200);
    const r = { ...report(), allowProfile: true };
    assert.equal(await poll(r), 'none');
    assert.equal((await action({ action: 'dl', id: 'desk', sha256: '0'.repeat(64) })).status, 404);
    assert.equal((await action({ action: 'dl', id: 'desk', sha256: sha })).status, 200);
    const command = await poll(r);
    assert.equal(command, `dl ${(await view()).tasks[0].id} ${sha}`);
    const id = command.split(' ')[1];
    assert.equal(await poll(r), command);
    assert.equal((await view()).tasks[0].state, 'dispatched');
    assert.equal(await poll({ ...r, result: { id, state: 'downloaded' } }), 'none');
    assert.equal((await view()).tasks[0].state, 'downloaded');
  } finally {
    await new Promise(r => app.close(r));
    await rm(dir, { recursive: true, force: true });
  }
});
