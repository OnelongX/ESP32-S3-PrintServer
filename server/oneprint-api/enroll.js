import { randomBytes } from 'node:crypto';
import { mkdir, open, rename, unlink, writeFile } from 'node:fs/promises';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { boundedRead, PRIVATE_MODELS, PRIVATE_REGISTRY_LIMIT, validRegistry } from './server.js';

export async function enroll(argv) {
  const [file, action, id, enrollmentId, ...models] = argv;
  if (!file || !/^[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}$/.test(id || '') ||
      (action === 'grant' ? !/^[a-f0-9]{64}$/.test(enrollmentId || '') || !models.length ||
       new Set(models).size !== models.length || models.some(m => !Object.hasOwn(PRIVATE_MODELS, m)) :
        action !== 'revoke' || argv.length !== 3)) {
    throw Error('usage: enroll.js REGISTRY grant DEVICE ENROLLMENT_ID MODEL [MODEL] | REGISTRY revoke DEVICE');
  }
  const path = resolve(file), lockPath = `${path}.lock`;
  await mkdir(dirname(path), { recursive: true, mode: 0o750 });
  const lock = await open(lockPath, 'wx', 0o600);
  try {
    let registry;
    try { registry = JSON.parse(await boundedRead(path, PRIVATE_REGISTRY_LIMIT)); }
    catch (e) { if (e.code !== 'ENOENT') throw e; registry = { schema: 1, devices: [] }; }
    if (!validRegistry(registry)) throw Error('invalid registry');
    const devices = registry.devices.filter(d => d.id !== id);
    if (action === 'revoke') {
      const old = registry.devices.find(d => d.id === id);
      if (!old) throw Error('device is not enrolled');
      devices.push({ ...old, revoked: true });
    } else {
      if (devices.some(d => d.token_sha256 === enrollmentId)) throw Error('enrollment ID already assigned');
      devices.push({ id, token_sha256: enrollmentId, models, revoked: false });
    }
    const bytes = Buffer.from(JSON.stringify({ schema: 1, devices }) + '\n');
    if (bytes.length > PRIVATE_REGISTRY_LIMIT) throw Error('registry capacity exceeded');
    const temp = `${path}.new-${randomBytes(8).toString('hex')}`;
    await writeFile(temp, bytes, { mode: 0o640, flag: 'wx', flush: true });
    try { await rename(temp, path); } catch (e) { await unlink(temp); throw e; }
  } finally { await lock.close(); await unlink(lockPath); }
  return { id, action };
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  try { console.log(JSON.stringify(await enroll(process.argv.slice(2)))); }
  catch { console.error('Enrollment failed. Provide an explicit reviewed USB model and a unique enrollment ID; check registry permissions and lock.'); process.exitCode = 1; }
}
