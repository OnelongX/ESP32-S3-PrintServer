// Run after npm run build. Entire origin is mocked; no board, LAN or user files.
// Optional: BROWSER_EXE (Chromium executable), PREVIEW_DIR (PNG output).
import { chromium } from 'playwright-core';
import assert from 'node:assert/strict';
import { mkdir, readFile } from 'node:fs/promises';
import { join } from 'node:path';
const browser = await chromium.launch(process.env.BROWSER_EXE ? { executablePath: process.env.BROWSER_EXE } : {channel:'chrome'});
const initial = { printer:{name:'演示打印桥', model:'Brother MFC-7360', connected:true, state:'idle', message:'Ready', jobs:[], reasons:[], supplies:[]}, scan:{ scanner:true,state:'idle',recent:false,last:0 } };
try {
 for (const [name,width,height] of [['mobile',390,844],['desktop',1280,830]]) {
  const page = await browser.newPage({viewport:{width,height},colorScheme:'light',locale:'en-US'});
  // Exercise a browser where bitmap decoding rejects but normal image rendering works.
  if (name==='mobile') await page.addInitScript(()=>{
    window.createImageBitmap=async()=>{throw new DOMException('bitmap decoding unavailable','NotSupportedError');};
  });
  const unexpected=[];
  let diagFail=false;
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
      if(path==='/update/status') return route.fulfill({contentType:'text/plain',body:'test\ntest\ntest\ntest'});
      if(path==='/' || /^\/assets\/[\w.-]+\.(js|css)$/.test(path)) return route.fulfill({contentType:path==='/'?'text/html; charset=utf-8':path.endsWith('.css')?'text/css':'text/javascript',body:await readFile(new URL('../dist'+(path==='/'?'/index.html':path),import.meta.url))});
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
  const main=page.locator('main'); const push=s=>page.evaluate(data=>window.stream.dispatchEvent(new MessageEvent('state',{data:JSON.stringify(data)})),s);
  await main.getByText('正在读取打印桥状态…').waitFor();
  await push(initial); await main.getByRole('heading',{name:initial.printer.model}).waitFor();
  await main.getByText('设备空闲').waitFor(); await main.getByText('固件更新').waitFor();
  await main.getByText('0 个文件').waitFor();
  assert.ok(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth && document.querySelector('main').scrollWidth<=document.querySelector('main').clientWidth));
  if(process.env.PREVIEW_DIR){await mkdir(process.env.PREVIEW_DIR,{recursive:true});await page.screenshot({path:join(process.env.PREVIEW_DIR,`workbench-${name}.png`)});}
  for(const [route,label] of [['printer','文件打印'],['scanner','网页扫描'],['files','本地文件'],['process','文档处理']]){
    await main.getByRole('link',{name:new RegExp(label)}).click();
    await page.waitForFunction(title=>document.title.startsWith(title),label); assert.equal(new URL(page.url()).hash,'#/'+route);
    if (route==='printer') {
      await main.getByText('就绪', {exact:true}).waitFor();
      await push({...initial,printer:{...initial.printer,state:'stopped',message:'Out of paper',reasons:['media-empty-error'],supplies:[{name:'Black',color:'#000000',level:-2}]}});
      await main.getByText('缺纸，请装入纸张').waitFor();
      await main.getByText('黑色', {exact:true}).waitFor();
      await main.getByText('未知', {exact:true}).waitFor();
      await main.getByRole('button',{name:'从本地文件打印'}).click();
      await page.getByRole('dialog',{name:'选择要打印的文件'}).getByText('暂无文件，请先上传。').waitFor();
      await page.getByRole('button',{name:'关闭',exact:true}).click();
      await push(initial);
      await main.locator('input[type=file]').setInputFiles({name:'验收样例.png',mimeType:name==='mobile'?'application/octet-stream':'image/png',buffer:Buffer.from(
        'iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAEUlEQVR4nGNQMnYJTStngFAAFtUDl8OfiBsAAAAASUVORK5CYII=','base64')});
      const dialog=page.getByRole('dialog',{name:'打印：验收样例.png'});
      await dialog.getByRole('button',{name:'适合页面'}).waitFor();
      await dialog.getByRole('button',{name:'黑白',exact:true}).waitFor();
      await dialog.locator('canvas.sheet').waitFor();
      await dialog.getByRole('button',{name:'关闭',exact:true}).click();
      // An unreadable photo must not be saved or silently submitted to IPP.
      await main.locator('input[type=file]').setInputFiles({name:'损坏的照片.heic',mimeType:'application/octet-stream',buffer:Buffer.from('not an image')});
      await page.getByText(/无法读取这张 HEIC\/HEIF 照片/).waitFor();
      assert.equal(await page.getByRole('dialog').count(),0);
    } else if (route==='scanner') {
      await main.getByRole('button',{name:'美式信纸'}).waitFor();
      await push({...initial,scan:{...initial.scan,state:'failed',phase:'brother_read',error:'timeout',usb_ep:0x85}});
      await main.getByText('扫描失败：等待扫描仪超时').waitFor();
      await main.getByText(/扫描阶段：读取图像/).waitFor();
      await push(initial);
    } else if (route==='files') {
      await main.getByText('验收样例.png', {exact:true}).waitFor();
      assert.equal(await main.getByText('损坏的照片.heic', {exact:true}).count(),0);
      await main.getByRole('heading',{name:/今天/}).waitFor();
    } else {
      await main.getByText('尚未添加页面').waitFor();
      await main.getByRole('button',{name:'证件复印'}).first().click();
      const card=page.getByRole('dialog',{name:'证件复印'});
      await card.getByRole('button',{name:'扫描正面'}).waitFor();
      await card.getByRole('button',{name:'扫描反面'}).waitFor();
      await card.getByRole('button',{name:'完成'}).click();
    }
    if(name==='mobile')await main.getByRole('link',{name:'返回工作台'}).click();else await page.getByRole('navigation').getByRole('link',{name:'工作台',exact:true}).click();
    await main.getByText('设备空闲').waitFor();
  }
  await push({...initial,printer:{...initial.printer,connected:false}});await main.getByText('未匹配',{exact:true}).waitFor();assert.equal(await main.getByText(initial.printer.model).count(),0);
  await push({...initial,scan:{...initial.scan,reconnect_usb:true,scanner:false}});await main.getByText(/USB 传输未结束/).waitFor();
  await push({...initial,scan:{...initial.scan,state:'failed',phase:'StartJob'}});await main.getByText(/上次扫描失败（初始化扫描作业）/).waitFor();
  await page.evaluate(()=>window.stream.onerror());await main.getByText('打印桥正在重连').waitFor();assert.equal(await main.getByText(initial.printer.model).count(),0);
  await push(initial);await main.getByText('设备空闲').waitFor();
  const originalUrl=page.url();
  await page.evaluate(()=>window.originMarker='scan-tab-still-alive');
  const link=name==='desktop'?page.getByRole('navigation').getByRole('link',{name:/USB 诊断/}):main.getByRole('link',{name:/USB 诊断/});
  const [tab]=await Promise.all([page.context().waitForEvent('page'),link.click()]);
  await tab.getByRole('heading',{name:'USB 诊断'}).waitFor();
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