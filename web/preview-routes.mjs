import { chromium } from 'playwright-core';
const edge = 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe';
const browser = await chromium.launch({ executablePath: edge, headless: true });
const routes = ['/', '/#/scan', '/#/files', '/#/process', '/#/settings', '/#/firmware'];
try {
  for (const r of routes) {
    const page = await browser.newPage({ viewport: { width: 390, height: 844 } });
    const bad = [];
    page.on('response', x => { if (x.status() >= 400) bad.push(x.status() + ' ' + x.url().replace('http://192.168.3.151','')); });
    page.on('pageerror', e => bad.push('js: ' + e.message));
    try {
      await page.goto('http://192.168.3.151' + r, { waitUntil: 'networkidle', timeout: 20000 });
      await page.waitForTimeout(800);
      const title = await page.title();
      console.log(r, '->', JSON.stringify(bad.slice(0,4)), title);
    } catch (e) { console.log(r, 'FAIL', e.message.slice(0,80)); }
    await page.close();
  }
} finally { await browser.close(); }
