import { chromium } from 'playwright-core';
const edge = 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe';
const browser = await chromium.launch({ executablePath: edge, headless: true });
try {
  const page = await browser.newPage({ viewport: { width: 390, height: 844 } });
  await page.goto('http://192.168.3.151/#/settings', { waitUntil: 'networkidle', timeout: 20000 });
  await page.waitForTimeout(1500);
  await page.screenshot({ path: 'settings-preview.png', fullPage: true });
  console.log('saved');
} finally { await browser.close(); }
