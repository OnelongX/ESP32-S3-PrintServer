import test from "node:test";
import assert from "node:assert/strict";
import { mkdtemp, mkdir, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createHash } from "node:crypto";
import { createServer } from "../server.js";

async function fixture() {
  const root = await mkdtemp(join(tmpdir(), "oneprint-api-"));
  await mkdir(join(root, "adapters"));
  await mkdir(join(root, "firmware"));
  await mkdir(join(root, "ota", "esp32s3-n16r8"), { recursive: true });
  const adapter = JSON.stringify({ key_id: "oneprint-v1", payload: "AQ==", signature: "AA==" }) + "\n";
  await writeFile(join(root, "adapters", "03f0-2b17.json"), adapter);
  const bytes = Buffer.from("firmware");
  const digest = createHash("sha256").update(bytes).digest("hex");
  await writeFile(join(root, "firmware", `${digest}.dl`), bytes);
  await writeFile(join(root, "ota", "esp32s3-n16r8", "stable.json"), JSON.stringify({ schema: 1, target: "esp32s3-n16r8", channel: "stable", release: null }) + "\n");
  const ota = Buffer.from('synthetic package visible only in this test fixture');
  const otaDigest = createHash('sha256').update(ota).digest('hex');
  await writeFile(join(root, 'ota', 'esp32s3-n16r8', `${otaDigest}.espota`), ota);
  return { root, digest, ota, otaDigest };
}

async function listen(root) {
  const server = createServer({ dataDir: root, origin: "https://oneprint.cloud" });
  await new Promise(resolve => server.listen(0, "127.0.0.1", resolve));
  return { server, base: `http://127.0.0.1:${server.address().port}` };
}

test("serves adapter manifests, firmware bytes, and OTA channel metadata", async (t) => {
  const { root, digest, ota: expectedPkg, otaDigest } = await fixture();
  const { server, base } = await listen(root);
  t.after(() => server.close());
  const adapter = await fetch(`${base}/api/v1/adapters/03f0-2b17.json`);
  assert.equal(adapter.status, 200);
  assert.equal(adapter.headers.get("content-type"), "application/json; charset=utf-8");
  assert.match(await adapter.text(), /oneprint-v1/);
  const firmware = await fetch(`${base}/firmware/v1/${digest}.dl`);
  assert.equal(firmware.status, 200);
  assert.equal(await firmware.text(), "firmware");
  const pkg = await fetch(`${base}/ota/v1/esp32s3-n16r8/${otaDigest}.espota`);
  assert.equal(pkg.status, 200);
  assert.equal(pkg.headers.get('access-control-allow-origin'), '*');
  assert.match(pkg.headers.get('cache-control'), /immutable/);
  assert.deepEqual(Buffer.from(await pkg.arrayBuffer()), expectedPkg);
  const ota = await fetch(`${base}/api/v1/ota/esp32s3-n16r8/stable.json`);
  assert.equal(ota.status, 200);
  assert.deepEqual(await ota.json(), { schema: 1, target: "esp32s3-n16r8", channel: "stable", release: null });
});

test("supports conditional requests and rejects unknown or unsafe paths", async (t) => {
  const { root } = await fixture();
  const { server, base } = await listen(root);
  t.after(() => server.close());
  const first = await fetch(`${base}/api/v1/ota/esp32s3-n16r8/stable.json`);
  const etag = first.headers.get("etag");
  assert.ok(etag);
  const cached = await fetch(`${base}/api/v1/ota/esp32s3-n16r8/stable.json`, { headers: { "if-none-match": etag } });
  assert.equal(cached.status, 304);
  assert.equal(await cached.text(), "");
  const head = await fetch(`${base}/api/v1/ota/esp32s3-n16r8/stable.json`, {method:'HEAD'});
  assert.equal(head.status, 200); assert.equal(head.headers.get('etag'), etag); assert.equal(await head.text(), '');
  const write = await fetch(`${base}/api/v1/ota/esp32s3-n16r8/stable.json`, {method:'POST'});
  assert.equal(write.status, 405); assert.equal(write.headers.get('allow'), 'GET, HEAD');
  assert.equal((await fetch(`${base}/api/v1/adapters/03f0-9999.json`)).status, 404);
  assert.equal((await fetch(`${base}/firmware/v1/../adapters/03f0-2b17.json`)).status, 404);
  assert.equal((await fetch(`${base}/api/v1/ota/esp32s3-n16r8/beta.json`)).status, 404);
});

