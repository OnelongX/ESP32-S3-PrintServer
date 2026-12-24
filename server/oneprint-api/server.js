import { createServer as httpServer } from 'node:http';
import { open, readdir, readFile } from 'node:fs/promises';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { resolve } from 'node:path';
import { createHash, timingSafeEqual } from 'node:crypto';

export const TARGET = 'esp32s3-n16r8';
export const OTA_MAX = 140 + 4 * 1024 * 1024;
const ADAPTER = /^\/api\/v1\/adapters\/(03f0-(?:4117|2b17))\.json$/;
const FIRMWARE = /^\/firmware\/v1\/([a-f0-9]{64})\.dl$/;
const PRIVATE_ADAPTER = /^\/api\/v1\/device\/adapters\/(03f0-(?:4117|2b17))\.json$/;
const PRIVATE_FIRMWARE = /^\/api\/v1\/device\/firmware\/v1\/([a-f0-9]{64})\.dl$/;
const OTA_PACKAGE = /^\/ota\/v1\/esp32s3-n16r8\/([a-f0-9]{64})\.espota$/;
const OTA_INDEX = `/api/v1/ota/${TARGET}/stable.json`;
const IMMUTABLE = 'public, max-age=31536000, immutable';
const JSON_TYPE = 'application/json; charset=utf-8';
export const sha256 = bytes => createHash('sha256').update(bytes).digest('hex');

export const PRIVATE_PATH = '/api/v1/device/';
export const PRIVATE_MODELS = Object.freeze({
  '03f0-4117': Object.freeze({ size: 129143, hash: '5aeaca1afb6c9e0baa8f20b70b8b5c49701b6b5a97f1014ad750227d71548cf6' }),
  '03f0-2b17': Object.freeze({ size: 128999, hash: '9a6d03c858d9cf64ba86fdbe6cf0beec1297d2e45e606162b19f3857efae4ff4' }),
});
export const PRIVATE_REGISTRY_LIMIT = 64 * 1024;
const HEX = /^[a-f0-9]{64}$/;
const PRIVATE_HEADERS = { 'cache-control': 'private, no-store', vary: 'Authorization' };

export function validRegistry(registry) {
  if (registry?.schema !== 1 || !Array.isArray(registry.devices)) return false;
  const ids = new Set(), hashes = new Set();
  return registry.devices.every(d => {
    if (!d || typeof d.id !== 'string' || !/^[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}$/.test(d.id) ||
        typeof d.token_sha256 !== 'string' || !HEX.test(d.token_sha256) || typeof d.revoked !== 'boolean' ||
        !Array.isArray(d.models) || !d.models.length || d.models.some(m => typeof m !== 'string' || !Object.hasOwn(PRIVATE_MODELS, m)) ||
        ids.has(d.id) || hashes.has(d.token_sha256)) return false;
    ids.add(d.id); hashes.add(d.token_sha256);
    return true;
  });
}

async function authorizePrivate(req, privateDir, model) {
  if (!privateDir) return false;
  const values = req.headersDistinct.authorization;
  const match = values?.length === 1 && /^Bearer ([a-f0-9]{64})$/i.exec(values[0]);
  if (!match || !HEX.test(match[1])) return false;
  const hash = Buffer.from(sha256(match[1]), 'hex');
  const registry = JSON.parse(await boundedRead(join(privateDir, 'devices.json'), PRIVATE_REGISTRY_LIMIT));
  if (!validRegistry(registry)) return false;
  return registry.devices.some(d => !d.revoked && d.models.includes(model) && timingSafeEqual(Buffer.from(d.token_sha256, 'hex'), hash));
}

// Allocate a bounded buffer only for a regular file. Publishers use atomic
// rename, so an open descriptor always sees the old or new complete file.
export async function boundedRead(path, max) {
  const file = await open(path, 'r');
  try {
    const { size } = await file.stat().then(s => {
      if (!s.isFile() || s.size < 1 || s.size > max) throw Error('invalid release file size');
      return s;
    });
    const bytes = Buffer.alloc(size);
    let offset = 0;
    while (offset < size) {
      const { bytesRead } = await file.read(bytes, offset, size - offset, null);
      if (!bytesRead) throw Error('release file truncated');
      offset += bytesRead;
    }
    return bytes;
  } finally { await file.close(); }
}

function respond(req, res, status, data, headers) {
  res.writeHead(status, { 'content-length': data.length, ...headers });
  res.end(req.method === 'HEAD' ? undefined : data);
}

function json(req, res, status, value) {
  respond(req, res, status, Buffer.from(JSON.stringify(value) + '\n'), { 'content-type': JSON_TYPE, 'cache-control': 'no-store' });
}

