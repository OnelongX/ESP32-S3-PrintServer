import { createServer as httpServer } from 'node:http';
import { open } from 'node:fs/promises';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { resolve } from 'node:path';
import { createHash } from 'node:crypto';

export const TARGET = 'esp32s3-n16r8';
export const OTA_MAX = 140 + 4 * 1024 * 1024;
const ADAPTER = /^\/api\/v1\/adapters\/(03f0-(?:4117|2b17))\.json$/;
const FIRMWARE = /^\/firmware\/v1\/([a-f0-9]{64})\.dl$/;
const OTA_PACKAGE = /^\/ota\/v1\/esp32s3-n16r8\/([a-f0-9]{64})\.espota$/;
const OTA_INDEX = `/api/v1/ota/${TARGET}/stable.json`;
const IMMUTABLE = 'public, max-age=31536000, immutable';
const JSON_TYPE = 'application/json; charset=utf-8';
export const sha256 = bytes => createHash('sha256').update(bytes).digest('hex');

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

export function createServer({ dataDir = process.env.DATA_DIR || '/data' } = {}) {
  let active = 0;
  return httpServer({ requestTimeout: 10000, headersTimeout: 8000, keepAliveTimeout: 5000 }, async (req, res) => {
    res.setHeader('x-content-type-options', 'nosniff');
    res.setHeader('content-security-policy', "default-src 'none'; frame-ancestors 'none'");
    if (req.method !== 'GET' && req.method !== 'HEAD') {
      res.setHeader('allow', 'GET, HEAD');
      return json(req, res, 405, { error: 'method_not_allowed' });
    }
    const path = req.url;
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
    let released = false;
    const release = () => { if (!released) { released = true; active--; } };
    res.once('finish', release);
    res.once('close', release);
    try {
      const data = await boundedRead(join(dataDir, ...name), max);
      if (res.destroyed) return;
      const hash = sha256(data);
      if (digest && hash !== digest) throw Error('published artifact integrity mismatch');
      const etag = `"${hash}"`;
      const headers = { etag, 'cache-control': cache };
      if (req.headers['if-none-match']?.split(',').some(v => ['*', etag].includes(v.trim().replace(/^W\//, '')))) {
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
}
