// End-to-end test of the web UI in headless Chrome, against the host build of
// the server (host/airprint_host, emulated scanner, jobs to host/out/job-N.prn):
// upload a PDF and print it, scan, a button scan that two browsers receive,
// Process (rotate, ID card, PDF export) and the phone layout. Screenshots go
// to host/out/ui-*.png.
//
//   BASE=http://localhost:8641 SERVER_PID=<pid> node tests/e2e.mjs
import { chromium } from 'playwright-core';
import assert from 'node:assert/strict';
import { existsSync, readdirSync } from 'node:fs';

const BASE = process.env.BASE || 'http://localhost:8641';
const PID = Number(process.env.SERVER_PID || 0);
const OUT = new URL('../../host/out/', import.meta.url).pathname;
// CUPS's samples (gzipped there; run_tests.sh unpacks them)
const DOC = `${OUT}e2e/document-a4.pdf`;
const PHOTO = `${OUT}e2e/color.jpg`;

const errors = [];
function watch(page, name) {
  page.on('pageerror', (e) => errors.push(`${name}: ${e.message}`));
  page.on('console', (m) => m.type() === 'error' && errors.push(`${name} console: ${m.text()}`));
}
const step = (s) => console.log(`- ${s}`);
const shot = (page, name) => page.screenshot({ path: `${OUT}ui-${name}.png` });
const jobs = () => (existsSync(OUT) ? readdirSync(OUT).filter((f) => /^job-\d+\.prn$/.test(f)) : []);

