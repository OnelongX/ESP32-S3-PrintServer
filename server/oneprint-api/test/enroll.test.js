import test from 'node:test';
import assert from 'node:assert/strict';
import { mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { tmpdir } from 'node:os';
import { enroll } from '../enroll.js';
import { sha256 } from '../server.js';

test('enroll accepts only an enrollment ID, scopes models, and revokes without retaining the bearer', async t => {
  const dir = await mkdtemp(join(tmpdir(), 'oneprint-enroll-'));
  t.after(() => rm(dir, { recursive: true }));
  const file = join(dir, 'devices.json');
  const token = 'ab'.repeat(32), hash = sha256(token);
  await enroll([file, 'grant', 'board-1', hash, '03f0-2b17']);
  const raw = await readFile(file, 'utf8');
  assert.ok(!raw.includes(token));
  assert.deepEqual(JSON.parse(raw).devices, [{ id: 'board-1', token_sha256: hash, models: ['03f0-2b17'], revoked: false }]);
  await enroll([file, 'revoke', 'board-1']);
  assert.equal(JSON.parse(await readFile(file, 'utf8')).devices[0].revoked, true);
});

test('enrollment rejects unknown models, duplicate IDs and concurrent writers', async t => {
  const dir = await mkdtemp(join(tmpdir(), 'oneprint-enroll-'));
  t.after(() => rm(dir, { recursive: true }));
  const file = join(dir, 'devices.json');
  const hash = sha256('cd'.repeat(32));
  await assert.rejects(enroll([file, 'grant', 'one', hash, '03f0-ffff']));
  await enroll([file, 'grant', 'one', hash, '03f0-4117']);
  await assert.rejects(enroll([file, 'grant', 'two', hash, '03f0-4117']));
  await writeFile(`${file}.lock`, '');
  await assert.rejects(enroll([file, 'revoke', 'one']), { code: 'EEXIST' });
  assert.equal(JSON.parse(await readFile(file, 'utf8')).devices[0].revoked, false);
});
