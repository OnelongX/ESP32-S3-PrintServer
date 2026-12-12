// Render the device setup page (and the web UI) to PNG for a quick look.
import { chromium } from 'playwright-core';

const edge = 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe';
const browser = await chromium.launch({ executablePath: edge, headless: true });
try {
  const page = await browser.newPage({ viewport: { width: 390, height: 844 } });
  await page.goto('http://192.168.3.151/setup', { waitUntil: 'networkidle', timeout: 20000 });
  await page.screenshot({ path: 'setup-preview.png', fullPage: true });
  await page.goto('http://192.168.3.151/', { waitUntil: 'networkidle', timeout: 20000 });
  await page.screenshot({ path: 'ui-preview.png', fullPage: false });
  console.log('saved setup-preview.png and ui-preview.png');
} finally {
  await browser.close();
}