async function launchBrowser() {
  for (const channel of ['chrome', 'msedge']) {
    try { return await chromium.launch({ channel, headless: true }); } catch { /* next */ }
  }
  return null;
}
const browser = await launchBrowser();
if (!browser) {
  console.log('SKIP web e2e: no Chromium browser (install Chrome or Edge)');
  process.exit(0);
}
try { await fetch(BASE + '/', { signal: AbortSignal.timeout(3000) }); } catch {
  console.log('SKIP web e2e: no server at ' + BASE);
  await browser.close();
  process.exit(0);
}
let page;
try {
  const ctx = await browser.newContext({ viewport: { width: 1280, height: 860 } });
  page = await ctx.newPage();
  watch(page, 'desktop');

  await page.goto(BASE + '/');
  await page.getByRole('heading', { name: '工作台' }).waitFor();
  await page.locator('main').getByText('打印桥在线').waitFor();
  await page.locator('main a[href="#/printer"]').click();
  await page.getByRole('heading', { name: /Canon MG2500/ }).waitFor();
  await page.locator('main a[href="#/printers"]').click();
  await page.getByText('黑色', { exact: true }).first().waitFor();
  step('printer page: live state over /events');
  await shot(page, 'printer');

  // Files: upload a PDF and a photo
  await page.click('a[href="#/files"]');
  await page.locator('input[type=file][multiple]').setInputFiles([DOC, PHOTO]);
  await page.locator('.tile', { hasText: 'document-a4.pdf' }).waitFor();
  await page.locator('.tile', { hasText: 'color.jpg' }).waitFor();
  await page.locator('.tile img').first().waitFor();
  step('files: PDF and image uploaded, with thumbnails');
  await shot(page, 'files');

  // print the PDF at 300 dpi, pages 1-2, two copies of page... keep it quick: 1-2
  const before = jobs().length;
  await page.locator('.tile', { hasText: 'document-a4.pdf' }).getByRole('button', { name: '打印', exact: true }).click();
  await page.locator('canvas.sheet').waitFor();
  await page.getByPlaceholder(/留空打印全部 \d+ 页/).fill('1-2');
  await page.getByRole('button', { name: '快速 · 300 dpi' }).click();
  await page.locator('.modal').getByRole('button', { name: 'A4', exact: true }).click();
  await shot(page, 'print-dialog');
  await page.locator('footer').getByRole('button', { name: /^打印/ }).click();
  await page.getByText(/「document-a4\.pdf」已打印 2 页/).waitFor({ timeout: 120000 });
  assert.equal(jobs().length, before + 1, 'one job written by the server');
  step('print: 2 pages at 300 dpi sent as URF over IPP');

  // print the photo in colour at 600 dpi, fit
  await page.locator('.tile', { hasText: 'color.jpg' }).getByRole('button', { name: '打印', exact: true }).click();
  await page.locator('canvas.sheet').waitFor();
  await page.getByRole('button', { name: '标准 · 600 dpi' }).click();
  await page.locator('footer').getByRole('button', { name: /^打印/ }).click();
  await page.getByText(/「color\.jpg」已打印 1 页/).waitFor({ timeout: 180000 });
  step('print: photo at 600 dpi');

  // scan from the page (kept, 150 dpi)
  await page.click('a[href="#/scanner"]');
  await page.getByRole('button', { name: '150 dpi' }).click();
  await page.getByRole('button', { name: /^A4$/ }).click();
  await page.getByRole('button', { name: /^开始扫描$/ }).click();
  await page.locator('.beam').waitFor();
  await page.waitForTimeout(1500);
  await shot(page, 'scanning');
  await page.getByText('扫描件已保存到本地文件').waitFor({ timeout: 120000 });
  await page.getByRole('button', { name: '打印副本' }).waitFor();
  step('scan: live preview, saved to Files');
  await shot(page, 'scanned');

  // the button: a second browser (its own IndexedDB) and a second tab both get it
  const ctx2 = await browser.newContext({ viewport: { width: 1000, height: 800 } });
  const other = await ctx2.newPage();
  watch(other, 'second browser');
  await other.goto(BASE + '/#/scanner');
  await other.getByText('打印桥在线').waitFor();
  const tab2 = await ctx.newPage();
  watch(tab2, 'second tab');
  await tab2.goto(BASE + '/#/files');
  await tab2.getByText('打印桥在线').waitFor();
  const scanCount = (pg) =>
    pg.evaluate(async () => {
      const all = await new Promise((res) => {
        const r = indexedDB.open('printer-web');
        r.onsuccess = () => {
          const q = r.result.transaction('files').objectStore('files').getAll();
          q.onsuccess = () => res(q.result);
        };
      });
      return all.filter((f) => f.source === 'scan').length;
    });
  const scansBefore = await scanCount(page);
  if (PID) {
    process.kill(PID, 'SIGUSR1');
    await other.getByText(/由打印桥按键启动/).waitFor({ timeout: 20000 });
    await other.waitForTimeout(1500);
    await shot(other, 'button-scan');
    await other.getByText('扫描件已保存到本地文件').waitFor({ timeout: 120000 });
    let counts = 0;
    for (let i = 0; i < 20 && counts <= scansBefore; i++) {
      await page.waitForTimeout(500);
      counts = await scanCount(page);
    }
    await page.waitForTimeout(3000); // a second save would show by now
    counts = await scanCount(page);
    assert.equal(counts, scansBefore + 1, 'two tabs of one browser save the button scan once');
    step('button scan: shown live and saved by a second browser, once per browser');
  }

  // Process: the scan and the PDF, rotate, ID card, export
  await page.bringToFront();
  await page.click('a[href="#/process"]');
  await page.getByRole('button', { name: '从本地文件添加' }).first().click();
  await page.locator('.modal .tile', { hasText: 'document-a4.pdf' }).click();
  await page.locator('.modal .tile', { hasText: /扫描件 \d{4}/ }).first().click();
  await page.getByRole('button', { name: /^添加 2 个文件/ }).click();
  await page.locator('.item').nth(3).waitFor();
  await page.locator('.item').first().getByRole('button', { name: '向右旋转' }).click();
  await page.getByRole('button', { name: '证件复印' }).first().click();
  await page.locator('.modal').getByRole('button', { name: '从本地文件选择', exact: true }).first().click();
  await page.locator('.modal .tile', { hasText: 'color.jpg' }).click();
  await page.locator('.slot img').first().waitFor();
  await page.waitForTimeout(800);
  await shot(page, 'card');
  await page.getByRole('button', { name: '完成', exact: true }).click();
  await page.waitForTimeout(1500);
  await shot(page, 'process');
  await page.getByRole('button', { name: '保存为 PDF' }).click();
  await page.getByText(/已将「文档 .*\.pdf」保存到本地文件/).waitFor({ timeout: 120000 });
  step('process: rotated pages + ID card exported as a PDF');

  // the exported PDF opens in the viewer and in the print dialog
  await page.click('a[href="#/files"]');
  await page.locator('.tile', { hasText: /文档 \d{4}/ }).first().locator('.thumb').click();
  await page.locator('canvas.page').nth(5).waitFor({ timeout: 30000 });
  await shot(page, 'viewer');
  await page.keyboard.press('Escape');

  // Files: grouped by day; pick files in order -> one PDF; delete several
  await page.click('a[href="#/files"]');
  await page.getByRole('heading', { name: /^今天/ }).waitFor();
  await page.getByRole('button', { name: '选择', exact: true }).click();
  await page.locator('.tile', { hasText: 'color.jpg' }).locator('.thumb').click();
  await page.locator('.tile', { hasText: 'document-a4.pdf' }).locator('.thumb').click();
  await page.getByText('已选 2 个文件').waitFor();
  await shot(page, 'files-select');
  const before2 = await page.locator('.tile').count();
  await page.locator('.bulk').getByRole('button', { name: '保存为 PDF' }).click();
  // (an earlier export's toast may still show: wait for the file itself)
  await page.waitForFunction((n) => document.querySelectorAll('.tile').length === n, before2 + 1, { timeout: 120000 });
  const merged = await page.evaluate(async () => {
    const all = await new Promise((res) => {
      const r = indexedDB.open('printer-web');
      r.onsuccess = () => {
        const q = r.result.transaction('files').objectStore('files').getAll();
        q.onsuccess = () => res(q.result);
      };
    });
    return all.filter((f) => f.source === 'process').sort((a, b) => b.created - a.created)[0];
  });
  assert.equal(merged.pages, 5, 'photo (1 page) + PDF (4 pages) in one PDF');
  // a file from yesterday gets its own group
  await page.evaluate(async () => {
    await new Promise((res) => {
      const r = indexedDB.open('printer-web');
      r.onsuccess = () => {
        const st = r.result.transaction('files', 'readwrite').objectStore('files');
        const q = st.getAll();
        q.onsuccess = () => {
          const f = q.result.find((x) => x.name === 'color.jpg');
          f.created -= 86400000;
          st.put(f).onsuccess = res;
        };
      };
    });
  });
  await page.reload();
  await page.getByRole('heading', { name: /^昨天/ }).waitFor();
  await shot(page, 'files-days');
  // select the whole of today, then delete it
  await page.getByRole('button', { name: /选择今天的全部文件/ }).click();
  const today = await page.locator('section.day').first().locator('.tile').count();
  await page.getByText(`已选 ${today} 个文件`).waitFor();
  page.once('dialog', (d) => d.accept());
  await page.locator('.bulk').getByRole('button', { name: '删除' }).click();
  await page.getByText(`已删除 ${today} 个文件`).waitFor();
  assert.equal(await page.getByRole('heading', { name: /^今天/ }).count(), 0);
  await page.getByRole('heading', { name: /^昨天/ }).waitFor();
  step('files: by day; picked files -> one PDF in order; a whole day selected and deleted');

  // phone
  const phone = await browser.newContext({
    viewport: { width: 390, height: 844 },
    deviceScaleFactor: 2,
    isMobile: true,
    hasTouch: true,
  });
  const mp = await phone.newPage();
  watch(mp, 'phone');
  await mp.goto(BASE + '/');
  await mp.locator('main .desk').waitFor();
  await mp.locator('main').getByText('打印桥在线').waitFor();
  await shot(mp, 'phone-home');
  await mp.getByRole('link', { name: /网页扫描/ }).click();
  await mp.getByRole('button', { name: /^开始扫描$/ }).waitFor();
  await shot(mp, 'phone-scanner');
  await mp.getByRole('link', { name: '首页' }).click();
  await mp.locator('main .desk').waitFor();
  await mp.getByRole('link', { name: /文件打印/ }).click();
  await mp.getByRole('heading', { name: /Canon MG2500/ }).waitFor();
  await shot(mp, 'phone-printer');
  step('phone: workbench first, then a section with bottom navigation');

  assert.deepEqual(errors, [], 'no page errors');
  console.log('e2e: all passed');
} catch (e) {
  if (page) await shot(page, 'failure').catch(() => {});
  console.log('errors seen:', errors);
  throw e;
} finally {
  await browser.close();
}
