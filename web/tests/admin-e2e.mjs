// Admin console e2e: headless Chromium against a local control server.
// Covers the real login form, the first-login password change, navigation and
// the firmware/devices panels. Exits 0 with a SKIP line when no browser exists.
import { chromium } from 'playwright-core';
import { createHash } from 'node:crypto';
import { mkdtemp, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { control } from '../../server/oneprint-control/server.js';

const hash = x => createHash('sha256').update(x).digest('hex');
const bootstrap = 'bootstrap-test-password';
const replacement = 'replacement-test-password-123';
const port = 18917, base = `http://127.0.0.1:${port}`;

async function launch() {
  for (const opts of [{ channel: 'msedge' }, { channel: 'chrome' }]) {
    try { return await chromium.launch({ ...opts, headless: true }); } catch { /* next */ }
  }
  return null;
}

const dir = await mkdtemp(join(tmpdir(), 'oneprint-console-'));
const app = control({ dbPath: join(dir, 'db'), adminHash: hash(bootstrap), dataDir: dir, adminOrigin: base });
await new Promise(r => app.listen(port, '127.0.0.1', r));
const browser = await launch();
if (!browser) {
  console.log('SKIP admin console e2e: no Chromium browser installed');
  await new Promise(r => app.close(r));
  await rm(dir, { recursive: true, force: true });
  process.exit(0);
}
const context = await browser.newContext();
const page = await context.newPage();
const errors = [];
page.on('pageerror', e => errors.push(String(e)));
// The session probe before login answers 401 by design.\npage.on('console', m => { if (m.type() === 'error' && !/status of 401/.test(m.text())) errors.push(m.text()); });
try {
  await page.goto(base + '/control/', { waitUntil: 'networkidle' });
  await page.locator('#login-panel').waitFor({ state: 'visible', timeout: 10000 });
  console.log('step: login panel visible');
  await page.fill('#password', bootstrap);
  await page.click('#login button[type=submit]');
  console.log('step: submitted login');
  await page.locator('#new-password').waitFor({ state: 'visible', timeout: 10000 });
  console.log('step: password form visible');
  await page.fill('#current-password', bootstrap);
  await page.fill('#new-password', replacement);
  await page.fill('#confirm-password', replacement);
  await page.click('#password-form button[type=submit]');
  // A password change invalidates all sessions: log in again with the new one.
  await page.locator('#login-panel').waitFor({ state: 'visible', timeout: 10000 });
  await page.fill('#password', replacement);
  await page.click('#login button[type=submit]');
  await page.locator('#sidebar').waitFor({ state: 'visible', timeout: 10000 });
  console.log('step: workspace visible');
  for (const label of ['设备概览', '设备管理', '更新管理', '驱动管理', '固件管理']) {
    if (!(await page.locator('nav a', { hasText: label }).count())) throw Error('missing nav item: ' + label);
  }
  await page.click('nav a[data-view="firmware"]');
  await page.locator('#firmware-upload').waitFor({ state: 'visible', timeout: 8000 });
  await page.locator('#hp-firmware').waitFor({ state: 'attached', timeout: 8000 });
  await page.click('nav a[data-view="devices"]');
  await page.locator('[data-panel="devices"]').waitFor({ state: 'visible', timeout: 8000 });
  if (errors.length) throw Error('page errors: ' + errors.join(' | '));
  console.log('PASS admin console: login, first-login password change, navigation, firmware upload form and devices panel');
} catch (e) {
  await page.screenshot({ path: join(tmpdir(), 'admin-e2e-fail.png'), fullPage: true }).catch(() => {});
  throw e;
} finally {
  await context.close();
  await browser.close();
  await new Promise(r => app.close(r));
  await rm(dir, { recursive: true, force: true });
}
