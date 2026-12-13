import assert from 'node:assert/strict';
import { createHash, randomBytes } from 'node:crypto';
import { createServer } from 'node:http';
import { chromium } from 'playwright-core';
import { control } from '../../server/oneprint-control/server.js';
import { driverSpecs, identityFor } from '../../server/oneprint-control/driver-check.js';

// Disposable, loopback-only service. Never use production credentials or devices.
let now = Date.now();
const bootstrap = randomBytes(32).toString('hex');
const password = randomBytes(24).toString('hex');
const token = randomBytes(32).toString('hex');
const spec=driverSpecs['canon-g3010-ivec'];
const refs={'canon-g3010-ivec':{signature:spec.signature,ppdSha256:'a'.repeat(64),outputSha256:'b'.repeat(64)}};
const hash = text => createHash('sha256').update(text).digest('hex');
// Run the real control service on an ephemeral port; a separate fixture listener
// forwards requests so the real admin Origin check can use that listener's URL.
let app;
const listener = createServer((req, res) => app.emit('request', req, res));
await new Promise(resolve => listener.listen(0, '127.0.0.1', resolve));
const origin = `http://127.0.0.1:${listener.address().port}`;
app = control({ dbPath: ':memory:', adminOrigin: origin, adminHash: hash(bootstrap), now: () => now, references:()=>refs, convert:async()=>Buffer.from('synthetic invalid converter output') });
await new Promise(resolve => app.listen(0, '127.0.0.1', resolve));
// Registration has been unconditional since 0.4.x: the device is enrolled by its
// first POST, so the answer is 200 (202 was the old "pending approval" reply).
const register = async () => assert.equal((await fetch(`${origin}/api/v1/control/register`, {
  method: 'POST', headers: { Authorization: `Bearer ${token}`, 'Content-Type': 'application/json' }, body: '{}',
})).status, 200);
let browser;
try {
  await register();
  browser = await chromium.launch({ executablePath: process.env.BROWSER_EXE, headless: true });
  const page = await browser.newPage({ viewport: { width: 390, height: 844 } });
  page.setDefaultTimeout(8000);
  const errors = [];
  page.on('pageerror', error => errors.push(error.message));
  // CUPS failing or serving an HTML gateway error must not affect devices.
  let cupsFailure = true, cupsReads = 0;
  await page.route('**/api/v1/control/admin/cups', async route => {
    cupsReads++;
    if (cupsFailure) await route.fulfill({ status: 502, contentType: 'text/html', body: 'Gateway unavailable' });
    else await route.continue();
  });
  await page.goto(`${origin}/control/`);
  const login = async secret => {
    await page.locator('#password').fill(secret);
    await page.locator('#login button').click();
  };
  await login(bootstrap);
  await page.locator('#current-password').fill(bootstrap);
  await page.locator('#new-password').fill(password);
  await page.locator('#confirm-password').fill(password);
  await page.locator('#password-form button[type=submit]').click();
  await login(password);
  const pending = page.locator('#pending article');
  await pending.getByText('等待确认', { exact: false }).waitFor();
  assert.equal(cupsReads, 0);
  const ref = await pending.locator('strong').textContent();
  await page.getByRole('link', { name: 'CUPS 转换与适配' }).click();
  await page.locator('#cups-sync').getByText('CUPS 状态刷新失败', { exact: false }).waitFor();
  await page.getByRole('link', { name: '设备概览' }).click();
  now += 90000;
  await page.locator('#refresh').click();
  await pending.getByText('暂未联系', { exact: false }).waitFor();
  assert.equal(await pending.locator('strong').textContent(), ref);
  assert.equal(await pending.getByRole('button').isDisabled(), true);
  await register();
  await page.locator('#refresh').click();
  await pending.getByText('等待确认', { exact: false }).waitFor();
  assert.equal(await pending.getByRole('button').isEnabled(), true);
  // The service still enforces freshness if the device drops off after render.
  now += 90000;
  await pending.getByRole('button').click();
  await page.locator('#status').getByText('设备暂未联系', { exact: false }).waitFor();
  await pending.getByText('暂未联系', { exact: false }).waitFor();
  await register();
  await page.locator('#refresh').click();
  await pending.getByText('等待确认', { exact: false }).waitFor();
  await pending.getByRole('button').click();
  await page.locator('#devices article h3').getByText(ref, { exact: false }).waitFor();
  assert.equal(await pending.count(), 0);
  const badge=page.locator('#devices .adaptation-badge');
  await badge.getByText('等待首次上报',{exact:true}).waitFor();
  const printer={vid:0x04a9,pid:0x183b,mfg:'Canon',mdl:'G3810',cmd:'IVEC',driver:'canon-g3010-ivec'};
  printer.identity=identityFor(printer);
  const report={version:'0.3.48',uptime:15,heap:70000,rssi:-40,otaValid:true,allowOta:false,allowProfile:false,printer,
    print:'idle',scan:'idle',boot:'1'.repeat(32),usbGeneration:1,probe:{hash:spec.hash,bytes:spec.bytes},result:null,
    diagnostics:{capacity:32,overwritten:0,claimed:true,vid:printer.vid,pid:printer.pid,driver:printer.driver,events:[]}};
  const poll=async r=>{now+=30000;assert.equal((await fetch(origin+'/api/v1/control/poll',{
    method:'POST',headers:{Authorization:'Bearer '+token,'Content-Type':'application/json'},body:JSON.stringify(r)})).status,200);};
  await poll(report);
  await page.locator('#refresh').click();
  await badge.getByText('软件交叉校验通过',{exact:true}).waitFor();
  await page.locator('.adaptation').getByText('软件校验不代表已打印成功',{exact:false}).waitFor();
  now+=90000;
  await page.locator('#refresh').click();
  await badge.getByText('历史快照（离线）',{exact:true}).waitFor();
  assert.equal(await page.locator('.adaptation').getByRole('button').count(),0);
  await poll({...report,probe:{...report.probe,bytes:1}});
  await page.locator('#refresh').click();
  await badge.getByText('需要检查证据冲突',{exact:true}).waitFor();
  await poll(report);
  await page.locator('#refresh').click();
  await badge.getByText('软件交叉校验通过',{exact:true}).waitFor();
  cupsFailure = false;
  await page.getByRole('link', { name: 'CUPS 转换与适配' }).click();
  await page.locator('#cups').getByText('暂无在线转换作业。').waitFor();
  const unmatched={...printer,driver:''};
  await poll({...report,printer:unmatched,diagnostics:{...report.diagnostics,driver:''},cupsFallback:true,probe:null});
  const conversion=await fetch(origin+'/api/v1/control/cups',{
    method:'POST',headers:{Authorization:'Bearer '+token,'Content-Type':'application/pdf',
      'X-Printer-Identity':unmatched.identity,'X-Device-Boot':report.boot,'X-USB-Generation':String(report.usbGeneration)},
    body:'%PDF-1.4 loopback test',
  });
  assert.equal(conversion.status,502);
  assert.deepEqual(await conversion.json(),{error:'conversion_failed'});
  await page.locator('#refresh-cups').click();
  await page.locator('#cups .conversion-error').getByText('转换输出未通过格式或长度检查，已阻止发送。',{exact:false}).waitFor();
  assert.ok(!(await page.locator('#cups').textContent()).includes('synthetic invalid converter output'));
  assert.equal(await page.locator('#cups').getByText('作业编号：',{exact:false}).count(),1);
  assert.equal(await page.locator('#cups').getByRole('button',{name:'确认出纸正常'}).count(),0);
  assert.equal(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth),true);
  await page.setViewportSize({ width: 1280, height: 850 });
  await page.locator('#cups .conversion-error').waitFor();
  await page.getByRole('link', { name: '设备概览' }).click();
  await page.route('**/api/v1/control/admin/devices',async route=>{
    const response=await route.fetch(),data=await response.json();
    data.tasks=[{id:'11111111-1111-1111-1111-111111111111',device:ref,kind:'ota',state:'failed',created:now,failure:'download',received:8192,total:2200000},
      {id:'22222222-2222-2222-2222-222222222222',device:ref,kind:'ota',state:'failed',created:now,failure:null}];
    await route.fulfill({json:data});
  });
  await page.getByRole('link',{name:'维护任务'}).click();
  for(const width of [390,1280]){
    await page.setViewportSize({width,height:850});
    await page.getByRole('link',{name:'设备概览'}).click();
    await page.locator('#refresh').click();
    await page.getByRole('link',{name:'维护任务'}).click();
    await page.locator('#tasks').getByText('下载超时或连接中断',{exact:false}).waitFor();
    await page.locator('#tasks').getByText('设备未上报失败详情（旧版固件）',{exact:true}).waitFor();
    assert.ok((await page.locator('#tasks').textContent()).includes((8192).toLocaleString()));
    assert.equal(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth),true);
  }
  await page.unroute('**/api/v1/control/admin/devices');
  await page.getByRole('link', { name: '设备概览' }).click();
  // Log out while a read is in flight; late results may not restore the UI.
  let entered;
  const inFlight = new Promise(resolve => { entered = resolve; });
  let release;
  const hold = new Promise(resolve => { release = resolve; });
  await page.route('**/api/v1/control/admin/devices', async route => {
    entered();
    await hold;
    await route.fulfill({ json: { devices: [], tasks: [], audit: [], pending: [{ id: ref, fresh: true, seen: now }] } }).catch(() => {});
  });
  await page.locator('#refresh').click();
  try {
    await inFlight;
    await page.locator('#logout').click();
    await page.locator('#login-panel').waitFor();
  } finally { release(); }
  await page.unrouteAll({ behavior: 'wait' });
  assert.equal(await page.locator('#pending').textContent(), '');
  assert.equal(await page.locator('#workspace').isHidden(), true);
  await login(password);
  await page.locator('#devices article h3').getByText(ref, { exact: false }).waitFor();
  now += 8 * 60 * 60 * 1000;
  await page.locator('#refresh').click();
  await page.locator('#login-panel').waitFor();
  await page.locator('#status').getByText('登录已失效', { exact: false }).waitFor();
  assert.equal(await page.locator('#devices').textContent(), '');
  assert.deepEqual(errors, []);
  console.log('PASS cloud console: independent refresh, stale/recovered registration, approval race, CUPS recovery and failure details, adaptation confidence, logout and session expiry');
} finally {
  await browser?.close();
  await new Promise(resolve => { listener.close(resolve); listener.closeAllConnections(); });
  await new Promise(resolve => { app.close(resolve); app.closeAllConnections(); });
}
