// Standalone board UI in a browser. All requests, including OTA, are mocked.
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdir, mkdtemp, readFile, rm, rmdir } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { chromium } from 'playwright-core';

const root = 'http://oneprint.test';
const cloud = 'https://oneprint.cloud';
const target = 'esp32s3-n16r8';
const release = {version: '0.3.32-queue', size: 4240, sha256: '1'.repeat(64)};
release.url = `${cloud}/ota/v1/${target}/${release.sha256}.espota`;
const signed = Buffer.alloc(release.size);
signed.write('ESPSIGN1');
signed.write(release.version, 8);
const generated = await mkdtemp(join(tmpdir(), 'oneprint-ota-page-'));
let browser;
try {
  execFileSync(process.env.PYTHON || 'python3', [
    fileURLToPath(new URL('../../tools/gen_ota_page.py', import.meta.url)), generated,
  ], {stdio: 'inherit'});
  const html = await readFile(join(generated, 'ota_page.html'));
  const cspHeader = await readFile(join(generated, 'ota_page_csp.h'), 'utf8');
  const csp = JSON.parse(cspHeader.slice('#define OTA_PAGE_CSP '.length));
  browser = await chromium.launch(process.env.BROWSER_EXE
    ? {executablePath: process.env.BROWSER_EXE} : {channel: 'chrome'});
  for (const [name, width, height, colorScheme] of [
    ['desktop', 1280, 900, 'light'], ['mobile', 390, 844, 'light'], ['dark', 390, 844, 'dark'],
  ]) {
    const page = await browser.newPage({viewport: {width, height}, colorScheme});
    const errors = [], uploads = [], unexpected = [];
    let guard = 'locked', verify = 'valid', slot = 'ota_0', version = '0.3.31-queue';
    let absent = name === 'dark', tokenNeeded = false, checked = 0, confirms = true;
    page.on('pageerror', e => errors.push(e.message));
    page.on('console', m => { if (m.type() === 'error' && !/Failed to load resource/.test(m.text())) errors.push(m.text()); });
    page.on('dialog', async d => {
      if (d.type() === 'prompt') await d.accept('demo-token');
      else if (confirms) await d.accept();
      else await d.dismiss();
    });
    await page.route('**/*', async route => {
      const url = new URL(route.request().url());
      if (url.origin === root && route.request().method() === 'GET' && url.pathname === '/update') {
        return route.fulfill({contentType: 'text/html; charset=utf-8', body: html, headers: {
          'Content-Security-Policy': csp, 'X-Content-Type-Options': 'nosniff',
        }});
      }
      if (url.origin === root && url.pathname === '/update/status') {
        return route.fulfill({status: absent ? 503 : 200, contentType: 'text/plain', body: `${version}\n${slot}\n${verify}\n${guard}\n`});
      }
      if (url.href === `${cloud}/api/v1/ota/${target}/stable.json`) {
        checked++;
        const body = JSON.stringify({schema: 1, target, channel: 'stable', release});
        return route.fulfill({body, headers: {'Content-Length': String(Buffer.byteLength(body)), 'Access-Control-Allow-Origin': '*'}});
      }
      if (url.href === release.url) return route.fulfill({body: signed, headers: {
        'Content-Length': String(signed.length), 'Access-Control-Allow-Origin': '*',
      }});
      if (url.origin === root && route.request().method() === 'POST') {
        const r = route.request();
        uploads.push([url.pathname, r.postDataBuffer()]);
        assert.equal(r.headers()['content-type'], 'application/octet-stream');
        if (tokenNeeded && r.headers()['x-print-token'] !== 'demo-token') {
          return route.fulfill({status: 401, body: '需要访问口令'});
        }
        if (url.pathname === '/update') {
          return route.fulfill({status: 403, body: '验证码已过期。'});
        }
        assert.equal(url.pathname, '/update/signed');
        slot = 'ota_1'; verify = 'pending'; version = release.version;
        return route.fulfill({status: 202, body: '正在重启'});
      }
      unexpected.push(url.pathname);
      await route.abort('connectionreset');
    });
    await page.goto(root + '/update');
    await page.getByRole('heading', {name: '固件更新', exact: true}).waitFor();
    if (absent) {
      await page.getByText('暂未连接', {exact: true}).waitFor();
      assert.equal(await page.locator('#version').textContent(), '—');
      assert.ok(await page.locator('#check').isDisabled());
      absent = false;
    }
    await page.getByText('设备在线', {exact: true}).waitFor();
    assert.equal(await page.locator('#version').textContent(), version);
    assert.equal(await page.locator('#code-field').isVisible(), false);
    assert.equal(await page.getByRole('link', {name: '返回工作台'}).getAttribute('href'), '/#/');
    assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
    assert.equal(await page.locator('body').evaluate(el => getComputedStyle(el).backgroundColor),
      colorScheme === 'dark' ? 'rgb(16, 18, 22)' : 'rgb(242, 246, 243)');
    if (process.env.PREVIEW_DIR) {
      await mkdir(process.env.PREVIEW_DIR, {recursive: true});
      await page.screenshot({path: join(process.env.PREVIEW_DIR, `ota-${name}.png`), fullPage: true});
    }
    assert.deepEqual(unexpected, [], 'OTA needs only the document and device status');
    if (name === 'dark') { assert.deepEqual(errors, []); await page.close(); continue; }
    const go = page.getByRole('button', {name: '上传并更新'});
    const file = page.locator('#image');
    await file.setInputFiles({name: 'test.bin', mimeType: 'application/octet-stream', buffer: Buffer.from('fake image')});
    await page.locator('#code-field').waitFor();
    await page.locator('#code').fill('12345678');
    assert.ok(await go.isDisabled());
    guard = 'armed';
    await page.getByText('已解锁', {exact: true}).waitFor();
    await go.click();
    await page.getByText('验证码已过期。').waitFor();
    assert.deepEqual(uploads[0], ['/update', Buffer.from('12345678fake image')]);
    if (name === 'desktop') {
      await page.getByRole('button', {name: '检查官方更新'}).click();
      const install = page.getByRole('button', {name: '下载并安装'});
      await install.waitFor();
      assert.equal(checked, 1);
      assert.equal(uploads.length, 1);
      confirms = false;
      await install.click();
      await page.getByText('已取消更新。').waitFor();
      assert.equal(uploads.length, 1);
      confirms = true;
      tokenNeeded = true;
      await install.click();
      await page.getByText('新版已启动，等待设备确认…').waitFor();
      assert.equal(uploads.length, 3);
      assert.deepEqual(uploads[2], ['/update/signed', signed]);
    } else {
      absent = true;
      await page.getByText('暂未连接', {exact: true}).waitFor();
      absent = false;
      await page.getByText('设备在线', {exact: true}).waitFor();
      const older = Buffer.from(signed);
      older.write('0.3.30-queue', 8);
      await file.setInputFiles({name: 'older.espota', mimeType: 'application/octet-stream', buffer: older});
      await page.getByText(/目标版本 0\.3\.30-queue 不高于当前 0\.3\.31-queue/).waitFor();
      assert.equal(await page.locator('#code-field').isVisible(), false);
      assert.ok(await go.isDisabled());
      assert.equal(uploads.length, 1);
      await file.setInputFiles({name: 'test.espota', mimeType: 'application/octet-stream', buffer: signed});
      await page.getByText('已选择签名包，可以上传到设备校验。').waitFor();
      assert.equal(await page.locator('#code-field').isVisible(), false);
      await go.click();
      await page.getByText('新版已启动，等待设备确认…').waitFor();
      assert.deepEqual(uploads[1], ['/update/signed', signed]);
    }
    verify = 'valid'; guard = 'locked';
    await page.getByText(/设备已确认新固件/).waitFor();
    assert.ok(await go.isDisabled());
    assert.deepEqual(errors, []);
    await page.close();
  }
  console.log('PASS standalone OTA desktop, mobile and dark mode; offline, raw lock, consent, authorization retry and confirmed boot');
} finally {
  await browser?.close();
  for (const name of ['ota_page.html', 'ota_page_csp.h']) await rm(join(generated, name), {force: true});
  await rmdir(generated);
}