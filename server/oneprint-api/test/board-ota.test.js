import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';

function decodeCString(s) {
  let out = '';
  for (let i = 0; i < s.length; i++) {
    if (s[i] !== '\\') { out += s[i]; continue; }
    const c = s[++i];
    out += ({ n: '\n', r: '\r', t: '\t', '0': '\0', '\\': '\\', '"': '"' }[c] ?? c);
  }
  return out;
}
// The firmware source may be checked out with CRLF on Windows.
const c = (await readFile(new URL('../../../src/web_ota.c', import.meta.url), 'utf8')).replaceAll('\r\n', '\n');
const part = /static const char script\[\] =([\s\S]*?)\n\nbool web_ota_http/.exec(c);
assert.ok(part);
const js = [...part[1].matchAll(/"((?:\\.|[^"\\])*)"/g)].map(m => decodeCString(m[1])).join('');
test('whole served update script parses', () => assert.doesNotThrow(() => new Function(js)));
const helper = /\/\* Online OTA helpers \*\/([\s\S]*?)\/\* End online OTA helpers \*\//.exec(js)?.[1];
assert.ok(helper);
function load(fetch) {
  return new Function('fetch', 'AbortSignal', 'TextDecoder', 'Uint8Array', `${helper};return {onlineCheck,onlinePackage};`)(fetch, AbortSignal, TextDecoder, Uint8Array);
}
const root = 'https://oneprint.cloud', target = 'esp32s3-n16r8';
const hash = '1'.repeat(64), pkg = { version:'0.3.32-queue', size:4240, sha256:hash, url:`${root}/ota/v1/${target}/${hash}.espota` };
const index = release => JSON.stringify({schema:1,target,channel:'stable',release});
const response = bytes => new Response(bytes, {headers:{'content-length':String(typeof bytes === 'string' ? Buffer.byteLength(bytes) : bytes.byteLength)}});

test('update page checks exact OTA index and only offers newer versions', async () => {
  for (const [release, expected] of [[pkg,pkg.version],[null,undefined],[{...pkg,version:'0.3.31-other'},undefined]]) {
    const api=load(async (url,opts)=>{assert.equal(url,`${root}/api/v1/ota/${target}/stable.json`);assert.equal(opts.credentials,'omit');assert.equal(opts.redirect,'error');return response(index(release));});
    assert.equal((await api.onlineCheck('0.3.31-queue'))?.version,expected);
  }
});

test('update page rejects external URL and truncated or wrong-version packages', async () => {
  const invalid=load(async()=>response(index({...pkg,url:'https://other.invalid/p.espota'})));
  await assert.rejects(()=>invalid.onlineCheck('0.3.31-queue'));
  const bytes=Buffer.alloc(pkg.size);bytes.write('ESPSIGN1');bytes.write(pkg.version,8);
  for(const [body,pass] of [[bytes,true],[bytes.subarray(0,-1),false],[Buffer.alloc(pkg.size),false]]){
    const api=load(async(url,opts)=>{assert.equal(url,pkg.url);assert.equal(opts.credentials,'omit');return response(body);});
    if(pass)assert.equal((await api.onlinePackage(pkg)).byteLength,pkg.size);else await assert.rejects(()=>api.onlinePackage(pkg));
  }
});
