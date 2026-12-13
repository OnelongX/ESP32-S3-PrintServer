// Run after npm run build. Entire origin is mocked; no board, LAN or user files.
// Optional: BROWSER_EXE (Chromium executable), PREVIEW_DIR (PNG output).
import { chromium } from 'playwright-core';
import assert from 'node:assert/strict';
import { mkdir, readFile } from 'node:fs/promises';
import { join } from 'node:path';
import { encodeRequest, OP } from '../src/lib/ipp.ts';
const png = Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAEUlEQVR4nGNQMnYJTStngFAAFtUDl8OfiBsAAAAASUVORK5CYII=', 'base64');
const browser = await chromium.launch(process.env.BROWSER_EXE ? { executablePath: process.env.BROWSER_EXE } : {channel:'chrome'});
const initial = { access:{enabled:false,count:0}, network:{mode:'dhcp',ipv4:'192.168.1.52',hostname:'demo-bridge'}, printer:{name:'演示打印桥', model:'Brother MFC-7360', connected:true, state:'idle', message:'Ready', jobs:[], reasons:[], supplies:[]}, scan:{ scanner:true,state:'idle',recent:false,last:0 }, target:{ mode:'usb', host:'', port:9100, driver:'generic-pcl5e', probe:'idle', error:'' }, scan_target:{ mode:'usb', host:'', port:80, root:'/eSCL', probe:'idle', model:'', error:'' } };
try {
 for (const [name,width,height] of [['mobile',390,844],['desktop',1280,830]]) {
  const page = await browser.newPage({viewport:{width,height},colorScheme:'light',locale:'en-US'});
  // Exercise a browser where bitmap decoding rejects but normal image rendering works.
  if (name==='mobile') await page.addInitScript(()=>{
    window.createImageBitmap=async()=>{throw new DOMException('bitmap decoding unavailable','NotSupportedError');};
  });
  const unexpected=[];
  let diagFail=false;
  let fwPosts=0, autoPosts=0, retryPosts=0;
  let fwStatus={auto_enabled:false,auto_attempts:0,download_state:'idle',download_received:0,download_total:0,download_error:'',supported:true,stored:true,vid:0x03f0,pid:0,name:'legacy.dl',size:129143,crc32:'12345678',usb_needs_fw:false,last_upload:'idle',last_error:'',busy:false,eligible:false,model:'',blocked_reason:'legacy wildcard firmware blocked; re-upload with an explicit model'};
  let pollReply=null, polls=0, ippState=7, printPosts=0, cancelStatus=503, cancelPosts=0;
  const settingsToken = '1'.repeat(32);
  let adminAuthenticated=false;
  const adminCsrf='2'.repeat(32);
  let adminPassword='synthetic-admin-password';
  const networkSettings = { token:settingsToken, mode:'dhcp', name:'', hostname:'', defaultHostname:'demo-bridge', ip:'', mask:'', gateway:'', dns:'' };
  const accessSettings = { token:settingsToken, enabled:false, currentMac: name === 'mobile' ? '' : '02:12:34:56:78:9A', devices:[] };
  let networkWrites = 0, allowlistWrites = 0, usbIpWrites = 0;
  let usbIpEnabled = true, loseUsbIpWrite = false;
  const transientSettings = new Set(['/api/settings/admin', '/api/settings/network', '/api/settings/access', '/api/settings/cloud', '/api/settings/usbip']);
  let accessUnavailable = false, cloudUnavailable = false;

  let cloudFlags = 0, cloudWrites = 0, cloudEnabled = true;
  let autoState = '', autoManaged = false;
  const deviceRef = 'op-'+'ab'.repeat(12);
  const cloudPath = '/api/settings/cloud';
  const nonce = '23'.repeat(32), grant = '45'.repeat(64), enrollment = '67'.repeat(32), replacement = '89'.repeat(32);
  const queuePath='/api/settings/printer-queues';
  const queues={token:settingsToken,maxNetwork:4,drivers:['generic-pcl5e','generic-ps'],queues:[
    {id:1,mode:'usb',name:'Brother MFC-7360',host:'',port:0,driver:'brother-mfc7360',color:false,papers:3,dpi300:true,dpi600:true},
  ]};
  const printPaths=[];
  const cupsPath='/api/cups-print';
  const cupsTickets=[];
  const offer=(ticket)=>({ready:true,reason:'mismatch',ticket});
  let cupsOffer={ready:false};
  let targetCfg={mode:'usb',host:'',port:9100,driver:'generic-pcl5e',probe:'idle',error:''};
  let scanTargetCfg={mode:'usb',host:'',port:80,root:'/eSCL',probe:'idle',model:'',error:''};
  const targetDrivers=[
    {id:'generic-pcl5e',model:'Generic PCL5e Laser',color:false},
    {id:'generic-ps',model:'Generic PostScript Printer',color:true},
    {id:'brother-mfc7360',model:'Brother MFC-7360 series',color:false},
  ];
  const diag={capacity:32,overwritten:2,claimed:true,vid:0x04f9,pid:0x1234,driver:'example-7360',events:[
    {s:75,kind:'scan_failed',a:-2,b:0x88,label:'StartJob'},
    {s:76,kind:'brother_wait',a:425,b:425,label:'trailer_marker',missing:1,planes:0,zlp:250,polls:0,bed_max:1753,bed_mm:297},
    {s:74,kind:'brother_wait',a:16,b:425,label:'payload',missing:603,planes:1,zlp:250,polls:0,bed_max:1753,bed_mm:297},
    {s:74,kind:'brother_reject',a:65535,b:3856,label:'packet_size',row:0,header:18,declared:65535},
    {s:10,kind:'driver',a:0x04f9,b:0x1234,label:'example-7360'},
    {s:9,kind:'scan_if',a:1,b:0x0382,label:''},
    {s:8,kind:'ids',a:0x04f9,b:0x1234,label:''}]};
  await page.context().route('**/*',async route=>{
    const req=route.request(),u=new URL(req.url()),path=u.pathname;
    if (u.origin==='http://workbench.test' && req.method()==='GET') {
      if (path==='/api/settings/cloud' && cloudUnavailable) return route.fulfill({status:503,json:{error:'unavailable'}});
      if (path==='/api/settings/access' && accessUnavailable) return route.fulfill({status:503,json:{error:'unavailable'}});
      if (transientSettings.delete(path)) {
        return path==='/api/settings/cloud'
          ? route.fulfill({status:503,json:{error:'unavailable'}}) : route.abort('connectionreset');
      }
    }
      if (u.origin==='http://workbench.test' && path==='/api/printer-fw') {
        if(req.method()==='POST') {
          fwPosts++;
          assert.equal(u.searchParams.get('pid'),'4117');
          if(fwPosts===1) return route.fulfill({status:400,json:{error:'incomplete or unreviewed firmware for selected model; old firmware preserved'}});
          fwStatus={...fwStatus,pid:0x4117,eligible:true,model:'HP LaserJet 1018',name:'reviewed.dl',blocked_reason:''};
          return route.fulfill({status:200,json:{...fwStatus,busy:true}});
        }
        return route.fulfill({status:200,json:fwStatus});
    }
    if (u.origin==='http://workbench.test' && path==='/api/settings/admin') {
      if(req.method()==='GET') return route.fulfill({json:{enabled:true,authenticated:adminAuthenticated,available:true,csrf:adminCsrf}});
      const f=new URLSearchParams(req.postData()); assert.equal(f.get('token'),adminCsrf);
      if(f.get('action')==='login') {
        if(f.get('password')!==adminPassword)return route.fulfill({status:401,json:{error:'admin_password_invalid'}});
        adminAuthenticated=true;
      } else if(f.get('action')==='logout') adminAuthenticated=false;
      else if(f.get('action')==='change') {assert.ok(adminAuthenticated);adminPassword=f.get('password');adminAuthenticated=false;}
      return route.fulfill({json:{ok:true}});
    }
    if (u.origin==='http://workbench.test' && path===cloudPath) {
      if (req.method()==='GET') return route.fulfill({json:{enabled:cloudEnabled,flags:cloudFlags,online:autoState==='approved',...(autoState?{autoRegistration:true,autoManaged,registration:autoState,deviceRef}:{})}});
      assert.equal(req.headers()['content-type'],'application/x-espprint-settings');
      const [csrf, command, proof, signature] = req.postData().split('\n');
      assert.equal(csrf,settingsToken);
      if (command==='challenge') return route.fulfill({json:{challenge:nonce,expiresIn:600}});
      cloudWrites++;
      if (command==='off' || command==='on') {
        cloudEnabled=command==='on';cloudFlags=0;
        return route.fulfill({json:{enabled:cloudEnabled}});
      }
      if (command==='permissions') { assert.ok(autoManaged); assert.equal(proof,'3'); cloudFlags=3; return route.fulfill({json:{}}); }
      const rotate=command==='rotate';
      assert.equal(rotate?proof:command,'3');
      assert.equal(rotate?signature:proof,`grant:${grant}`);
      cloudFlags=3;
      return route.fulfill({json:{enabled:true,flags:cloudFlags,enrollment:rotate?replacement:enrollment}});
    }
    if (u.origin==='http://workbench.test' && req.method()==='POST') {
      if (path==='/api/settings/usbip') {
        assert.equal(req.headers()['content-type'],'application/x-espprint-settings');
        const fields=new URLSearchParams(req.postData());
        assert.equal(fields.get('token'),settingsToken);
        assert.ok(['0','1'].includes(fields.get('enabled')));
        usbIpWrites++;
        usbIpEnabled=fields.get('enabled')==='1';
        if (loseUsbIpWrite) return route.abort('connectionreset');
        return route.fulfill({json:{enabled:usbIpEnabled,automatic:true,port:3240}});
      }
      if (path==='/api/printer-fw/authorization') {
        assert.equal(route.request().method(),'POST');
        assert.equal(route.request().headers()['content-type'],'application/x-espprint-settings');
        return route.fulfill({status:200,json:{enrollment_id:'ab'.repeat(32)}});
      }
      if (path==='/api/printer-fw/auto'||path==='/api/printer-fw/retry') {
        assert.equal(req.headers()['content-type'],'application/x-espprint-settings');
        if(path.endsWith('/auto')) {
          autoPosts++;
          fwStatus={...fwStatus,download_enabled:u.searchParams.get('enabled')==='1',download_state:'idle'};
        } else { retryPosts++; fwStatus={...fwStatus,download_state:'downloading'}; }
        return route.fulfill({status:200,json:fwStatus});
      }
      if (path==='/api/settings/network' || path==='/api/settings/access') {
        assert.equal(req.headers()['content-type'],'application/x-espprint-settings');
        const fields = new URLSearchParams(req.postData());
        assert.equal(fields.get('token'),settingsToken);
        if (path.endsWith('/network')) {
          networkWrites++;
          assert.equal(fields.get('mode'),'static');
          assert.equal(fields.get('ip'),'192.168.1.80');
          assert.equal(fields.get('name'),'办公室 7470D');
          assert.equal(fields.get('hostname'),'office-print');
          return route.fulfill({status:202,json:{changed:true}});
        }
        allowlistWrites++;
        assert.equal(fields.get('enabled'),'1');
        assert.equal(fields.get('ip0'),'192.168.1.25');
        assert.equal(fields.get('print0'),'1');
        assert.equal(fields.get('scan0'),'0');
        assert.equal(fields.get('ip11'),'');
        if (allowlistWrites === 2) {
          assert.equal(fields.get('ip1'),'02:12:34:56:78:9A');
          assert.equal(fields.get('name1'),name === 'mobile' ? '扫描平板' : '当前设备');
          assert.equal(fields.get('print1'),'0');
          assert.equal(fields.get('scan1'),'1');
          accessSettings.enabled = true;
          accessSettings.devices = [{ip:fields.get('ip0'), name:fields.get('name0'), print:true, scan:false},
            {mac:fields.get('ip1'), name:fields.get('name1'), print:false, scan:true}];
        }
        return route.fulfill({status:200,json:{ok:true}});
      }
      if (path===queuePath) {
        assert.equal(req.headers()['content-type'],'application/x-espprint-settings');
        const fields = Object.fromEntries(new URLSearchParams(req.postData()));
        assert.equal(fields.token,settingsToken);
        if (fields.action==='save') {
          assert.equal(fields.host,'192.168.1.61');
          assert.equal(fields.port,'9100');
          assert.equal(fields.driver,'generic-pcl5e');
          const q={id:2,mode:'net',name:fields.name,host:fields.host,port:9100,driver:fields.driver,color:false,papers:3,dpi300:true,dpi600:false};
          if (fields.id==='0') queues.queues.push(q);
          else { assert.equal(fields.id,'2'); queues.queues[1]=q; }
        } else { assert.equal(fields.action,'delete'); assert.equal(fields.id,'2'); queues.queues.pop(); }
        return route.fulfill({json:{ok:true}});
      }
      if (path===cupsPath) {
        const ticket=req.headers()['x-oneprint-cups-ticket'];
        cupsTickets.push(ticket);
        assert.equal(ticket,cupsOffer.ticket);
        assert.equal(req.headers()['content-type'],'application/x-oneprint-cups-pdf');
        const pdf=req.postDataBuffer();
        assert.ok(pdf.subarray(0,5).equals(Buffer.from('%PDF-')));
        assert.ok(!pdf.includes(Buffer.from('仅打印.png')));
        return route.fulfill({json:{sent:true}});
      }
      if (path==='/ipp/print' || path==='/ipp/queues/2') {
        printPosts++;
        printPaths.push(path);
        const request = req.postDataBuffer();
        assert.equal(request.readUInt16BE(2), OP.PRINT_JOB);
        assert.ok(request.includes(Buffer.from('UNIRAST')));
        assert.ok(request.includes(Buffer.from(`ipp://workbench.test${path}`)));
        return route.fulfill({contentType:'application/ipp',body:Buffer.from(encodeRequest(0, [], [
          ['job-id',{tag:0x21,value:printPosts}], ['job-state',{tag:0x23,value:ippState}],
        ]))});
      }
      if (path==='/scan/cancel') {
        cancelPosts++;
        return route.fulfill({status:cancelStatus, json:cancelStatus===200?{ok:true}:{ok:false}});
      }
      if (path==='/api/printer-target/test') {
        const body=JSON.parse(req.postData()||'{}');
        return route.fulfill({status:200, json:{ok:true, host:body.host||targetCfg.host, port:body.port||targetCfg.port, error:''}});
      }
      if (path==='/api/printer-target') {
        const body=JSON.parse(req.postData()||'{}');
        targetCfg={mode:body.mode==='net'?'net':'usb', host:body.host||'', port:body.port||9100, driver:body.driver||'generic-pcl5e', probe:body.mode==='net'?'ok':'idle', error:''};
        return route.fulfill({status:200, json:targetCfg});
      }
      if (path==='/api/scan-target/test') {
        const body=JSON.parse(req.postData()||'{}');
        return route.fulfill({status:200, json:{ok:true, host:body.host||scanTargetCfg.host, port:body.port||scanTargetCfg.port, root:body.root||'/eSCL', model:'Brother DCP-L2540DW', error:''}});
      }
      if (path==='/api/scan-target') {
        const body=JSON.parse(req.postData()||'{}');
        scanTargetCfg={mode:body.mode==='net'?'net':'usb', host:body.host||'', port:body.port||80, root:body.root||'/eSCL', probe:body.mode==='net'?'ok':'idle', model:body.mode==='net'?'Brother DCP-L2540DW':'', error:''};
        return route.fulfill({status:200, json:scanTargetCfg});
      }
    }
    if (u.origin==='http://workbench.test' && req.method()==='GET') {
      if(path==='/api/settings/usbip') return route.fulfill({json:{enabled:usbIpEnabled,automatic:true,port:3240}});
      if(path==='/api/usb-printer') return route.fulfill({json:{connected:true,model:'Brother MFC-7360',vid:0x04f9,pid:0x0270,driver:'brother-mfc7360',scan:true}});
      if(path===cupsPath) return route.fulfill({json:cupsOffer});
      if(path==='/api/settings/network') return route.fulfill({json:networkSettings});
      if(path===queuePath) return route.fulfill({json:queues});
      if(path==='/api/settings/access') return route.fulfill({json:accessSettings});
      if(path==='/api/printer-target') return route.fulfill({status:200, json:{...targetCfg, drivers:targetDrivers}});
      if(path==='/api/scan-target') return route.fulfill({status:200, json:scanTargetCfg});
      if(path==='/api/state') { polls++; return route.fulfill({status:pollReply?200:503,json:pollReply||{}}); }
      if(path==='/update/status') return route.fulfill({contentType:'text/plain',body:'test\ntest\ntest\ntest'});
      if(path==='/' || /^\/assets\/[\w.-]+\.(m?js|css)$/.test(path)) return route.fulfill({contentType:path==='/'?'text/html; charset=utf-8':path.endsWith('.css')?'text/css':'text/javascript',body:await readFile(new URL('../dist'+(path==='/'?'/index.html':path),import.meta.url))});
      if(path==='/api/usb-diagnostics') return route.fulfill({status:diagFail?503:200,contentType:'application/json',body:JSON.stringify(diag)});
      if(path==='/usb-diagnostics.html') return route.fulfill({contentType:'text/html; charset=utf-8',body:await readFile(new URL('../dist/usb-diagnostics.html',import.meta.url))});
      if(path==='/icon.png') return route.fulfill({status:204});
    }
    unexpected.push(`${req.method()} ${path}`); return route.abort();
  });
  page.on('pageerror',e=>unexpected.push(e.message));
  await page.addInitScript(()=>{window.EventSource=class extends EventTarget{
    constructor(){super();window.stream=this;} close(){} };});
  await page.goto('http://workbench.test/');
  await page.waitForFunction(() => document.title === '工作台 · OnePrint');
  assert.match(await page.locator('.sidebar .brand').innerText(), /OnePrint/);
  assert.match(await page.locator('.desk header').innerText(), /OnePrint/);
  const main=page.locator('main'); const push=s=>page.evaluate(data=>window.stream.dispatchEvent(new MessageEvent('state',{data:JSON.stringify(data)})),s);
  await main.getByText('正在读取打印桥状态…').waitFor();
  await push(initial); await main.getByRole('heading',{name:initial.printer.model}).waitFor();
  await main.getByText('设备空闲').waitFor(); await main.getByText('固件更新').waitFor();
  await main.getByText('0 个文件').waitFor();
  assert.ok(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth && document.querySelector('main').scrollWidth<=document.querySelector('main').clientWidth));
  if(process.env.PREVIEW_DIR){await mkdir(process.env.PREVIEW_DIR,{recursive:true});await page.screenshot({path:join(process.env.PREVIEW_DIR,`workbench-${name}.png`)});}
  // USB/IP diagnostics are read-only and follow real snapshots, including loss of connectivity.
  await page.goto('http://workbench.test/#/printer');
  const usbIpCard = main.getByRole('region', {name:'虚拟 USB（USB/IP）'});
  const mode = (state, listening = true) => ({...initial, usbip:{state,listening,port:3240,busid:'1-1'}});
  await usbIpCard.waitFor();
  await push(initial);
  await usbIpCard.getByText('固件未报告状态', {exact:true}).waitFor();
  await push(mode('disabled', false));
  await usbIpCard.getByText('未启用', {exact:true}).waitFor();
  await usbIpCard.getByText(/未监听/).waitFor();
  await push({...mode('start_failed', false), usbip:{...mode('start_failed',false).usbip,lastError:'bind'}});
  await usbIpCard.getByText('启动失败', {exact:true}).waitFor();
  await usbIpCard.getByText('最近故障：无法绑定 USB/IP 端口',{exact:true}).waitFor();
  assert.equal(await usbIpCard.getByText('192.168.1.52:3240').count(), 0);
  await push(mode('wait_usb'));
  await usbIpCard.getByText('等待 USB 设备', {exact:true}).waitFor();
  await usbIpCard.getByText(/已监听/).waitFor();
  // The page has no separate "exclusive mode" banner any more: the USB/IP card
  // owns that state. Assert the card is the visible USB affordance instead of a
  // page-level label, and leave the auto-detect section's visibility to the
  // mobile/desktop layout rather than pinning it here.
  await main.getByRole('heading',{name:'虚拟 USB（USB/IP）'}).waitFor();
  await push(mode('ready'));
  await usbIpCard.getByText('等待电脑挂载', {exact:true}).waitFor();
  await usbIpCard.getByText('192.168.1.52:3240',{exact:true}).waitFor();
  await usbIpCard.getByText('白名单未启用，电脑无法挂载。', {exact:false}).waitFor();
  await usbIpCard.getByText('Windows 连接与断开',{exact:true}).click();
  assert.equal(await usbIpCard.locator('pre').count(), 0);
  const permitted = {...mode('ready'),usbip:{...mode('ready').usbip,discovery:true,lastError:'tcp_write_timeout',lastDenied:'allowlist'},access:{enabled:true,count:1}};
  await push(permitted);
  await usbIpCard.getByText('最近故障：电脑长时间未接收 USB/IP 数据',{exact:true}).waitFor();
  await usbIpCard.getByText('最近拒绝：白名单未放行',{exact:true}).waitFor();
  await usbIpCard.getByText(/可用 OnePrint 发现助手按名称查找/).waitFor();
  await usbIpCard.getByText('python tools/oneprint_usbip.py',{exact:true}).waitFor();
  await usbIpCard.getByText('usbip.exe list -r 192.168.1.52',{exact:true}).waitFor();
  await usbIpCard.getByText('usbip.exe attach -r 192.168.1.52 -b 1-1',{exact:true}).waitFor();
  assert.ok(await page.evaluate(()=>document.querySelector('main').scrollWidth<=document.querySelector('main').clientWidth));
  await push({...permitted, network:{...initial.network,ipv4:'192.168.1.80'}});
  await usbIpCard.getByText('192.168.1.80:3240',{exact:true}).waitFor();
  await usbIpCard.getByText('usbip.exe attach -r 192.168.1.80 -b 1-1',{exact:true}).waitFor();
  assert.equal(await usbIpCard.getByText(/192.168.1.52/).count(),0);
  await push({...permitted, network:{...initial.network,ipv4:'0.0.0.0'}});
  await usbIpCard.locator('pre').first().waitFor({state:'detached'});
  for (const [state,label] of [['attaching','正在挂载'],['attached','已建立透传会话'],['disconnecting','正在断开并恢复 USB'],['replug','USB 未恢复'],['maintenance','设备维护中'],['network_paused','局域网连接暂不可用']]) {
    await push(mode(state));
    await usbIpCard.getByRole('status').getByText(label,{exact:true}).waitFor();
    assert.equal(await usbIpCard.locator('pre').count(), 0);
  }
  const automatic = (state) => ({...mode(state),usbip:{...mode(state).usbip,enabled:true,automatic:true}});
  // A disabled card is reported as state 'disabled'. Do not send enabled:false
  // (that makes the firmware omit usbip entirely, shown as "not reported").
  await push({...mode('disabled', false), usbip:{...mode('disabled', false).usbip, automatic:true}});
  await usbIpCard.getByText('未启用',{exact:true}).waitFor();
  assert.equal(await usbIpCard.locator('pre').count(),0);
  assert.equal(await usbIpCard.getByText('192.168.1.52:3240',{exact:true}).count(),0);
  await push(automatic('ready'));
  await main.getByRole('heading',{name:'USB 自动识别'}).waitFor();
  await usbIpCard.getByText('Windows 连接与断开',{exact:true}).click();
  await usbIpCard.getByText('usbip.exe attach -r 192.168.1.52 -b 1-1',{exact:true}).waitFor();
  assert.equal(await usbIpCard.getByText(/白名单未启用，电脑无法挂载/).count(),0);
  for (const [state,label] of [['waiting','等待本地作业完成'],['restoring','正在恢复本地服务']]) {
    await push(automatic(state));
    await usbIpCard.getByRole('status').getByText(label,{exact:true}).waitFor();
    assert.equal(await usbIpCard.locator('pre').count(),0);
  }
  await push(permitted);
  await usbIpCard.getByText('usbip.exe attach -r 192.168.1.52 -b 1-1',{exact:true}).waitFor();
  await page.evaluate(()=>window.stream.onerror());
  await usbIpCard.getByText('状态暂不可用',{exact:true}).waitFor();
  assert.equal(await usbIpCard.getByText(/192.168.1.52|usbip.exe attach|最近故障|最近拒绝|发现助手/).count(),0);
  await push(initial);
  await usbIpCard.getByText('固件未报告状态',{exact:true}).waitFor();
  await page.goto('http://workbench.test/#/');
  await main.getByRole('link',{name:/设备设置/}).click();
  await main.getByRole('heading',{name:'管理员保护'}).waitFor();
  assert.equal(await main.getByRole('link',{name:'查看虚拟 USB（USB/IP）端口与挂载状态'}).getAttribute('href'),'#/printer');
  assert.equal(await main.getByRole('heading',{name:'名称与网络'}).count(),0);
  await main.getByLabel('管理员密码',{exact:true}).fill('not-correct');
  await main.getByRole('button',{name:'登录管理员'}).click();
  await main.getByText('管理员密码不正确。').waitFor();
  await main.getByLabel('管理员密码',{exact:true}).fill(adminPassword);
  await main.getByRole('button',{name:'登录管理员'}).click();
  await main.getByRole('heading',{name:'名称与网络'}).waitFor();
  await main.getByLabel('新管理员密码',{exact:true}).fill('synthetic-replacement-123');
  await main.getByLabel('确认管理员密码',{exact:true}).fill('synthetic-replacement-123');
  await main.getByRole('button',{name:'修改密码',exact:true}).click();
  await main.getByText('密码已修改，请使用新密码登录。').waitFor();
  await main.getByLabel('管理员密码',{exact:true}).fill(adminPassword);
  await main.getByRole('button',{name:'登录管理员'}).click();
  await main.getByRole('heading',{name:'名称与网络'}).waitFor();
  const usbSettings=main.locator('section').filter({has:page.getByRole('heading',{name:'虚拟 USB 自动切换',exact:true})});
  const usbSwitch=usbSettings.getByLabel('启用虚拟 USB');
  await usbSwitch.waitFor();
  await page.waitForFunction(()=>[...document.querySelectorAll('button')].some(b=>b.textContent==='保存虚拟 USB 设置'&&!b.disabled));
  assert.equal(await usbSwitch.isChecked(),true);
  await usbSwitch.uncheck();
  await usbSettings.getByRole('button',{name:'保存虚拟 USB 设置',exact:true}).click();
  await usbSettings.getByText('已保存，立即生效，重启后保留。').waitFor();
  assert.equal(usbIpWrites,1);
  loseUsbIpWrite=true;
  await usbSwitch.check();
  await usbSettings.getByRole('button',{name:'保存虚拟 USB 设置',exact:true}).click();
  await usbSettings.getByRole('alert').filter({hasText:'保存结果未知'}).waitFor();
  assert.equal(usbIpWrites,2);
  assert.equal(await usbSettings.getByRole('button',{name:'保存虚拟 USB 设置',exact:true}).isEnabled(),false);
  loseUsbIpWrite=false;
  await usbSettings.getByRole('button',{name:'重新读取虚拟 USB 设置'}).click();
  await page.waitForFunction(()=>[...document.querySelectorAll('button')].some(b=>b.textContent==='保存虚拟 USB 设置'&&!b.disabled));
  assert.equal(await usbSwitch.isChecked(),true);
  assert.equal(usbIpWrites,2);
  assert.equal(await main.getByLabel('启用白名单').isChecked(),false);
  await main.getByLabel('启用白名单').check();
  await main.getByRole('button',{name:'保存白名单'}).click();
  await main.getByRole('alert').filter({hasText:'至少添加一台设备'}).waitFor();
  assert.equal(allowlistWrites,0);
  await main.getByRole('button',{name:'添加设备'}).click();
  await main.getByLabel('设备名称',{exact:true}).fill('我的 iPhone');
  await main.getByLabel('IPv4 或 IPv6 地址').fill('192.168.1.25');
  await main.getByRole('button',{name:'保存白名单'}).click();
  await main.getByText(/白名单已保存/).waitFor();
  assert.equal(allowlistWrites,1);
  const current = main.getByRole('button',{name:'添加当前设备'});
  if (name === 'mobile') {
    assert.ok(await current.isDisabled());
    await main.getByText(/未识别到当前设备的 MAC/).waitFor();
    await main.getByRole('button',{name:'添加设备',exact:true}).click();
    const macRule = main.getByRole('group',{name:'设备 2',exact:true});
    await macRule.getByLabel('地址类型').selectOption('mac');
    await macRule.getByLabel('设备名称',{exact:true}).fill('扫描平板');
    await macRule.getByLabel('MAC 地址',{exact:true}).fill('192.168.1.4');
    await main.getByRole('button',{name:'保存白名单'}).click();
    await main.getByRole('alert').filter({hasText:'请检查地址类型'}).waitFor();
    assert.equal(allowlistWrites,1);
    await macRule.getByLabel('MAC 地址',{exact:true}).fill('02-12-34-56-78-9a');
  } else {
    await current.click();
    await current.click();
    await main.getByRole('alert').filter({hasText:'已在列表中'}).waitFor();
  }
  const macRule = main.getByRole('group',{name:'设备 2',exact:true});
  await macRule.getByLabel('允许打印').uncheck();
  await macRule.getByLabel('允许扫描').check();
  await main.getByRole('button',{name:'保存白名单'}).click();
  await main.getByText(/白名单已保存/).waitFor();
  assert.equal(allowlistWrites,2);
  await page.reload();
  await macRule.waitFor();
  await push(initial);
  assert.equal(await macRule.getByLabel('地址类型').inputValue(),'mac');
  assert.equal(await macRule.getByLabel('MAC 地址',{exact:true}).inputValue(),'02:12:34:56:78:9A');
  await main.getByLabel(/打印机发现名称/).fill('办公室 7470D');
  await main.getByLabel(/局域网主机名/).fill('office-print');
  await main.getByLabel('IPv4 地址模式').selectOption('static');
  await main.getByLabel('IPv4 地址',{exact:true}).fill('192.168.1.80');
  await main.getByLabel('子网掩码').fill('255.255.255.0');
  await main.getByLabel('默认网关').fill('192.168.1.1');
  page.once('dialog', dialog => dialog.dismiss());
  await main.getByRole('button',{name:'保存名称与网络'}).click();
  assert.equal(networkWrites,0);
  page.once('dialog', dialog => dialog.accept());
  await main.getByRole('button',{name:'保存名称与网络'}).click();
  await main.getByRole('link',{name:/重新打开工作台/}).waitFor();
  assert.equal(networkWrites,1);
  const cloud = page.locator('section').filter({has:page.getByRole('heading',{name:'云适配与远程支持'})});
  await cloud.getByRole('button',{name:'生成授权申请'}).waitFor();
  await cloud.getByText('状态：已开启，待授权与绑定').waitFor();
  assert.equal(await cloud.getByLabel('一次性授权码',{exact:true}).count(),0);
  await cloud.getByRole('checkbox',{name:/安装经过签名/}).check();
  await cloud.getByRole('button',{name:'生成授权申请'}).click();
  const requestCode = cloud.getByLabel(/授权申请码/);
  await requestCode.waitFor();
  assert.equal(await requestCode.inputValue(),`OPCLD001:3:${nonce}`);
  const authorize = cloud.getByRole('button',{name:'授权并获取登记码'});
  assert.equal(await authorize.isEnabled(),false);
  await cloud.getByLabel('管理员签名').fill(grant);
  await cloud.getByRole('checkbox',{name:/下发经过签名/}).check();
  assert.equal(await authorize.isEnabled(),false,'changing scope requires a matching request');
  await cloud.getByRole('checkbox',{name:/下发经过签名/}).uncheck();
  await authorize.click();
  const enrollmentField=cloud.getByLabel(/设备登记码（/);
  await enrollmentField.waitFor();
  assert.equal(await enrollmentField.inputValue(),enrollment);
  await cloud.getByLabel('换发设备登记码',{exact:true}).check();
  await cloud.getByRole('button',{name:'生成授权申请'}).click();
  assert.equal(await requestCode.inputValue(),`OPCLD001:11:${nonce}`);
  await cloud.getByLabel('管理员签名').fill(grant);
  page.once('dialog', dialog => dialog.accept());
  await cloud.getByRole('button',{name:'授权并换发登记码'}).click();
  await cloud.getByText(/登记码已换发/).waitFor();
  assert.equal(await enrollmentField.inputValue(),replacement);
  await cloud.getByRole('button',{name:'关闭云支持'}).click();
  await cloud.getByText('云支持已关闭。',{exact:true}).waitFor();
  assert.equal(cloudWrites,3);
  assert.equal(await cloud.getByRole('button',{name:'生成授权申请'}).count(),0);
  await cloud.getByRole('button',{name:'开启云支持'}).click();
  await cloud.getByText('状态：已开启，待授权与绑定').waitFor();
  assert.equal(cloudWrites,4);
  await cloud.getByLabel('授权方式').selectOption('physical');
  await cloud.getByLabel('一次性授权码',{exact:true}).waitFor();
  assert.equal(await main.getByRole('link',{name:/重新打开工作台/}).getAttribute('href'),'http://192.168.1.80/#/settings');
  autoState='pending';
  await page.reload();
  await push(initial);
  await cloud.getByText('状态：已自动申请登记，等待管理员确认').waitFor();
  assert.equal(await cloud.locator('code').textContent(),deviceRef);
  assert.equal(await cloud.getByRole('button',{name:'生成授权申请'}).count(),0);
  assert.equal(cloudWrites,4,'registration needs no local user interaction');
  autoState='approved';autoManaged=true;cloudFlags=1;
  await page.reload();
  await push(initial);
  await cloud.getByText('状态：最近一次上报成功').waitFor();
  await cloud.getByLabel('允许安装经过签名的固件',{exact:true}).check();
  await cloud.getByRole('button',{name:'保存远程权限'}).click();
  await cloud.getByText('远程权限已保存。').waitFor();
  assert.equal(cloudWrites,5);
  assert.equal(transientSettings.size,0,'transient settings failures recovered');
  accessUnavailable=true;
  await page.reload();
  await main.getByRole('button',{name:'重试读取白名单'}).waitFor();
  await main.getByLabel(/打印机发现名称/).fill('保留未保存名称');
  await cloud.getByRole('button',{name:'关闭云支持'}).waitFor();
  accessUnavailable=false;
  await main.getByRole('button',{name:'重试读取白名单'}).click();
  await main.getByRole('button',{name:'保存白名单'}).waitFor();
  assert.equal(await main.getByLabel(/打印机发现名称/).inputValue(),'保留未保存名称');
  assert.equal(networkWrites,1,'retrying a section never writes settings');
  assert.equal(allowlistWrites,2);
  cloudUnavailable=true;
  await page.reload();
  await cloud.getByRole('button',{name:'重试读取云支持设置'}).waitFor();
  await main.getByLabel(/打印机发现名称/).fill('保留云重试期间的输入');
  cloudUnavailable=false;
  await cloud.getByRole('button',{name:'重试读取云支持设置'}).click();
  await cloud.getByRole('button',{name:'关闭云支持'}).waitFor();
  assert.equal(await main.getByLabel(/打印机发现名称/).inputValue(),'保留云重试期间的输入');
  assert.equal(cloudWrites,5,'reading cloud settings never repeats a write');
  await push(initial);
  assert.ok(await page.evaluate(()=>document.querySelector('main').scrollWidth<=document.querySelector('main').clientWidth));
  await page.goto('http://workbench.test/#/');
  for(const [route,label] of [['printer','文件打印'],['scanner','网页扫描'],['files','本地文件'],['process','文档处理']]){
    await main.getByRole('link',{name:new RegExp(label)}).click();
    await page.waitForFunction(title=>document.title.startsWith(title),label); assert.equal(new URL(page.url()).hash,'#/'+route);
    assert.equal(await page.title(), label + ' · OnePrint');
    if (route==='printer') {
      const net = main.locator('section').filter({has:page.getByRole('heading',{name:'打印桥网络'})});
      await net.getByText(`发现名称：${initial.printer.name}`, {exact:true}).waitFor();
      await net.getByText('IPv4：192.168.1.52 · 自动获取（DHCP）', {exact:true}).waitFor();
      await net.getByText('局域网名称：demo-bridge.local', {exact:true}).waitFor();
      await push({...initial,access:{enabled:true,count:2},network:{mode:'static',ipv4:'192.168.1.80',hostname:'office-print'},printer:{...initial.printer,name:'办公室打印'}});
      await net.getByText('发现名称：办公室打印', {exact:true}).waitFor();
      await net.getByText('IPv4：192.168.1.80 · 静态 IPv4', {exact:true}).waitFor();
      await net.getByText('局域网名称：office-print.local', {exact:true}).waitFor();
      await push(initial);
      await main.getByText('就绪', {exact:true}).waitFor();
      await push({...initial,printer:{...initial.printer,state:'stopped',message:'Out of paper',reasons:['media-empty-error'],supplies:[{name:'Black',color:'#000000',level:-2}]}});
      await main.getByText('缺纸，请装入纸张').waitFor();
      await main.getByText('黑色', {exact:true}).waitFor();
      await main.getByText('未知', {exact:true}).waitFor();
      await main.getByRole('button',{name:'从本地文件打印'}).click();
      await page.getByRole('dialog',{name:'选择要打印的文件'}).getByText('暂无文件，请先上传。').waitFor();
      await page.getByRole('button',{name:'关闭',exact:true}).click();
      await push(initial);
      await main.locator('input[type=file][accept="application/pdf,image/*"]').setInputFiles({name:'验收样例.png',mimeType:name==='mobile'?'application/octet-stream':'image/png',buffer:png});
      const dialog=page.getByRole('dialog',{name:'打印：验收样例.png'});
      await dialog.getByRole('button',{name:'适合页面'}).waitFor();
      await dialog.getByRole('button',{name:'黑白',exact:true}).waitFor();
      await dialog.locator('canvas.sheet').waitFor();
      await push(mode('attached'));
      await dialog.getByText(/USB 已由虚拟 USB 独占/).waitFor();
      assert.equal(await dialog.getByRole('button',{name:'打印',exact:true}).isEnabled(),false);
      await push(automatic('attached'));
      await dialog.getByText(/USB 已由虚拟 USB 独占/).waitFor({state:'hidden'});
      assert.equal(await dialog.getByRole('button',{name:'打印',exact:true}).isEnabled(),true);
      await push({...mode('attached'),target:{...initial.target,mode:'net',host:'192.168.1.88',probe:'ok'}});
      await dialog.getByText(/USB 已由虚拟 USB 独占/).waitFor({state:'hidden'});
      assert.equal(await dialog.getByRole('button',{name:'打印',exact:true}).isEnabled(),true);
      await push(initial);
      await dialog.getByRole('button',{name:'关闭',exact:true}).click();
      // An unreadable photo must not be saved or silently submitted to IPP.
      await main.locator('input[type=file][accept="application/pdf,image/*"]').setInputFiles({name:'损坏的照片.heic',mimeType:'application/octet-stream',buffer:Buffer.from('not an image')});
      await page.getByText(/无法读取这张 HEIC\/HEIF 照片/).waitFor();
      assert.equal(await page.getByRole('dialog').count(),0);
      // Abort *after* add succeeds to exercise the transaction rollback path.
      await page.evaluate(()=>{
        const add = IDBObjectStore.prototype.add;
        IDBObjectStore.prototype.add = function(...args) {
          const req = add.apply(this, args);
          if (args[0]?.name === '仅打印.png') req.addEventListener('success', () => this.transaction.abort());
          return req;
        };
      });
      for (const [state,expected] of [[7,/打印已取消/],[9,/「仅打印.png」已打印 1 页/]]) {
        ippState=state;
        await main.locator('input[type=file][accept="application/pdf,image/*"]').setInputFiles({name:'仅打印.png',mimeType:'image/png',buffer:png});
        const transient=page.getByRole('dialog',{name:'打印：仅打印.png'});
        await transient.locator('canvas.sheet').waitFor();
        await page.getByText(/未保存到本地文件/).first().waitFor();
        await transient.getByRole('button',{name:'快速 · 300 dpi'}).click();
        await transient.getByRole('button',{name:'黑白',exact:true}).click();
        await transient.getByRole('button',{name:'打印',exact:true}).click();
        await page.getByText(expected).waitFor();
        await transient.waitFor({state:'hidden'});
        if (state===7) assert.equal(await page.getByText(/已打印 1 页/).count(),0);
      }
      assert.equal(printPosts,2);
      const printers = main.locator('section').filter({has:page.getByRole('heading',{name:'工作台打印机'})});
      await printers.getByText('Brother MFC-7360',{exact:true}).waitFor();
      await printers.getByRole('button',{name:'添加网络打印机'}).click();
      await printers.getByLabel('名称',{exact:true}).fill('前台');
      await printers.getByLabel('打印机 IP 或主机名').fill('192.168.1.61');
      await printers.getByRole('button',{name:'测试连接'}).click();
      await printers.getByText(/端口可连接/).waitFor();
      await printers.getByRole('button',{name:'保存打印机'}).click();
      await printers.getByText('前台',{exact:true}).waitFor();
      await printers.getByRole('button',{name:'编辑',exact:true}).click();
      await printers.getByLabel('名称',{exact:true}).fill('二楼前台');
      await printers.getByRole('button',{name:'保存打印机'}).click();
      await printers.getByText('二楼前台',{exact:true}).waitFor();
      // An available USB conversion must never intercept an explicit network job.
      cupsOffer=offer('a'.repeat(32));
      // Network job remains usable when the default USB target is unavailable.
      await push({...initial,printer:{...initial.printer,connected:false,state:'stopped'}});
      assert.equal(await main.getByRole('button',{name:'上传并打印'}).isEnabled(),true);
      await main.locator('input[type=file][accept="application/pdf,image/*"]').setInputFiles({name:'网络样例.png',mimeType:'image/png',buffer:png});
      const netPrint=page.getByRole('dialog',{name:'打印：网络样例.png'});
      await netPrint.getByLabel('目标打印机').selectOption('2');
      assert.equal(await netPrint.getByRole('button',{name:'标准 · 600 dpi'}).isDisabled(),true);
      assert.equal(await netPrint.getByRole('button',{name:'彩色',exact:true}).isDisabled(),true);
      await netPrint.getByRole('button',{name:'打印',exact:true}).click();
      await page.getByText(/已发送 1 页，请在打印机上确认出纸/).waitFor();
      await netPrint.waitFor({state:'hidden'});
      assert.deepEqual(printPaths,['/ipp/print','/ipp/print','/ipp/queues/2']);
      assert.deepEqual(cupsTickets,[]);
      await push(initial);
      await main.locator('input[type=file][accept="application/pdf,image/*"]').setInputFiles({name:'仅打印.png',mimeType:'image/png',buffer:png});
      const onlinePrint=page.getByRole('dialog',{name:'打印：仅打印.png'});
      const send=onlinePrint.getByRole('button',{name:/^(在线转换并打印|打印)$/});
      const consent=onlinePrint.getByRole('checkbox',{name:/允许本次作业/});
      await onlinePrint.getByText(/检测到本地驱动错配/).waitFor();
      await onlinePrint.locator('canvas.sheet').waitFor();
      assert.equal(await send.isDisabled(),true);
      await onlinePrint.getByLabel('目标打印机').selectOption('1');
      await consent.check();
      assert.equal(await send.isEnabled(),true);
      cupsOffer=offer('b'.repeat(32));
      await onlinePrint.locator('input[type=checkbox]:not(:checked)').waitFor({timeout:8000});
      assert.equal(await send.isDisabled(),true);
      await consent.check();
      cupsOffer={ready:false};
      await onlinePrint.getByText(/为避免使用错误驱动/).waitFor({timeout:8000});
      assert.equal(await send.isDisabled(),true);
      assert.deepEqual(cupsTickets,[]);
      cupsOffer=offer('c'.repeat(32));
      await consent.waitFor({timeout:8000});
      assert.equal(await consent.isChecked(),false);
      assert.equal(await send.isDisabled(),true);
      await consent.check();
      await send.click();
      await page.getByText(/已发送至 USB 打印机，请确认出纸/).waitFor();
      await onlinePrint.waitFor({state:'hidden'});
      assert.deepEqual(cupsTickets,['c'.repeat(32)]);
      assert.deepEqual(printPaths,['/ipp/print','/ipp/print','/ipp/queues/2']);
      cupsOffer={ready:false};
      page.once('dialog', dialog => dialog.accept());
      await printers.getByRole('button',{name:'移除',exact:true}).click();
      await printers.getByText('二楼前台',{exact:true}).waitFor({state:'hidden'});
      await push(initial);
      assert.ok(await page.evaluate(()=>document.querySelector('main').scrollWidth<=document.querySelector('main').clientWidth));
      // Firmware upload is explicit, blocked legacy state is visible, server rejection is readable.
      const fwSection=main.locator('section').filter({has:page.getByRole('heading',{name:'冷启动打印机固件槽（HP 1018 / 1020）'})});
      await fwSection.getByText(/旧固件未绑定型号/).waitFor();
      assert.equal(await fwSection.getByRole('button',{name:/更换固件/}).isDisabled(),true);
      const fwSelect=fwSection.getByLabel('冷启动固件目标型号');
      assert.equal(await fwSelect.locator('option').count(),3);
      await fwSelect.selectOption(String(0x4117));
      assert.equal(await fwSection.getByRole('button',{name:/更换固件/}).isEnabled(),true);
      await fwSection.locator('input[type=file]').setInputFiles({name:'wrong-model.dl',mimeType:'application/octet-stream',buffer:Buffer.from('synthetic')});
      await page.getByText(/固件写入失败：.*原缓存未更改/).waitFor();
      await fwSection.getByText(/旧固件未绑定型号/).waitFor();
      await fwSection.locator('input[type=file]').setInputFiles({name:'reviewed.dl',mimeType:'application/octet-stream',buffer:Buffer.from('synthetic')});
      await fwSection.getByText(/型号及文件版本校验通过/).waitFor();
      assert.equal(await fwSection.getByText(/固件写入失败/).count(),0);
      assert.equal(fwPosts,2);
      await fwSection.getByText(/设备正忙，缓存状态暂不可读/).waitFor();
      assert.equal(await fwSection.getByRole('button',{name:/更换固件/}).isDisabled(),true);
      await fwSection.getByRole('button',{name:'刷新固件状态'}).click();
      await fwSection.getByText(/设备正忙，缓存状态暂不可读/).waitFor({state:'hidden'});
      assert.equal(await fwSection.getByRole('button',{name:/更换固件/}).isEnabled(),true);
      assert.ok(await page.evaluate(()=>document.querySelector('main').scrollWidth<=document.querySelector('main').clientWidth));
      assert.equal(await fwSection.getByRole('button',{name:'开启在线匹配'}).count(),0); // Old device response.
      fwStatus={...fwStatus,download_enabled:false,device_enrollment_supported:true};
      await fwSection.getByRole('button',{name:'获取设备登记码'}).click();
      const code = fwSection.getByLabel(/设备登记码（交给/);
      await code.waitFor();
      assert.equal(await code.inputValue(), 'ab'.repeat(32));
      await fwSection.getByRole('button',{name:'开启在线匹配'}).click();
      await fwSection.getByRole('button',{name:'关闭在线匹配'}).waitFor();
      fwStatus={...fwStatus,download_waiting:'USB printer ID unavailable for online matching'};
      await fwSection.getByText(/无法读取有效的 USB 打印机 ID/).waitFor();
      fwStatus={...fwStatus,download_state:'failed',download_error:'no approved online firmware',download_retry_after:0};
      await fwSection.getByText(/官方目录暂无可下载/).waitFor();
      await fwSection.getByRole('button',{name:'重试在线匹配'}).click();
      await fwSection.getByText(/正在下载并校验/).waitFor();
      await fwSection.getByRole('button',{name:'关闭在线匹配'}).click();
      assert.equal(autoPosts,2);
      assert.equal(retryPosts,1);
      fwStatus={...fwStatus,connected_vid:0x03f0,connected_pid:0x4117,connected_model:'HP LaserJet 1018',usb_needs_fw:true,busy:false,last_upload:'sent_unconfirmed'};
      await fwSection.getByText(/当前 USB：HP LaserJet 1018/).waitFor();
      await fwSection.getByText(/已下发，待确认/).waitFor();
      assert.equal(await fwSection.getByLabel('冷启动固件目标型号').count(),0);
      fwStatus={...fwStatus,last_upload:'ready',usb_needs_fw:false};
      await fwSection.getByText(/已确认固件就绪/).waitFor();
      await push(mode('ready'));
      await fwSection.getByText(/工作台无法向打印机下发冷启动固件/).waitFor();
      assert.equal(await fwSection.getByRole('button',{name:/更换固件/}).count(),0);
      await push(initial);
      fwStatus={...fwStatus,supported:false,partition_size:0};
      await fwSection.getByText(/此设备缺少 prn_fw 分区/).waitFor();
      assert.equal(await fwSection.getByRole('button',{name:/更换固件/}).count(),0);
      fwStatus={...fwStatus,partition_size:262144};
      await fwSection.getByText(/需要至少 512 KiB/).waitFor();
      // Windows RAW setup follows the live USB identity, not the cached firmware or display name.
      const rawSetup = main.getByRole('region', {name:'Windows 打印设置（RAW 9100）'});
      assert.equal(await rawSetup.count(),0); // HP 1018 has no model-specific guide yet.
      fwStatus={...fwStatus,connected_vid:0x03f0,connected_pid:0x2b17,connected_model:'HP LaserJet 1020'};
      await rawSetup.getByText('HP LaserJet 1020', {exact:true}).waitFor({timeout:7000});
      await rawSetup.getByText('192.168.1.52', {exact:true}).waitFor();
      await rawSetup.getByText(/关闭 SNMP 状态查询/).waitFor();
      assert.equal(await rawSetup.getByRole('link',{name:'惠普中国官方驱动下载'}).getAttribute('href'),
        'https://support.hp.com/cn-zh/drivers/hp-laserjet-1020-printer-series/439428');
      assert.ok(await rawSetup.getByText(/不等于 Windows 驱动/).isVisible());
      assert.ok(await page.evaluate(()=>document.querySelector('main').scrollWidth<=document.querySelector('main').clientWidth));
      fwStatus={...fwStatus,connected_vid:0x04f9};
      await rawSetup.waitFor({state:'hidden',timeout:7000});
      // Configurable printer target switching: default USB -> Net TCP 9100 -> back to USB.
      await main.getByText('当前：USB 直连').waitFor();
      await main.getByRole('button',{name:'网络打印机（TCP 9100）'}).click();
      await main.getByPlaceholder(/192\.168\.1\.50/).fill('192.168.1.88');
      await main.getByRole('button',{name:'测试连接'}).click();
      await page.getByText(/连通正常（192\.168\.1\.88:9100）/).waitFor();
      await main.getByRole('button',{name:'保存并生效'}).click();
      await main.getByText('当前：网络 192.168.1.88:9100').waitFor();
      // Network mode must not be blocked by stale USB scan state, and surfaces unreachable probes cleanly.
      await push({...initial,scan:{...initial.scan,reconnect_usb:true,scanner:false},target:{mode:'net',host:'192.168.1.88',port:9100,driver:'generic-pcl5e',probe:'failed',error:'connect timeout'}});
      await main.getByText('网络未通（可重试）').waitFor();
      assert.equal(await main.getByRole('button',{name:'上传并打印'}).isEnabled(),true);
      await main.getByRole('button',{name:'USB 直连（默认）'}).click();
      await main.getByRole('button',{name:'保存并切换为 USB'}).click();
      await main.getByText('当前：USB 直连').waitFor();
      await push(initial);
    } else if (route==='scanner') {
      const start = main.getByRole('button',{name:'开始扫描'});
      await push(mode('attached'));
      await main.getByText(/USB 已由虚拟 USB 独占/).waitFor();
      assert.equal(await start.isEnabled(),false);
      await push(automatic('attached'));
      await main.getByText(/USB 已由虚拟 USB 独占/).waitFor({state:'hidden'});
      assert.equal(await start.isEnabled(),true);
      await push({...mode('attached'),scan_target:{...initial.scan_target,mode:'net',host:'192.168.1.90',probe:'ok'}});
      await main.getByText(/USB 已由虚拟 USB 独占/).waitFor({state:'hidden'});
      assert.equal(await start.isEnabled(),true);
      await push(initial);
      // An explicit network destination is not the default USB printer.
      const explicit = (queue, mode) => ({...initial, target:{...initial.target,mode},
        printer:{...initial.printer,state:'processing',active:4,jobs:[{id:4,queue,name:'Test',state:'processing'}]}});
      await push(explicit(2, 'usb'));
      await page.waitForFunction(() => [...document.querySelectorAll('button')].some(b => b.textContent.includes('开始扫描') && !b.disabled));
      // USB print contention admits a queued scan rather than disabling submission.
      await push(explicit(1, 'net'));
      await page.waitForFunction(() => [...document.querySelectorAll('button')].some(b => b.textContent.includes('开始扫描') && !b.disabled));
      await main.getByText('同一台 USB 设备正在打印。现在可以提交扫描，设备空闲后会自动开始。').waitFor();
      // 1) Network print busy + USB scan -> Start Scan MUST stay enabled.
      await push({...initial,printer:{...initial.printer,state:'processing'},scan:{...initial.scan,scanner:true},target:{mode:'net',host:'192.168.1.88',port:9100,driver:'generic-pcl5e',probe:'ok',error:''},scan_target:{mode:'usb',host:'',port:80,root:'/eSCL',probe:'idle',model:'',error:''}});
      assert.equal(await main.getByRole('button',{name:'开始扫描'}).isEnabled(),true);
      // 2) USB print busy + Network eSCL scan -> probe, save, Start Scan MUST stay enabled.
      await push({...initial,printer:{...initial.printer,state:'processing'},scan:{...initial.scan,scanner:true}});
      assert.equal(await main.getByRole('button',{name:'开始扫描'}).isEnabled(),true);
      await main.getByText('同一台 USB 设备正在打印。现在可以提交扫描，设备空闲后会自动开始。').waitFor();
      await main.getByRole('button',{name:'网络扫描（eSCL / AirScan）'}).click();
      await main.getByPlaceholder(/192\.168\.1\.50/).fill('192.168.1.90');
      await main.getByRole('button',{name:'测试连接'}).click();
      await page.getByText(/eSCL 连通正常（192\.168\.1\.90:80\/eSCL/).waitFor();
      await main.getByRole('button',{name:'保存并生效'}).click();
      await main.getByText('当前：网络 eSCL 192.168.1.90:80').waitFor();
      assert.equal(await main.getByRole('button',{name:'开始扫描'}).isEnabled(),true);
      await main.getByRole('button',{name:'USB 扫描（默认）'}).click();
      await main.getByRole('button',{name:'保存并切换为 USB'}).click();
      await main.getByText('当前：USB 扫描').waitFor();
      await push(initial);
      await main.getByRole('button',{name:'美式信纸'}).waitFor();
      await main.getByRole('button',{name:'黑白',exact:true}).waitFor();
      await main.getByRole('button',{name:'文档白底',exact:true}).waitFor();
      await push({...initial,scan:{...initial.scan,state:'failed',phase:'brother_read',error:'timeout',usb_ep:0x85}});
      await main.getByText('扫描失败：等待扫描仪超时').waitFor();
      await main.getByText(/扫描阶段：读取图像/).waitFor();
      await push({...initial,scan:{...initial.scan,state:'scanning'}});
      const cancel=main.getByRole('button',{name:'取消扫描',exact:true});
      await cancel.click();
      await page.getByText(/取消扫描未获确认.*503/).waitFor();
      assert.equal(await cancel.isEnabled(),true);
      cancelStatus=200;
      await cancel.click();
      await page.getByText('已发送取消请求，请等待扫描停止。').waitFor();
      assert.equal(await cancel.isVisible(),true); // HTTP success isn't a canceled job
      await push({...initial,scan:{...initial.scan,state:'canceled'}});
      await cancel.waitFor({state:'hidden'});
      assert.equal(cancelPosts,2);
      await push(initial);
    } else if (route==='files') {
      await main.getByRole('button',{name:'上传',exact:true}).waitFor();
      assert.equal(await main.getByRole('button',{name:'Upload',exact:true}).count(),0);
      await main.getByText('验收样例.png', {exact:true}).waitFor();
      assert.equal(await main.getByText('损坏的照片.heic', {exact:true}).count(),0);
      assert.equal(await main.getByText('仅打印.png', {exact:true}).count(),0);
      await main.getByRole('heading',{name:/今天/}).waitFor();
    } else {
      await main.getByText('尚未添加页面').waitFor();
      await main.getByRole('button',{name:'证件复印'}).first().click();
      const card=page.getByRole('dialog',{name:'证件复印'});
      await card.getByRole('button',{name:'扫描正面'}).waitFor();
      await card.getByRole('button',{name:'扫描反面'}).waitFor();
      await card.getByRole('button',{name:'完成'}).click();
      await main.getByRole('button',{name:'移除',exact:true}).click();
      await main.locator('input[type=file][accept="application/pdf,image/*"]').setInputFiles([
        {name:'多页1.png',mimeType:'image/png',buffer:png},
        {name:'多页2.png',mimeType:'image/png',buffer:png},
        {name:'保留.png',mimeType:'image/png',buffer:png},
        {name:'要删除.png',mimeType:'image/png',buffer:png},
      ]);
      await main.getByRole('button',{name:'编辑第 4 页'}).locator('img').waitFor();
      assert.equal(await main.getByText('源文件或页面不可用').count(),0);
      await main.getByRole('button',{name:'文档白底增强'}).first().click();
      // A complete export works before deletion.
      await main.getByRole('button',{name:'保存为 PDF'}).click();
      await page.getByText(/已将「文档 .*保存到本地文件/).waitFor();
      await main.getByRole('button',{name:'编辑第 1 页'}).locator('img').waitFor();
      assert.equal(await main.getByText('源文件或页面不可用').count(),0);
      await page.evaluate(async()=>{
        // Simulate another tab deleting the source and broadcasting the change.
        await new Promise((resolve,reject)=>{
          const r=indexedDB.open('printer-web');
          r.onerror=()=>reject(r.error);
          r.onsuccess=()=>{
            const tx=r.result.transaction('files','readwrite');
            tx.oncomplete=()=>{r.result.close();resolve();};
            tx.onabort=()=>reject(tx.error);
            const cursor=tx.objectStore('files').openCursor();
            cursor.onsuccess=()=>{
              const item=cursor.result;
              if (item?.value.name==='要删除.png') item.delete();
              else item?.continue();
            };
          };
        });
        const bc=new BroadcastChannel('printer-web-files');bc.postMessage('changed');bc.close();
      });
      await main.getByRole('button',{name:'编辑第 4 页'}).getByText('源文件或页面不可用').waitFor();
      await main.getByRole('button',{name:'保存为 PDF'}).click();
      await page.getByText(/导出失败：第 4 页的源文件或原始页面已不存在/).waitFor();
    }
    if(name==='mobile')await main.getByRole('link',{name:'返回工作台'}).click();else await page.getByRole('navigation').getByRole('link',{name:'工作台',exact:true}).click();
    await main.getByText('设备空闲').waitFor();
  }
  await push({...initial,printer:{...initial.printer,connected:false}});await main.getByText('未匹配',{exact:true}).waitFor();assert.equal(await main.getByText(initial.printer.model).count(),0);
  await push({...initial,printer:{...initial.printer,model:'Generic PCL5e Laser'},scan:{...initial.scan,scanner:false},target:{mode:'net',host:'192.168.1.88',port:9100,driver:'generic-pcl5e',probe:'ok',error:''}});
  await main.getByText('网络 192.168.1.88:9100',{exact:true}).waitFor();
  await main.getByText('未检测到',{exact:true}).waitFor();
  await main.getByText('设备空闲（网络打印模式）').waitFor();
  await push({...initial,printer:{...initial.printer,model:'Generic PCL5e Laser'},scan:{...initial.scan,scanner:true},target:{mode:'net',host:'192.168.1.88',port:9100,driver:'generic-pcl5e',probe:'ok',error:''}});
  await main.getByText('已识别',{exact:true}).waitFor();
  await push({...initial,scan:{...initial.scan,reconnect_usb:true,scanner:false}});await main.getByText(/USB 传输未结束/).waitFor();
  await push({...initial,scan:{...initial.scan,state:'failed',phase:'StartJob'}});await main.getByText(/上次扫描失败（初始化扫描作业）/).waitFor();
  await page.evaluate(()=>window.stream.onerror());await main.getByText('打印桥正在重连').waitFor();assert.equal(await main.getByText(initial.printer.model).count(),0);
  pollReply={...initial,printer:{...initial.printer,model:'轮询状态样例'}};
  await main.getByRole('heading',{name:'轮询状态样例'}).waitFor();
  const pollCount=polls;
  await push(initial);await main.getByText('设备空闲').waitFor();
  await main.getByRole('heading',{name:initial.printer.model}).waitFor();
  await page.waitForTimeout(2700);
  assert.equal(polls,pollCount,'polling stops once SSE is restored');
  const originalUrl=page.url();
  await page.evaluate(()=>window.originMarker='scan-tab-still-alive');
  const link=name==='desktop'?page.getByRole('navigation').getByRole('link',{name:/USB 诊断/}):main.getByRole('link',{name:/USB 诊断/});
  const [tab]=await Promise.all([page.context().waitForEvent('page'),link.click()]);
  await tab.getByRole('heading',{name:'USB 诊断'}).waitFor();
  assert.equal(await tab.title(), 'USB 诊断 · OnePrint');
  await tab.getByText('扫描失败 · 初始化扫描作业 · 等待超时 · 端点 0x88').waitFor();
  await tab.getByText('已接管扫描接口 1 · OUT 0x03 / IN 0x82').waitFor();
  await tab.getByText(/页尾结束标记还差 1 字节/).waitFor();
  await tab.getByText(/设备行 16\/425.*像素数据还差 603 字节.*空包 250 次，USB 等待超时 0 次/).waitFor();
  await tab.getByText('Brother 读图 · 报文长度超出允许范围（1 至 3856 字节） · 已完成 0 行 · 记录头 0x12 · 声明 65535 字节').waitFor();
  assert.ok(await tab.evaluate(()=>document.documentElement.scrollWidth<=innerWidth && !window.opener));
  if(process.env.PREVIEW_DIR) await tab.screenshot({path:join(process.env.PREVIEW_DIR,`usb-diagnostics-${name}.png`)});
  diagFail=true;await tab.getByRole('button',{name:'立即刷新'}).click();await tab.getByText('当前状态待确认').waitFor();
  diagFail=false;diag.claimed=false;diag.events.unshift({s:80,kind:'detach',a:0,b:0,label:''},
      {s:78,kind:'scan_failed',a:-3,b:0x81,label:'brother_read'});
  await tab.getByText('当前没有已接管的打印接口').waitFor();await tab.getByText('打印机已断开',{exact:false}).waitFor();
  await tab.getByText('扫描失败 · 读取图像 · 协议错误 · 端点 0x81').waitFor();await tab.close();
  assert.equal(page.url(),originalUrl);assert.equal(await page.evaluate(()=>window.originMarker),'scan-tab-still-alive');
  assert.deepEqual(unexpected,[]);await page.close();console.log(`${name}: workbench OK`);
 }
} finally { await browser.close(); }