function matchesEtag(req, etag) {
  return req.headers['if-none-match']?.split(',').some(v => ['*', etag].includes(v.trim().replace(/^W\//, '')));
}

export function createServer({ dataDir = process.env.DATA_DIR || '/data', privateDir = process.env.PRIVATE_DIR } = {}) {
  let active = 0;
  return httpServer({ requestTimeout: 10000, headersTimeout: 8000, keepAliveTimeout: 5000 }, async (req, res) => {
    res.setHeader('x-content-type-options', 'nosniff');
    res.setHeader('content-security-policy', "default-src 'none'; frame-ancestors 'none'");
    function track() {
      let released = false;
      const release = () => { if (!released) { released = true; active--; } };
      res.once('finish', release);
      res.once('close', release);
      return release;
    }
    const path = req.url;
    const privateRequest = path.startsWith(PRIVATE_PATH);
    const deny = () => respond(req, res, 404, Buffer.alloc(0), PRIVATE_HEADERS);
    if (privateRequest) {
      const adapter = PRIVATE_ADAPTER.exec(path);
      const artifact = PRIVATE_FIRMWARE.exec(path);
      const model = adapter?.[1] || Object.keys(PRIVATE_MODELS).find(m => PRIVATE_MODELS[m].hash === artifact?.[1]);
      if (!model || (req.method !== 'GET' && req.method !== 'HEAD') || active >= 8) return deny();
      active++;
      const release = track();
      try {
        if (!await authorizePrivate(req, privateDir, model)) return deny();
        const { size, hash } = PRIVATE_MODELS[model];
        const data = await boundedRead(adapter ? join(privateDir, 'adapters', `${model}.json`) :
          join(privateDir, 'firmware', `${hash}.dl`), adapter ? 4096 : size);
        if (res.destroyed) return;
        if (!adapter && (data.length !== size || sha256(data) !== hash)) return deny();
        const etag = `"${adapter ? sha256(data) : hash}"`;
        if (adapter && matchesEtag(req, etag)) {
          res.writeHead(304, { ...PRIVATE_HEADERS, etag });
          return res.end();
        }
        respond(req, res, 200, data, { ...PRIVATE_HEADERS, etag,
          'content-type': adapter ? JSON_TYPE : 'application/octet-stream' });
      } catch {
        if (!res.destroyed) return deny();
      } finally { if (res.destroyed) release(); }
      return;
    }
    if (req.method !== 'GET' && req.method !== 'HEAD') {
      res.setHeader('allow', 'GET, HEAD');
      return json(req, res, 405, { error: 'method_not_allowed' });
    }
    if (path === '/healthz') return json(req, res, 200, { ok: true });
    const adapter = ADAPTER.exec(path);
    const firmware = FIRMWARE.exec(path);
    const otaPackage = OTA_PACKAGE.exec(path);
    let name, cache, max, digest, cors = false;
    if (adapter) {
      name = ['adapters', `${adapter[1]}.json`]; max = 4096; cache = 'public, max-age=60';
    } else if (firmware) {
      digest = firmware[1]; name = ['firmware', `${digest}.dl`]; max = 256 * 1024; cache = IMMUTABLE;
    } else if (path === OTA_INDEX) {
      name = ['ota', TARGET, 'stable.json']; max = 1024; cache = 'public, max-age=60'; cors = true;
    } else if (otaPackage) {
      digest = otaPackage[1]; name = ['ota', TARGET, `${digest}.espota`]; max = OTA_MAX; cache = IMMUTABLE; cors = true;
    } else return json(req, res, 404, { error: 'not_found' });
    if (cors) res.setHeader('access-control-allow-origin', '*'); // release bytes are public; no credentials
    if (active >= 8) return json(req, res, 503, { error: 'busy' });
    active++;
    track();
    try {
      const data = await boundedRead(join(dataDir, ...name), max);
      if (res.destroyed) return;
      const hash = sha256(data);
      if (digest && hash !== digest) throw Error('published artifact integrity mismatch');
      const etag = `"${hash}"`;
      const headers = { etag, 'cache-control': cache };
      if (matchesEtag(req, etag)) {
        res.writeHead(304, headers);
        return res.end();
      }
      respond(req, res, 200, data, { ...headers, 'content-type': digest ? 'application/octet-stream' : JSON_TYPE });
    } catch (error) {
      if (res.destroyed) return;
      if (error.code === 'ENOENT') return json(req, res, 404, { error: 'not_found' });
      console.error(error.message);
      json(req, res, 500, { error: 'storage_error' });
    }
  });
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const server = createServer();
  server.listen(Number(process.env.PORT || 8080), '0.0.0.0');
  // Startup self-check: production once returned 500 because the firmware
  // files were momentarily unreadable inside the container. Read them once at
  // boot and say so, instead of failing a customer download first.
  (async () => {
    const dir = resolve(process.env.DATA_DIR || '/data', 'firmware');
    try {
      const names = (await readdir(dir)).filter((n) => n.endsWith('.dl'));
      if (!names.length) throw Error('no .dl firmware files');
      for (const name of names) {
        const data = await readFile(resolve(dir, name));
        if (!data.length) throw Error(name + ' is empty');
      }
      console.log('startup: firmware readable (' + names.length + ' files in ' + dir + ')');
    } catch (error) {
      console.error('startup: firmware NOT readable in ' + dir + ': ' + error.message);
    }
  })();
}
