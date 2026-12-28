import {chromium} from 'playwright-core';
import assert from 'node:assert/strict';
import {readFile,mkdir} from 'node:fs/promises';
import {createHash} from 'node:crypto';
import {join} from 'node:path';
import {fileURLToPath} from 'node:url';

const site=fileURLToPath(new URL('../../site/',import.meta.url));
const browser=await (process.env.BROWSER_EXE?chromium.launch({executablePath:process.env.BROWSER_EXE}):chromium.launch({channel:'chrome'}).catch(()=>chromium.launch({channel:'msedge'})));
const page=await browser.newPage();
const errors=[];
page.setDefaultTimeout(4500);
page.on('pageerror',e=>errors.push(String(e)));
const pick=k=>page.click('[data-tool='+k+']');
const input=page.locator('#device-ip');
const shot=async name=>{
  if(!process.env.ONEPRINT_SHOTS)return;
  await mkdir(process.env.ONEPRINT_SHOTS,{recursive:true});
  await page.locator('#tool-dialog').screenshot({path:join(process.env.ONEPRINT_SHOTS,name+'.png')});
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
  const modal=page.locator('#tool-dialog');
  assert.ok(!await modal.isVisible());
  await page.click('.actions [data-launch=flash]');
  assert.ok(await modal.isVisible());
  assert.match(await page.textContent('#flash-output'),/Web Serial/);
  await page.click('#use-ota');
  assert.ok(await page.isVisible('[data-pane=ota]'));
  await page.keyboard.press('Escape');
  assert.ok(!await modal.isVisible());
  for(const selector of ['.wechat','.wxpay','.ali']){
    const code=page.locator('.contact '+selector);
    await code.click();
    const url=await code.locator('img').getAttribute('src');
    assert.equal(await page.getAttribute('#qr-large img','src'),url);
    assert.equal(await page.getAttribute('#qr-dialog a','href'),'http://localhost:8801/'+url);
    await page.click('#qr-dialog .dismiss');
  }
  for(const width of [1440,1100,900,820,780,670,535,460,390,320]){
    await page.setViewportSize({width,height:900});
    for(const key of ['flash','setup','ota','debug']){
      await page.click('#tools [data-launch='+key+']');
      assert.ok(await page.isVisible('[data-pane='+key+']'));
      assert.ok(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth&&
        ['#tool-dialog','#contact','#tools'].every(s=>{const e=document.querySelector(s);return e.scrollWidth<=e.clientWidth;})),key+' overflows '+width);
      if(width===1440&&key==='flash'||width===390&&key==='setup')await shot('tools-'+key);
      await page.click('#tool-close');
    }
  }
  await page.locator('.hotspot img').evaluate(img=>img.decode());
  assert.equal(await page.locator('[data-pane=setup] .hotspot a').getAttribute('href'),'http://192.168.4.1/setup');
  if(process.env.ONEPRINT_LIVE_OTA==='1'){
    console.log('Verified public release',await page.evaluate(async()=>{
      const {getPackage}=await import('/flash-core.js');
      const {version,pkg}=await getPackage();return [version,pkg.length];
    }));
  }
  await page.click('#tools [data-launch=setup]');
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
  await pick('setup');assert.ok(await page.isDisabled('#wifi-port')&&await page.isVisible('#wifi-occupied'));
  await pick('debug');await page.click('#serial-clear');await page.click('#serial-connect');
  await page.waitForFunction(()=>window.closedPort);
  await pick('flash');
  const put=buffer=>page.setInputFiles('#flash-file',{name:'test.espota',mimeType:'application/octet-stream',buffer});
  const waitResult=t=>page.locator('#flash-result').filter({hasText:t}).waitFor();
  await page.setInputFiles('#flash-file',{name:'full.bin',mimeType:'application/octet-stream',buffer:Buffer.alloc(5000)});
  await waitResult('不能直接');assert.ok(await page.isDisabled('#flash-now'));
  await page.click('#flash-stable');assert.ok(await page.isEnabled('#flash-now'));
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
    await page.click('.actions [data-launch=flash]');
    await page.route('**/assets/esptool.js',r=>r.fulfill({contentType:'text/javascript',body:`
      export class Transport {async disconnect(){window.disconnected=true}}
      export class ESPLoader {
        chip={CHIP_NAME:'ESP32-S3',getPsramCap:async()=>window.cap};
        constructor({terminal}){this.terminal=terminal}
        async main(){this.terminal.writeLine('Connected aa:bb:cc:dd:ee:ff');await this.runStub()}
        async runStub(){}
        async getSecurityInfo(){return {parsedFlags:{SECURE_BOOT_EN:!!window.protectedBoard},flashCryptCnt:0}}
        async detectFlashSize(){return '16MB'}
        async writeFlash(o){
          window.writes=[o.eraseAll,...o.fileArray.map(f=>[f.address,f.data.length])];
          const image=new Uint8Array(16777216).fill(255);
          for(const [i,f] of o.fileArray.entries()){image.set(f.data,f.address);o.reportProgress(i,1,1)}
          window.merged=Array.from(new Uint8Array(await crypto.subtle.digest('SHA-256',image)),x=>x.toString(16).padStart(2,'0')).join('');
          await new Promise(done=>window.finishWrite=done)
        }
        async after(v){window.resetMode=v}
      }`}));
    page.on('dialog',d=>d.accept());
    await page.click('#flash-now');await waitResult('未检测到 8 MB');
    assert.equal(await page.evaluate(()=>window.writes),undefined);
    await page.evaluate(()=>{window.cap=1;window.protectedBoard=true;});
    await page.click('#flash-now');await waitResult('安全启动');
    assert.equal(await page.evaluate(()=>window.writes),undefined);
    await page.evaluate(()=>{window.protectedBoard=false;window.disconnected=false;});
    await page.click('#flash-now');
    await page.waitForFunction(()=>!!window.finishWrite);
    await page.keyboard.press('Escape');
    assert.ok(await modal.isVisible()&&await page.isDisabled('#tool-close')&&await page.isDisabled('#use-ota'));
    await page.evaluate(()=>window.finishWrite());
    await page.locator('#install-done').filter({hasText:'已写入'}).waitFor();
    assert.ok(await page.isVisible('[data-pane=setup]'));
    await pick('flash');
    await waitResult('已写入');
    const log=await page.textContent('#flash-output');
    assert.match(log,/签名及内容校验通过/);
    assert.match(log,/Connected \[MAC\]/);
    assert.ok(!log.includes('aa:bb:cc:dd:ee:ff'));
    assert.match(log,/0x20000.*0x00000.*0x08000.*0x0f000/);
    assert.equal(await page.locator('#flash-progress').evaluate(p=>p.value),100);
    if(process.env.ONEPRINT_SITE_FULL){
      const full=await readFile(process.env.ONEPRINT_SITE_FULL);
      assert.equal(full.length,16777216);
      assert.equal(await page.evaluate(()=>window.merged),createHash('sha256').update(full).digest('hex'));
      console.log('Blank N16R8 web flash matches 16 MiB full image',version);
    }
    const logs=page.waitForEvent('download');await page.click('#flash-save');
    assert.equal((await logs).suggestedFilename(),'OnePrint-flash.txt');
    await page.click('#flash-clear');assert.equal(await page.textContent('#flash-output'),'');
    const [all,app,boot,parts,init]=await page.evaluate(()=>window.writes);
    assert.equal(all,false);assert.deepEqual(app,[0x20000,pkg.length-140]);
    assert.equal(boot[0],0);assert.equal(parts[0],0x8000);assert.deepEqual(init,[0xf000,8192]);
    assert.ok(await page.evaluate(()=>window.resetMode==='hard_reset'&&window.disconnected));
    await pick('ota');
    const download=page.waitForEvent('download');await page.click('#ota-download');
    assert.equal((await download).suggestedFilename(),'OnePrint-'+version+'.espota');
    console.log('Verified signed fixture, cancellation, chip guard, simulated flash and OTA download',version);
  }else console.log('SKIP signed fixture: set ONEPRINT_SITE_OTA');
  if(await modal.isVisible())await page.click('#tool-close');
  await page.setViewportSize({width:1360,height:910});
  await page.click('.actions [data-launch=setup]');
  assert.ok(await page.isVisible('[data-pane=setup]'));
  await page.evaluate(()=>{
    window.sent=0;window.closedSetup=0;
    navigator.serial.requestPort=async()=>{
      let controller,setup=!!window.firstBoot,booting=setup,connected=false,failed=false;
      const reply=(code,info)=>{
        const bytes=new TextEncoder().encode('boot messages\r\nONEPRINT '+code+' '+JSON.stringify(info)+'\r\n');
        controller.enqueue(bytes.slice(0,25));controller.enqueue(bytes.slice(25));
      };
      return {
        open:async o=>{window.rate=o.baudRate;},
        close:async()=>{window.closedSetup++;},
        readable:new ReadableStream({start(c){controller=c}}),
        writable:new WritableStream({write(data){
          const line=new TextDecoder().decode(data).trim();
          if(line==='GET /setup/result'&&booting){booting=false;reply(202,{state:'pending',setup:false,ip:''});}
          else if(line==='GET /setup/result')reply(200,{state:connected?'online':failed?'error':'idle',setup,ip:connected?'192.168.1.92':''});
          else if(line==='POST /setup/scan')reply(202,{state:'pending'});
          else if(line==='GET /setup/scan-status')reply(200,{state:'ready',networks:[
            {ssid:'测试 + &',secure:true,rssi:-45},{ssid:'Guest',supported:false}
          ]});
          else if(line.startsWith('POST /setup/connect ')){
            const params=new URLSearchParams(line.slice(20));
            window.sent++;window.formOk=params.get('ssid')==='测试 + &'&&params.get('password')==='sample+123';
            if(setup){failed=window.firstBoot&&!window.formOk;connected=!failed;reply(303,{state:'pending'});}
            else{setup=true;reply(202,{state:'pending'});}
          }
        }})
      };
    };
  });
  await page.click('#wifi-port');
  await page.click('#wifi-scan');
  await page.waitForFunction(()=>document.querySelector('#wifi-list').options.length===3);
  assert.ok(await page.locator('#wifi-list option').last().isDisabled());
  await page.selectOption('#wifi-list','测试 + &');
  assert.equal(await page.inputValue('#wifi-ssid'),'测试 + &');
  await page.fill('#wifi-password','sample+123');
  await page.click('#wifi-fields button[type=submit]');
  await page.locator('#wifi-online').waitFor({timeout:12000});
  assert.equal(await page.getAttribute('#wifi-online a','href'),'http://192.168.1.92/');
  assert.deepEqual(await page.evaluate(()=>[window.sent,window.formOk,window.rate]),[2,true,115200]);
  assert.equal(await page.inputValue('#wifi-password'),'');
  assert.ok(!(await page.textContent('body')).includes('sample+123'));
  assert.ok(await page.isDisabled('[data-tool=flash]'));
  await page.click('#tool-close');
  await page.waitForFunction(()=>window.closedSetup===1);
  // A fresh AP should wait for its startup, then accept a single submission per attempt.
  await page.evaluate(()=>{window.firstBoot=true;window.sent=0;});
  await page.click('.actions [data-launch=setup]');
  await page.click('#wifi-port');
  await page.locator('#wifi-status').filter({hasText:'正在连接'}).waitFor();
  assert.ok(!await page.isVisible('#wifi-form'));
  await page.fill('#wifi-ssid','测试 + &');
  await page.fill('#wifi-password','invalid1');
  await page.click('#wifi-fields button[type=submit]');
  await page.locator('#wifi-status').filter({hasText:'连接失败'}).waitFor();
  assert.equal(await page.inputValue('#wifi-password'),'');
  assert.ok(!await page.isVisible('#wifi-online'));
  assert.equal(await page.evaluate(()=>window.sent),1);
  await page.fill('#wifi-password','sample+123');
  await page.click('#wifi-fields button[type=submit]');
  await page.locator('#wifi-online').waitFor();
  assert.equal(await page.evaluate(()=>window.sent),2);
  await page.click('#tool-close');
  await page.waitForFunction(()=>window.closedSetup===2);
  console.log('PASS first boot pending, AP connection failure, manual retry and no duplicate sends');
  await page.goto('http://localhost:8801/#wifi-setup');
  await page.locator('[data-pane=setup]').waitFor();
  console.log('PASS serial provisioning, restart handoff, private IP, cleanup, entry points');
  assert.deepEqual(errors,[]);
  console.log('PASS site tools, local links, serial monitor, bundle, layout');
}finally{await browser.close();}
