import { createPublicKey, verify } from 'node:crypto';
import { mkdir, open, readFile, rename, unlink, writeFile } from 'node:fs/promises';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { boundedRead, OTA_MAX, sha256, TARGET } from './server.js';

const DOMAIN = Buffer.from('ONEPRINT-ADAPTER-V1\0');
const ORIGIN = 'https://oneprint.cloud';
const MODELS = {
  '03f0-4117': { size: 129143, sha256: '5aeaca1afb6c9e0baa8f20b70b8b5c49701b6b5a97f1014ad750227d71548cf6' },
  '03f0-2b17': { size: 126151, sha256: 'c14fdf0af84d1df40545eef7c7d4e2e07dd58fe933e14cc7c29697209e87cd01' },
};
const key = (name) => new URL(`../../src/${name}_public_key.inc`, import.meta.url);
export async function trustAnchor(name) {
  const bytes = (await readFile(key(name), 'ascii')).match(/0x[\da-f]{2}\b/gi)?.map(s => parseInt(s, 16));
  if (bytes?.length !== 65 || bytes[0] !== 4) throw Error('invalid pinned public key');
  const prefix = Buffer.from('3059301306072a8648ce3d020106082a8648ce3d030107034200', 'hex');
  return createPublicKey({ key: Buffer.concat([prefix, Buffer.from(bytes)]), type: 'spki', format: 'der' });
}
const rawVerify = (key, data, sig) => verify('sha256', data, { key, dsaEncoding: 'ieee-p1363' }, sig);
function exactJson(bytes, ...keys) {
  const raw = bytes.toString('utf8');
  const obj = JSON.parse(raw);
  if (!obj || Object.keys(obj).sort().join(',') !== keys.sort().join(',') || ![raw, raw.endsWith('\n') ? raw.slice(0, -1) : ''].includes(JSON.stringify(obj))) throw Error('expected compact JSON with unique known keys');
  return obj;
}
function base64(s) {
  if (typeof s !== 'string') throw Error('invalid base64');
  const out = Buffer.from(s, 'base64');
  if (out.toString('base64') !== s) throw Error('noncanonical base64');
  return out;
}
function positive(n, max) { return Number.isSafeInteger(n) && n > 0 && n <= max; }
export function newer(a, b) {
  const parts = v => {
    const release = typeof v === 'string' && v.length < 32 && /^(\d+)\.(\d+)\.(\d+)(?:-[A-Za-z0-9.-]+)?$/.exec(v);
    if (!release || release.slice(1).some(n => Number(n) > 65535)) throw Error('invalid OTA version');
    return release.slice(1).map(Number);
  };
  const x = parts(a), y = parts(b);
  for (let i = 0; i < 3; i++) if (x[i] !== y[i]) return x[i] > y[i];
  return false;
}

export function checkAdapter(bytes, model, publicKey, now = Math.floor(Date.now() / 1000), { privateArtifact = false } = {}) {
  if (!Object.hasOwn(MODELS, model) || bytes.length > 4096) throw Error('unknown adapter or oversized envelope');
  const envelope = exactJson(bytes, 'key_id', 'payload', 'signature');
  const payload = base64(envelope.payload), signature = base64(envelope.signature);
  if (envelope.key_id !== 'oneprint-v1' || payload.length > 2048 || signature.length !== 64 || !rawVerify(publicKey, Buffer.concat([DOMAIN, payload]), signature)) throw Error('invalid adapter signature');
  const p = exactJson(payload, 'schema', 'revision', 'not_before', 'expires_at', 'vid', 'pid', 'artifact');
  if (p.schema !== 1 || `${p.vid}-${p.pid}` !== model || !positive(p.revision, 0xffffffff)) throw Error('adapter model or revision mismatch');
  if (!positive(p.not_before, 4102444800) || !positive(p.expires_at, 4102444800) || p.not_before >= p.expires_at || (now !== null && (now < p.not_before || now >= p.expires_at))) throw Error('adapter outside validity window');
  if (p.artifact !== null) {
    const { size, sha256: hash } = MODELS[model];
    const a = p.artifact;
    const scope = privateArtifact ? '/api/v1/device' : '';
    if (!a || Object.keys(a).sort().join(',') !== 'sha256,size,url' || a.size !== size || a.sha256 !== hash || a.url !== `${ORIGIN}${scope}/firmware/v1/${hash}.dl`) throw Error('artifact is not the reviewed model pin');
  }
  return p;
}

export function checkOta(data, publicKey) {
  return checkOtaForProfile(data, publicKey, 'ESPPRINT/N16R8/1\0');
}

