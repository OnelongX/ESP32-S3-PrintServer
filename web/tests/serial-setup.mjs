import {chromium} from 'playwright-core';
import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';
const browser=await chromium.launch({channel:process.env.BROWSER_CHANNEL||'msedge',headless:true});
try {
 const page=await browser.newPage({locale:'zh-CN'});
 const errors=[];
 page.on('pageerror',err=>errors.push(err.message));
 page.setDefaultTimeout(6000);
 await page.addInitScript(()=>{
  const frames=window.framesSent=[];
  let rx,joined=false,rebooted=false;
  const port={
   async open(options){if(options.baudRate!==115200)throw Error('baud');},
   async close(){},
   readable:new ReadableStream({start(c){rx=c}}),
   writable:new WritableStream({write(b){
    const line=new TextDecoder().decode(b).trim();
    frames.push(line);
    let payload;
    if(line==='GET /setup/result')payload=joined?'200 {"state":"online","ip":"192.0.2.1"}':rebooted?'200 {"state":"idle","setup":true}':'200 {"state":"idle"}';
    if(line==='POST /setup/scan')payload='202 {"state":"pending"}';
    if(line==='GET /setup/scan-status')payload='200 {"state":"ready","networks":[{"ssid":"实验 +&","rssi":-55,"secure":false}]}';
    if(line.startsWith('POST /setup/connect ') && location.hash==='#station'&&!rebooted){
      rebooted=true;payload='202 {"state":"pending"}';
    }else if(line.startsWith('POST /setup/connect ')){payload='303 {"state":"pending"}';joined=true}
    if(!payload)throw Error('Unexpected command');
    for(const part of ['I (100) USB: connected\r\nONEPR','INT '+payload+'\r\n'])rx.enqueue(new TextEncoder().encode(part));
   }})
  };
  Object.defineProperty(navigator,'serial',{value:{requestPort:async()=>port}});
 });
 await page.goto(pathToFileURL('../tools/setup.html').href);
 await page.click('#open');
 await page.click('#scan');
 await page.locator('#near').selectOption('实验 +&');
 await page.locator('form button').last().click();
 await page.waitForSelector('#visit');
 assert.equal(await page.getAttribute('#visit','href'),'http://192.0.2.1/');
 assert.deepEqual(await page.evaluate(()=>window.framesSent),['GET /setup/result','POST /setup/scan','GET /setup/scan-status','POST /setup/connect ssid=%E5%AE%9E%E9%AA%8C+%2B%26&password=','GET /setup/result']);
 await page.click('#open');
 await page.getByText('已断开',{exact:true}).waitFor();
 await page.goto(pathToFileURL('../tools/setup.html').href+'?test=1#station');
 await page.click('#open');
 await page.fill('#ssid','Lab');
 await page.locator('form button').last().click();
 await page.waitForSelector('#visit',{timeout:10000});
 assert.deepEqual(await page.evaluate(()=>window.framesSent),['GET /setup/result','POST /setup/connect ssid=Lab&password=','GET /setup/result','POST /setup/connect ssid=Lab&password=','GET /setup/result']);
 await page.click('#open');
 assert.deepEqual(errors,[]);
 console.log('Web Serial: 115200, log filtering, scan, encoded open SSID, result URL and disconnect OK');
} finally {await browser.close()}
