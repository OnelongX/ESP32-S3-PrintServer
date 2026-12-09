import test from 'node:test';
import assert from 'node:assert/strict';
import { generateKeyPairSync, sign, createHash } from 'node:crypto';
import { mkdtemp, writeFile, readFile } from 'node:fs/promises';
import { join } from 'node:path';
import { tmpdir } from 'node:os';
import { checkAdapter, checkOta, newer, publish } from '../publish.js';

const { privateKey, publicKey } = generateKeyPairSync('ec', { namedCurve: 'prime256v1' });
const signRaw = input => sign('sha256', input, { key: privateKey, dsaEncoding: 'ieee-p1363' });
const hash = input => createHash('sha256').update(input).digest();
const now = 1796510000;
function manifest(overrides = {}, domain = 'ONEPRINT-ADAPTER-V1\0') {
  const payload = Buffer.from(JSON.stringify({ schema: 1, vid: '03f0', pid: '2b17', revision: 5, not_before: now - 1, expires_at: now + 100, artifact: null, ...overrides }));
  return Buffer.from(JSON.stringify({ key_id: 'oneprint-v1', payload: payload.toString('base64'), signature: signRaw(Buffer.concat([Buffer.from(domain), payload])).toString('base64') }));
}
function image(profile = 'ESPPRINT/N16R8/1\0') {
  const img = Buffer.alloc(4096);
  img[0] = 0xe9; img[23] = 1; img.writeUInt16LE(9, 12); img.writeUInt32LE(0xabcd5432, 32);
  img.write('0.3.32-queue', 48); img.write('usb_host_probe', 80); img.write(profile, 288);
  const digest = hash(img.subarray(0, -32)); digest.copy(img, img.length - 32);
  const head = Buffer.alloc(76);
  head.write('ESPSIGN1'); img.copy(head, 8, 48, 80); head.writeUInt32LE(img.length, 40); digest.copy(head, 44);
  return Buffer.concat([head, signRaw(head), img]);
}

test('adapter publication verifies binding, time, domain and artifact pin', () => {
  assert.equal(checkAdapter(manifest(), '03f0-2b17', publicKey, now).revision, 5);
  assert.throws(() => checkAdapter(manifest(), '03f0-4117', publicKey, now));
  assert.throws(() => checkAdapter(manifest(), '03f0-2b17', publicKey, now + 200));
  assert.throws(() => checkAdapter(manifest({}, 'wrong'), '03f0-2b17', publicKey, now));
  assert.throws(() => checkAdapter(manifest({ artifact: { size: 3, url: 'https://other.invalid/driver', sha256: '0'.repeat(64) } }), '03f0-2b17', publicKey, now));
});

test('private signed manifests cannot be admitted by the public publisher', () => {
  const artifact = { size: 126151, sha256: 'c14fdf0af84d1df40545eef7c7d4e2e07dd58fe933e14cc7c29697209e87cd01', url: '' };
  artifact.url = `https://oneprint.cloud/api/v1/device/firmware/v1/${artifact.sha256}.dl`;
  const wire = manifest({ artifact });
  assert.throws(() => checkAdapter(wire, '03f0-2b17', publicKey, now), /pin/);
  assert.deepEqual(checkAdapter(wire, '03f0-2b17', publicKey, now, { privateArtifact: true }).artifact, artifact);
});

test('OTA publication verifies signature, exact image, and hardware profile', () => {
  const pkg = image();
  const release = checkOta(pkg, publicKey);
  assert.equal(release.version, '0.3.32-queue');
  assert.equal(release.size, pkg.length);
  assert.equal(release.sha256, hash(pkg).toString('hex'));
  assert.throws(() => checkOta(image('ESPPRINT/QEMU/1\0'), publicKey));
  assert.throws(() => checkOta(pkg.subarray(0, -1), publicKey));
  pkg[400] ^= 1; assert.throws(() => checkOta(pkg, publicKey));
  assert.throws(() => checkOta(image(), generateKeyPairSync('ec', { namedCurve: 'prime256v1' }).publicKey));
  assert.equal(newer('0.3.32-queue', '0.3.31-queue'), true);
  assert.equal(newer('0.3.31-other', '0.3.31-queue'), false);
  assert.equal(newer('0.3.31', '0.4.0'), false);
});


test('approved OTA publication writes exact artifact before stable, and rejects replay', async () => {
  const root = await mkdtemp(join(tmpdir(), 'oneprint-publish-'));
  const pkg = image(), file = join(root, 'candidate.espota');
  const key = async name => { assert.equal(name, 'ota'); return publicKey; };
  await writeFile(file, pkg);
  await assert.rejects(() => publish(['ota', root, file, '0.3.31-queue'], key), /approval/);
  await publish(['ota', root, file, '0.3.31-queue', '--approve'], key);
  const stablePath = join(root, 'ota', 'esp32s3-n16r8', 'stable.json');
  const stable = await readFile(stablePath, 'utf8'), { release } = JSON.parse(stable);
  assert.equal(release.version, '0.3.32-queue');
  assert.deepEqual(await readFile(join(root, 'ota', 'esp32s3-n16r8', `${release.sha256}.espota`)), pkg);
  await assert.rejects(() => publish(['ota', root, file, '0.3.31-queue', '--approve'], key), /must increase/);
  assert.equal(await readFile(stablePath, 'utf8'), stable);
});

test('approved pilot artifact does not replace stable OTA index', async () => {
  const root = await mkdtemp(join(tmpdir(), 'oneprint-pilot-'));
  const pkg = image(), file = join(root, 'candidate.espota');
  await writeFile(file, pkg);
  const key = async () => publicKey;
  const qemuFile = join(root, 'never-publish.espota');
  await writeFile(qemuFile, image('ESPPRINT/QEMU/1\0'));
  for (const channel of ['ota', 'ota-test']) {
    await assert.rejects(() => publish([channel, root, qemuFile, '0.3.31', '--approve'], key), /build identity/);
  }
  await publish(['ota-test', root, file, '0.3.31', '--approve'], key);
  const target = join(root, 'ota', 'esp32s3-n16r8');
  await assert.rejects(readFile(join(target, 'stable.json')), {code:'ENOENT'});
  const release = checkOta(pkg, publicKey);
  assert.deepEqual(await readFile(join(target, `${release.sha256}.espota`)), pkg);
});
