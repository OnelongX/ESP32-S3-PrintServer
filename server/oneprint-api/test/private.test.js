import test from 'node:test';
import assert from 'node:assert/strict';
import { mkdtemp, mkdir, rm, writeFile, rename } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createServer, sha256 } from '../server.js';

const model = '03f0-2b17';
const digest = 'c14fdf0af84d1df40545eef7c7d4e2e07dd58fe933e14cc7c29697209e87cd01';
const manifest = `/api/v1/device/adapters/${model}.json`;
const artifact = `/api/v1/device/firmware/v1/${digest}.dl`;
const token = 'a1'.repeat(32);
const auth = { Authorization: `Bearer ${token}` };

async function fixture(t) {
  const root = await mkdtemp(join(tmpdir(), 'oneprint-private-'));
  const dataDir = join(root, 'public');
  const privateDir = join(root, 'private');
  await mkdir(join(privateDir, 'adapters'), { recursive: true });
  await mkdir(join(privateDir, 'firmware'));
  await mkdir(join(dataDir, 'adapters'), { recursive: true });
  const writeRegistry = async (devices) => {
    await writeFile(join(privateDir, 'next.json'), JSON.stringify({ schema: 1, devices }));
    await rename(join(privateDir, 'next.json'), join(privateDir, 'devices.json'));
  };
  const entry = { id: 'lab-s3', token_sha256: sha256(token), models: [model], revoked: false };
  await writeRegistry([entry]);
  const wire = Buffer.from(JSON.stringify({ key_id: 'oneprint-v1', payload: 'AQ==', signature: 'AA==' }) + '\n');
  await writeFile(join(privateDir, 'adapters', `${model}.json`), wire);
  await writeFile(join(privateDir, 'adapters', '03f0-4117.json'), wire);
  // Size is exact, but the body is not the reviewed artifact.
  await writeFile(join(privateDir, 'firmware', `${digest}.dl`), Buffer.alloc(126151));
  await writeFile(join(dataDir, 'adapters', `${model}.json`), '{"artifact":null}\n');
  const server = createServer({ dataDir, privateDir });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(async () => { await new Promise(resolve => server.close(resolve)); await rm(root, { recursive: true }); });
  return { req: (path, opts) => fetch(`http://127.0.0.1:${server.address().port}${path}`, opts), writeRegistry, entry, wire, privateDir };
}

test('authorized private manifest is never shared; conditional GET still requires authorization', async t => {
  const { req, wire } = await fixture(t);
  const hit = await req(manifest, { headers: auth });
  assert.equal(hit.status, 200);
  assert.equal(hit.headers.get('vary'), 'Authorization');
  assert.equal(hit.headers.get('cache-control'), 'private, no-store');
  assert.equal(hit.headers.get('access-control-allow-origin'), null);
  assert.deepEqual(Buffer.from(await hit.arrayBuffer()), wire);
  const etag = hit.headers.get('etag');
  assert.ok(etag);
  const headers = { ...auth, 'If-None-Match': etag };
  const conditional = await req(manifest, { headers });
  assert.equal(conditional.status, 304);
  assert.equal(conditional.headers.get('cache-control'), 'private, no-store');
  assert.equal(conditional.headers.get('vary'), 'Authorization');
  assert.equal((await req(manifest, { headers: { 'If-None-Match': etag } })).status, 404);
});

test('unknown, revoked, cross-model, and uncredentialed requests yield the same private denial', async t => {
  const { req, writeRegistry, entry } = await fixture(t);
  const check = async (path, headers = {}, method = 'GET') => {
    const r = await req(path, { headers, method });
    assert.equal(r.status, 404);
    assert.equal(r.headers.get('cache-control'), 'private, no-store');
    assert.equal(r.headers.get('vary'), 'Authorization');
    assert.equal(r.headers.get('etag'), null);
    assert.equal(await r.text(), '');
  };
  await check(manifest);
  await check(manifest, { Authorization: `Bearer ${'aa'.repeat(32)}` });
  await check(manifest, { Authorization: `Bearer ${entry.token_sha256}` }); // The displayed enrollment code is not a credential.
  await check(manifest, { Authorization: `Bearer ${token}, Bearer ${token}` });
  await check('/api/v1/device/adapters/03f0-4117.json', auth);
  await check('/api/v1/device/adapters/03f0-ffff.json', auth);
  await check('/api/v1/device/firmware/v1/5aeaca1afb6c9e0baa8f20b70b8b5c49701b6b5a97f1014ad750227d71548cf6.dl', auth);
  await check(artifact, {}, 'HEAD');
  await check(`${manifest}?token=${token}`, auth);
  await writeRegistry([{ ...entry, revoked: true }]);
  await check(manifest, { ...auth, 'If-None-Match': '*' });
  await check(artifact, auth);
  await writeRegistry([{ ...entry, revoked: 'false' }]);
  await check(manifest, auth);
});

test('private artifact fails closed if its payload is corrupt; public paths cannot read private data', async t => {
  const { req, privateDir } = await fixture(t);
  assert.equal((await req(artifact, { headers: auth })).status, 404);
  assert.equal((await req(`/firmware/v1/${digest}.dl`, { headers: auth })).status, 404);
  const publicManifest = await req(`/api/v1/adapters/${model}.json`, { headers: auth });
  assert.deepEqual(await publicManifest.json(), { artifact: null });
  await writeFile(join(privateDir, 'devices.json'), 'invalid JSON');
  assert.equal((await req(manifest, { headers: auth })).status, 404);
  assert.equal((await req('/healthz')).status, 200);
});
