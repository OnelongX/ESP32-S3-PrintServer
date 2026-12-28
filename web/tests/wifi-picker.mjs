// Browser test for the embedded picker. All wireless networks and requests are synthetic.
import assert from 'node:assert/strict';
import { chromium } from 'playwright-core';
import { readFile, mkdir } from 'node:fs/promises';
import { join } from 'node:path';

const source = file => readFile(new URL('../../src/' + file, import.meta.url), 'utf8');
const [portal, picker, main] = await Promise.all(['wifi_portal.c', 'wifi_picker.html', 'airprint_esp.c'].map(source));
const strings = code => [...code.matchAll(/"(?:\\.|[^"\\])*"/g)].map(m => JSON.parse(m[0])).join('');
const chunk = key => strings(portal.split('static const char ' + key + '[] = ')[1].split(/;\r?\n/)[0]);
const pageParts = main.split('const char *parts[] = {')[1].split('wifi_portal_page_foot()')[0].split('wifi_picker_html,');
const browser = await chromium.launch(process.env.BROWSER_EXE ? {executablePath:process.env.BROWSER_EXE} : {channel:'chrome'});
const rows = [
  {ssid:'客厅 Wi-Fi',rssi:-44,secure:true},
  {ssid:'OnePrint Office',rssi:-61,secure:true},
  {ssid:'Guest',rssi:-78,secure:false},
  {ssid:'Studio 2F',rssi:-81,secure:true},
];
try {
  for (const [label, width, height, ap] of [['mobile',390,844,false],['portal',360,740,true],['desktop',1200,820,false]]) {
    const page = await browser.newPage({viewport:{width,height}});
    page.setDefaultTimeout(4800);
    const errors = [];
    page.on('pageerror', error => errors.push(error.message));
    const url = ap ? 'http://setup.test:8080/' : 'http://setup.test/setup';
    const form = ap ? '<h1>连接无线网络</h1><form action=/configure method=post><input type=hidden name=token value=demo>' +
      picker + '<label for=pw>Wi-Fi 密码</label><input id=pw name=password type=password><button>连接并保存</button></form>' :
      strings(pageParts[0]) + picker + strings(pageParts[1]);
    const markup = chunk('head') + chunk('shell') + form + chunk('foot');
    let reads = 0, posts = 0, pending = 0, result = ap ? rows : [], failure = false;
    await page.route('**/*', route => {
      const req = route.request(), path = new URL(req.url()).pathname;
      if (req.url() === url) return route.fulfill({contentType:'text/html; charset=utf-8',body:markup,
        headers:ap ? {'Content-Security-Policy': portal.match(/"Content-Security-Policy",\s*"([^"]+)"/)[1]} : {}});
      if (path === (ap ? '/scan-status' : '/setup/scan-status')) {
        reads++;
        if (pending > 0) {
          pending--;
          return route.fulfill({json:{state:'busy',networks:[]}});
        }
        return route.fulfill({json:{state:failure ? 'error' : 'ready',networks:result}});
      }
      if (path === (ap ? '/rescan' : '/setup/scan')) {
        assert.equal(req.method(),'POST');
        if (ap) assert.equal(req.postData(),'token=demo');
        posts++;
        if (posts === 1) { result = rows; pending = 1; }
        return route.fulfill({status:202,json:{state:'pending'}});
      }
      errors.push(path);
      return route.abort();
    });
    await page.goto(url);
    const shot = async view => {
      if (!process.env.PREVIEW_DIR) return;
      await mkdir(process.env.PREVIEW_DIR,{recursive:true});
      await page.screenshot({path:join(process.env.PREVIEW_DIR,'wifi-'+label+'-'+view+'.png')});
    };
    const pick = page.locator('#ssid-picker'), dialog = page.getByRole('dialog');
    await pick.waitFor();
    assert.deepEqual([reads,posts],[0,0]);
    await shot('start');
    await pick.click();
    if (!ap) {
      await page.locator('#wifi-bar').waitFor();
      await shot('progress');
    }
    await dialog.getByText(rows[0].ssid).waitFor();
    assert.equal(posts,ap ? 0 : 1);
    await shot('list');
    await dialog.getByText(rows[0].ssid).click();
    await page.locator('#pw').fill('example-password');
    await shot('selected');
    assert.deepEqual(await page.evaluate(()=>new FormData(document.querySelector('form')).getAll('ssid')),[rows[0].ssid]);
    const snapshot = [reads,posts];
    await pick.click();
    await dialog.getByText('Guest').click();
    assert.equal(await page.locator('#pw').inputValue(),'');
    assert.deepEqual([reads,posts],snapshot);
    await pick.click();
    if (ap) {
      await page.locator('#wifi-retry').click();
      await dialog.getByText(rows[0].ssid).waitFor();
    }
    result = [{ssid:'A & "<guest>" + \\', rssi:-40, secure:true}];
    await page.locator('#wifi-retry').click();
    await dialog.getByText(result[0].ssid).click();
    assert.equal(await page.locator('#ssid').inputValue(),result[0].ssid);
    await pick.click();
    result = [];
    await page.locator('#wifi-retry').click();
    await dialog.getByText(/未找到网络/).waitFor();
    failure = true;
    await page.locator('#wifi-retry').click();
    await dialog.getByText(/扫描失败/).waitFor();
    await page.locator('#wifi-manual').click();
    await page.locator('#ssid').fill('Hidden');
    assert.equal(await page.locator('#ssid').inputValue(),'Hidden');
    await page.locator('#wifi-mode').click();
    await page.keyboard.press('Escape');
    await dialog.waitFor({state:'hidden'});
    assert.equal(await page.locator('#ssid').inputValue(),'Hidden');
    assert.ok(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
    assert.deepEqual(errors,[]);
    console.log(label,'PASS picker, cached/empty scan, rescan, network selection, escaping, fallback and close');
    await page.close();
  }
  // Exercise the actual waiting script and shared landing page on a synthetic AP.
  const waiting = strings(main.split('static const char setup_wait[] =')[1].split('static void setup_result_page')[0]);
  const success = strings(portal.split('snprintf(html, capacity,')[1].split('ip, ip);')[0]
    .replaceAll('WIFI_SETUP_IP','"192.168.4.1"')).replaceAll('%s','192.168.3.151');
  const wrap = body => chunk('head') + chunk('shell') + body + chunk('foot');
  for (const saved of [true,false]) {
    const page = await browser.newPage({viewport:{width:390,height:844}});
    const origin = 'http://192.168.4.1', landing = 'http://192.168.3.151/';
    let checks = 0, visits = 0;
    await page.route('**/*', route => {
      const req = route.request();
      if (req.url() === origin+'/setup/result') {
        if (req.method() === 'HEAD') {
          checks++;
          if (checks === 1) return route.abort('connectionreset');
          return route.fulfill({status:checks === 2 ? 202 : 200,body:''});
        }
        const body = checks < 3 ? waiting : saved ? success : '<a href=/setup>返回配网重试</a>';
        return route.fulfill({contentType:'text/html; charset=utf-8',body:wrap(body)});
      }
      if (req.url() === landing) {
        visits++;
        return route.fulfill({contentType:'text/html',body:'<main>OnePrint</main>'});
      }
      return route.abort();
    });
    await page.goto(origin+'/setup/result');
    await page.locator('#progress').waitFor();
    if (saved) {
      await page.locator('#lan').waitFor({timeout:8000});
      assert.equal(await page.locator('#lan').innerText(),'192.168.3.151');
      assert.equal(await page.getByText('192.168.4.1',{exact:true}).getAttribute('href'),origin+'/');
      if (process.env.PREVIEW_DIR) await page.screenshot({path:join(process.env.PREVIEW_DIR,'wifi-success.png')});
      await page.waitForURL(landing,{timeout:4500});
    } else {
      await page.getByText('返回配网重试').waitFor({timeout:8000});
      assert.equal(page.url(),origin+'/setup/result');
    }
    assert.equal(checks,3);
    assert.equal(visits,saved ? 1 : 0);
    await page.close();
  }
  console.log('PASS channel interruption, pending, landing on saved IP only');
} finally {
  await browser.close();
}