// The publisher and deployed control service always use checkOta above.
export function checkOtaForProfile(data, publicKey, profile) {
  if (data.length < 140 + 4096 || data.length > OTA_MAX || !data.subarray(0, 8).equals(Buffer.from('ESPSIGN1')) || data.readUInt32LE(40) !== data.length - 140) throw Error('invalid OTA package size or magic');
  const image = data.subarray(140), version = data.subarray(8, 40);
  if (image[0] !== 0xe9 || image.readUInt16LE(12) !== 9 || image[23] !== 1 || image.readUInt32LE(32) !== 0xabcd5432 || !image.subarray(80, 112).equals(Buffer.from('usb_host_probe'.padEnd(32, '\0'))) || !image.subarray(288, 288 + profile.length).equals(Buffer.from(profile)) || !image.subarray(48, 80).equals(version)) throw Error('OTA build identity mismatch');
  const nul = version.indexOf(0);
  if (nul < 1 || version.subarray(nul).some(n => n !== 0)) throw Error('invalid OTA version field');
  const candidate = version.subarray(0, nul).toString('latin1');
  if (!newer(candidate, '0.0.0')) throw Error('invalid OTA version');
  if (!rawVerify(publicKey, data.subarray(0, 76), data.subarray(76, 140))) throw Error('invalid OTA signature');
  if (sha256(image.subarray(0, -32)) !== data.subarray(44, 76).toString('hex') || !data.subarray(44, 76).equals(image.subarray(-32))) throw Error('invalid OTA digest');
  const hash = sha256(data);
  return { version: candidate, size: data.length, sha256: hash, url: `${ORIGIN}/ota/v1/${TARGET}/${hash}.espota` };
}

async function existing(path, max) {
  try { return await boundedRead(path, max); }
  catch (e) { if (e.code !== 'ENOENT') throw e; return null; }
}

async function atomicWrite(path, bytes) {
  await mkdir(dirname(path), { recursive: true });
  const tmp = `${path}.new-${process.pid}`;
  await writeFile(tmp, bytes, { mode: 0o644, flag: 'wx', flush: true });
  try { await rename(tmp, path); }
  catch (e) { await unlink(tmp); throw e; }
}

export async function publish(args, getKey = trustAnchor) {
  const [type, dir, ...rest] = args;
  if (!dir || !['adapter', 'ota', 'ota-test'].includes(type)) throw Error('usage: publish.js adapter DATA MODEL MANIFEST [PAYLOAD --approve] | ota DATA PACKAGE BASELINE --approve | ota-test DATA PACKAGE BASELINE --approve');
  const root = resolve(dir);
  await mkdir(root, { recursive: true });
  const lockPath = join(root, '.publish.lock');
  const lock = await open(lockPath, 'wx', 0o600);
  try {
    if (type === 'adapter') {
      const [model, file, blob, flag] = rest;
      if (!file || (rest.length !== 2 && (rest.length !== 4 || flag !== '--approve'))) throw Error('adapter arguments missing or unapproved');
      const pub = await getKey('adapter');
      const wire = await boundedRead(file, 4096);
      const meta = checkAdapter(wire, model, pub);
      const dest = join(root, 'adapters', `${model}.json`);
      const before = await existing(dest, 4096);
      if (before && checkAdapter(before, model, pub, null).revision >= meta.revision) throw Error('adapter revision must increase');
      if (meta.artifact) {
        if (!blob) throw Error('explicit payload approval required');
        const { size, sha256: hash } = meta.artifact;
        const bytes = await boundedRead(blob, size);
        if (bytes.length !== size || sha256(bytes) !== hash) throw Error('printer artifact pin mismatch');
        await atomicWrite(join(root, 'firmware', `${hash}.dl`), bytes);
      } else if (blob) throw Error('no artifact in signed manifest');
      await atomicWrite(dest, wire);
    } else {
      const [file, baseline, flag] = rest;
      if (rest.length !== 3 || flag !== '--approve') throw Error('provide package, minimum deployed version, and approval');
      const bytes = await boundedRead(file, OTA_MAX);
      const release = checkOta(bytes, await getKey('ota'));
      const dest = join(root, 'ota', TARGET, 'stable.json');
      const raw = await existing(dest, 1024);
      const previous = raw && JSON.parse(raw).release;
      if (!newer(release.version, baseline) || (previous && !newer(release.version, previous.version))) throw Error('OTA version must increase');
      await atomicWrite(join(root, 'ota', TARGET, `${release.sha256}.espota`), bytes);
      if (type === 'ota') await atomicWrite(dest, JSON.stringify({ schema: 1, target: TARGET, channel: 'stable', release }) + '\n');
    }
  } finally { await lock.close(); await unlink(lockPath); }
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  try { await publish(process.argv.slice(2)); }
  catch (e) { console.error(e.message); process.exitCode = 1; }
}
