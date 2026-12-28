import { chromium } from 'playwright-core';
import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';

// Mock the entire origin. No printer or private scans needed.
const browser = await chromium.launch(process.env.BROWSER_EXE ? { executablePath: process.env.BROWSER_EXE } : {channel:'chrome'});
try {
  const page = await browser.newPage({viewport:{width:390,height:844}});
  page.setDefaultTimeout(7000);
  const offsets = [];
  const state = {
    printer:{name:'Test',connected:true,model:'HP DeskJet 2700',state:'idle',jobs:[],reasons:[],supplies:[]},
    scan:{scanner:true,hpEscl:true,state:'done',mode:'last',recent:true,id:'test-1',last_id:'test-1',
      width:2,height:2,lines:2,dpi:300,paper:'a4',elapsed:18},
    scan_target:{mode:'usb',host:'',port:80,root:'/eSCL',probe:'idle',model:'',error:''}
  };
  const jpeg = Buffer.from(await page.evaluate(() => {
    const c = document.createElement('canvas');
    c.width = c.height = 2;
    return c.toDataURL('image/jpeg').split(',')[1];
  }), 'base64');
  await page.addInitScript(() => {
    window.EventSource = class extends EventTarget {
      constructor(){ super(); window.stream = this; }
      close(){}
    };
    const add = IDBObjectStore.prototype.add;
    IDBObjectStore.prototype.add = function(...args) {
      if (this.name === 'files' && !window.retried) {
        window.retried = true;
        throw new DOMException('Quota exceeded', 'QuotaExceededError');
      }
      return add.apply(this,args);
    };
  });
  await page.route('**/*', async route => {
    const url = new URL(route.request().url());
    const path = url.pathname;
    if (path === '/' || /^\/assets\/[\w.-]+\.(m?js|css)$/.test(path))
      return route.fulfill({path:fileURLToPath(new URL('../dist'+(path==='/'?'/index.html':path),import.meta.url))});
    if (path === '/api/state') return route.fulfill({json:state});
    if (path !== '/scan/last.jpg') return route.fulfill({status:404});
    const offset = Number(url.searchParams.get('from'));
    offsets.push(offset);
    if (offsets.length === 2) return route.abort('connectionreset');
    const first = offsets.length === 1;
    return route.fulfill({contentType:'image/jpeg',headers:{'X-Scan-State':first?'scanning':'done'},
      body:jpeg.subarray(offset,first?64:undefined)});
  });
  await page.goto('http://workbench.test/');
  await page.waitForFunction(() => window.stream !== undefined);
  const push = () => page.evaluate(data => window.stream.dispatchEvent(new MessageEvent('state',{data:JSON.stringify(data)})),state);
  await push();
  await page.getByText('扫描',{exact:true}).filter({visible:true}).first().click();
  await page.getByText(/已收到扫描件.*存储空间不足/).waitFor();
  assert.deepEqual(offsets,[0,64,64]);
  await push();
  assert.equal(await page.getByText('打开原图').getAttribute('href'),'/scan/last.jpg?id=test-1');
  await page.getByText('重新接收').click();
  await page.getByText('打印副本',{exact:true}).waitFor();
  assert.deepEqual(offsets,[0,64,64,0]);
  assert.equal(await page.getByText(/未能保存到本地/).count(),0);
  console.log('PASS: interrupted read, storage failure, original link and retry');
} finally {
  await browser.close();
}
