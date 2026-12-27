import {chromium} from 'playwright-core';
import assert from 'node:assert/strict';
import {readFile,mkdir} from 'node:fs/promises';
import {createHash} from 'node:crypto';
import {join} from 'node:path';
import {fileURLToPath} from 'node:url';

const site=fileURLToPath(new URL('../../site/',import.meta.url));
const browser=await chromium.launch(process.env.BROWSER_EXE?{executablePath:process.env.BROWSER_EXE}:{channel:'msedge'});
const page=await browser.newPage();
const errors=[];
page.setDefaultTimeout(4500);
page.on('pageerror',e=>errors.push(String(e)));
const pick=k=>page.click('[data-tool='+k+']');
const input=page.locator('#device-ip');
const shot=async name=>{
  if(!process.env.ONEPRINT_SHOTS)return;
  await mkdir(process.env.ONEPRINT_SHOTS,{recursive:true});
  await page.locator('#tools').screenshot({path:join(process.env.ONEPRINT_SHOTS,name+'.png')});
};
try{
  await page.route('**/*',async r=>{
    const u=new URL(r.request().url());
    if(process.env.ONEPRINT_LIVE_OTA==='1'&&u.origin==='https://oneprint.cloud'&&
      (u.pathname==='/api/v1/ota/esp32s3-n16r8/stable.json'||/^\/ota\/v1\/esp32s3-n16r8\/[0-9a-f]{64}\.espota$/.test(u.pathname)))return r.continue();
    if(u.origin!=='http://localhost:8801'||!/^[a-zA-Z0-9_./-]+$/.test(u.pathname))return r.abort();
    return r.fulfill({path:join(site,u.pathname==='/'?'index.html':u.pathname)}).catch(()=>r.abort());
  });
  await page.addInitScript(()=>{
    Object.defineProperty(navigator,'serial',{value:{requestPort:async()=>({
      open:async o=>{window.rate=o.baudRate;},close:async()=>{window.closedPort=true;},
      readable:new ReadableStream({start(c){c.enqueue(new TextEncoder().encode('x'.repeat(40000)+'测试日志'));}})
    })}});
  });
  await page.goto('http://localhost:8801/');
  assert.equal(await page.evaluate(async()=>{const lib=await import('/assets/esptool.js');return !!lib.ESPLoader&&!!lib.Transport;}),true);
  for(const width of [1440,1100,900,820,670,390,320]){
    await page.setViewportSize({width,height:900});
    for(const key of ['flash','setup','ota','debug']){
      await pick(key);
      assert.ok(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth),key+' overflows '+width);
      if(width===1440&&key==='flash'||width===390&&key==='setup')await shot('tools-'+key);
    }
  }
  assert.equal(await page.locator('[data-pane=setup] a').getAttribute('href'),'http://192.168.4.1/');
  if(process.env.ONEPRINT_LIVE_OTA==='1'){
    console.log('Verified public release',await page.evaluate(async()=>{
      const {getPackage}=await import('/flash-core.js');
      const {version,pkg}=await getPackage();return [version,pkg.length];
    }));
  }
  await input.fill('192.168.2.120');
  for(const [key,path] of [['setup','setup'],['ota','update'],['debug','usb-diagnostics.html']]){
    await pick(key);
    assert.equal(await page.getAttribute('#device-open','href'),'http://192.168.2.120/'+path);
  }
  for(const h of ['192.168.4.1@bad.com','8.8.8.8','javascript:alert()','172.32.0.1','10.2.256.5','10.0.0.02']){
    await input.fill(h);assert.equal(await page.getAttribute('#device-open','href'),null);
  }
  await input.fill('Oneprint.local');
  assert.equal(await page.getAttribute('#desk-open','href'),'http://oneprint.local/#/');
  await page.click('#serial-connect');
  await page.waitForFunction(()=>document.querySelector('#serial-output').textContent.endsWith('测试日志'));
  assert.equal((await page.textContent('#serial-output')).length,32768);
  assert.equal(await page.evaluate(()=>window.rate),115200);
  await pick('flash');assert.ok(await page.isDisabled('#flash-now'));
  await pick('debug');await page.click('#serial-clear');await page.click('#serial-connect');
  await page.waitForFunction(()=>window.closedPort);
  await pick('flash');
  const put=buffer=>page.setInputFiles('#flash-file',{name:'test.espota',mimeType:'application/octet-stream',buffer});
  const waitResult=t=>page.locator('#flash-result').filter({hasText:t}).waitFor();
  await put(Buffer.alloc(5000));await page.click('#flash-now');await waitResult('格式不正确');
  if(process.env.ONEPRINT_SITE_OTA){
    const pkg=await readFile(process.env.ONEPRINT_SITE_OTA),version=pkg.toString('ascii',8,40).split('\0')[0];
    const sha256=createHash('sha256').update(pkg).digest('hex'),target='esp32s3-n16r8';
    const release={version,sha256,size:pkg.length,url:'https://oneprint.cloud/ota/v1/'+target+'/'+sha256+'.espota'};
    await page.route('https://oneprint.cloud/**',r=>r.fulfill({headers:{'access-control-allow-origin':'*'},body:r.request().url()===release.url?pkg:JSON.stringify({schema:1,channel:'stable',target,release})}));
    const bad=Buffer.from(pkg);bad[100]^=1;
    await put(bad);await page.click('#flash-now');await waitResult('签名不正确');
    await put(pkg);page.once('dialog',d=>d.dismiss());await page.click('#flash-now');await waitResult('已取消');
    await page.reload();
    await page.route('**/assets/esptool.js',r=>r.fulfill({contentType:'text/javascript',body:`
      export class Transport {async disconnect(){window.disconnected=true}}
      export class ESPLoader {
        chip={CHIP_NAME:'ESP32-S3',getPsramCap:async()=>window.cap};
        async main(){await this.runStub()}
        async runStub(){}
        async getSecurityInfo(){return {parsedFlags:{SECURE_BOOT_EN:!!window.protectedBoard},flashCryptCnt:0}}
        async detectFlashSize(){return '16MB'}
        async writeFlash(o){window.writes=[o.eraseAll,...o.fileArray.map(f=>[f.address,f.data.length])];o.reportProgress(0,1,1)}
        async after(v){window.resetMode=v}
      }`}));
    page.on('dialog',d=>d.accept());
    await page.click('#flash-now');await waitResult('未检测到 8 MB');
    assert.equal(await page.evaluate(()=>window.writes),undefined);
    await page.evaluate(()=>{window.cap=1;window.protectedBoard=true;});
    await page.click('#flash-now');await waitResult('安全启动');
    assert.equal(await page.evaluate(()=>window.writes),undefined);
    await page.evaluate(()=>{window.protectedBoard=false;window.disconnected=false;});
    await page.click('#flash-now');await waitResult('已写入');
    const [all,app,boot,parts,init]=await page.evaluate(()=>window.writes);
    assert.equal(all,false);assert.deepEqual(app,[0x20000,pkg.length-140]);
    assert.equal(boot[0],0);assert.equal(parts[0],0x8000);assert.deepEqual(init,[0xf000,8192]);
    assert.ok(await page.evaluate(()=>window.resetMode==='hard_reset'&&window.disconnected));
    await pick('ota');
    const download=page.waitForEvent('download');await page.click('#ota-download');
    assert.equal((await download).suggestedFilename(),'OnePrint-'+version+'.espota');
    console.log('Verified signed fixture, cancellation, chip guard, simulated flash and OTA download',version);
  }else console.log('SKIP signed fixture: set ONEPRINT_SITE_OTA');
  assert.deepEqual(errors,[]);
  console.log('PASS site tools, local links, serial monitor, bundle, layout');
}finally{await browser.close();}
