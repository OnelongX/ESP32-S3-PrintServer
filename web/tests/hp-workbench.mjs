// Test the exact gzip embedded in the firmware. Every request is intercepted.
import {chromium} from 'playwright-core';
import {readFileSync,mkdirSync} from 'node:fs';
import {gunzipSync} from 'node:zlib';
import assert from 'node:assert/strict';
import {buildPdf} from '../src/lib/pdfwriter.ts';

const version = JSON.parse(readFileSync('package.json','utf8')).version;
assert.ok(readFileSync('../CMakeLists.txt','utf8').includes('set(PROJECT_VER "'+version+'")'));
const origin = 'http://oneprinthp.test';
const board = {
  ap:true, apname:'OnePrintHP-Setup', phase:'online',ip:'192.168.4.20',ssid:'Studio',
  usbGeneration:3,hdCapable:true,lastJob:{pages:2,totalMs:6543,bytes:314572,lastDpi:1200,lastBpp:2,dual:true},
  net_ms:500,convert_ms:5400,usb_ms:1000,
  jobs:0, state:2, webResults:[], drivers:[
    {key:'hp1018',brand:'HP',model:'LaserJet 1018',download:true},
    {key:'hp1020',brand:'HP',model:'LaserJet 1020',download:true},
    {key:'hp1022',brand:'HP',model:'LaserJet 1022',download:false},
    {key:'hp1005',brand:'HP',model:'LaserJet 1005',download:true,localPrint:false},
    {key:'hpp1005',brand:'HP',model:'LaserJet P1005',download:true,localPrint:false,ramOnly:true},
    {key:'hpp1006',brand:'HP',model:'LaserJet P1006',download:true,localPrint:false},
    {key:'hpp1007',brand:'HP',model:'LaserJet P1007',download:true,localPrint:false},
    {key:'hpp1008',brand:'HP',model:'LaserJet P1008',download:true,localPrint:false},
    {key:'hpp1505',brand:'HP',model:'LaserJet P1505',download:true,localPrint:false}
  ],
  diagnostics:{driver:'hp1020',installed:'hp1020',version,partition:'ota_0',
    usb:'03F0:2B17',manufacturer:'HP',model:'LaserJet 1020',knownBrand:'HP',knownModel:'LaserJet 1020',
    driverMatch:true,stage:'就绪',runtimeStored:true,uptime:132,reset:'上电',wifiLosses:0,dhcpRetries:0,
    internalMinKB:82,psramKB:6210,printLanguage:'ZjStream',support:'已支持'}
};
const errors=[], uploads=[], converted=[];
const browser=await chromium.launch({channel:process.env.BROWSER_CHANNEL || 'msedge',headless:true});
const page=await browser.newPage({viewport:{width:1366,height:900},locale:'zh-CN'});
page.setDefaultTimeout(8000);
page.on('pageerror',e=>{console.error(e);errors.push(e.message)});
await page.route('**/*',async route=>{
  const r=route.request(),u=new URL(r.url());
  if(u.origin===origin){
    if(['/', '/pdf.mjs','/worker.mjs'].includes(u.pathname)){
      const path=u.pathname==='/'?'web':u.pathname.slice(1,-4);
      return route.fulfill({contentType:path==='web'?'text/html; charset=utf-8':'text/javascript',
        body:gunzipSync(readFileSync('../main/'+path+'.gz'))});
    }
    assert.equal(r.headers()['x-print-key'],undefined);
    if(u.pathname==='/state')return route.fulfill({json:board});
    if(u.pathname==='/api/settings/cloud'){
      assert.equal(r.headers()['content-type'],'application/x-espprint-settings');
      if(r.postData()==='support:invite'){
        assert.equal(board.cups.remoteOnline,true);
        return route.fulfill({json:{permanent:true,rows:Array(21).fill('10'.repeat(10)+'1')}});
      }
      assert.ok(['print-on','print-off'].includes(r.postData()));
      board.cups.remoteOnline=board.cups.remotePrint=r.postData()==='print-on';
      return route.fulfill({json:{ok:true}});
    }
    if(u.pathname==='/driver'){
      assert.equal(r.headers()['x-print-cache'],'empty');
      assert.equal(r.postData(),'hpp1005');
      Object.assign(board.diagnostics,{autoKey:'hpp1005',autoGeneration:9,autoDriver:'done',ramInstalled:'hpp1005'});
      return route.fulfill({json:{ok:true,generation:9}});
    }
    if(u.pathname==='/api/cups-match'){
      assert.equal(r.headers()['x-oneprint-match'],'on');
      board.cups.enabled=true;board.cups.ready=true;board.cups.message='云端驱动就绪';
      return route.fulfill({json:{ok:true}});
    }
    if(u.pathname==='/api/cups-print'){
      if(r.method()==='GET')return route.fulfill({json:{generation:1,ready:true,ticket:'a'.repeat(32)}});
      assert.equal(r.headers()['x-oneprint-cups-ticket'],'a'.repeat(32));
      assert.equal(r.headers()['content-type'],'application/x-oneprint-cups-pdf');
      converted.push(r.postDataBuffer());
      return route.fulfill({json:{sent:true}});
    }
    if(u.pathname==='/print'){
      assert.equal(r.headers()['x-print-generation'],String(board.usbGeneration));
      const bytes=r.postDataBuffer();
      uploads.push(bytes);
      const id=++board.jobs;
      board.webResults.unshift(id);
      board.state=6;
      return route.fulfill({body:'已提交 #'+id});
    }
    if(u.pathname==='/scan')return route.fulfill({json:[]});
  }
  errors.push(r.url());
  return route.abort();
});
const go=async path=>{
  await page.evaluate(path=>location.hash='#/'+path,path);
  await page.waitForFunction(path=>[...document.querySelectorAll('nav a[aria-current]')].some(a=>a.hash==='#/'+path.split('/')[0]),path);
};
mkdirSync('test-results',{recursive:true});
try{
  await page.goto(origin);
  assert.equal(await page.locator('#login,#key,#signOut').count(),0);
  await page.waitForSelector('.device h2');
  assert.ok((await page.innerText('.sidebar .foot')).includes('固件 '+version));
  assert.match(await page.innerText('.device h2'),/LaserJet 1020/);
  await page.screenshot({path:'test-results/home.png'});
  for(const [path,selector] of [['printers','#idcard'],['settings/network','#banner'],['maintenance','#otaCheck'],['printers','#idcard'],['process/card','.toolbar'],['files','.content h1'],['printer','details summary']]){
    await go(path);
    await page.waitForSelector(selector);
  }
  await go('settings');
  await page.waitForSelector('main #driverPick');
  await page.selectOption('#driverPick','hpp1005');
  assert.match(await page.innerText('#autoHelp'),/仅缓存在内存/);
  assert.equal(await page.innerText('#autoDriver'),'预下载到打印桥');
  await page.click('#autoDriver');
  await page.locator('#dlTitle').filter({hasText:'已就绪'}).waitFor();
  await page.waitForSelector('#dlMask',{state:'hidden'});
  assert.equal(board.diagnostics.installed,'hp1020');
  assert.ok(await page.locator('#autoDriver').isDisabled());
  assert.equal(uploads.length,0);
  await page.selectOption('#driverPick','hp1018');
  page.once('dialog',dialog=>dialog.dismiss());
  await page.click('#autoDriver');
  assert.equal(board.diagnostics.installed,'hp1020');
  Object.assign(board.diagnostics,{autoKey:'',autoDriver:'',ramInstalled:''});
  await page.selectOption('#driverPick','');
  assert.equal(await page.getByText('打开配网页').getAttribute('href'),'/setup');
  await go('maintenance');
  page.once('dialog',dialog=>dialog.dismiss());
  await page.click('#otaCheck');
  await go('printer');
  await go('printers');
  await page.getByText(/末页输入 1200 dpi/).waitFor();
  await go('printer');
  const img=readFileSync('../assets/bingo-wechat.jpg');
  const pdf=await buildPdf([1,2].map(()=>({w:595,h:842,images:[{jpeg:img,px:1152,py:1152,x:32,y:40,w:112,h:112}]})));
  await page.locator('main input[type=file][hidden]').first().setInputFiles({
    name:'sample.pdf',mimeType:'application/pdf',buffer:Buffer.from(await pdf.arrayBuffer())});
  await page.waitForSelector('.preview canvas');
  await page.getByPlaceholder(/留空打印全部/).fill('2');
  const quality=page.getByLabel('打印质量');
  assert.equal(await quality.inputValue(),'auto');
  assert.equal(await quality.locator('option').count(),4);
  await quality.selectOption('hd');
  await page.getByPlaceholder('新预设名称').fill('细字');
  await page.getByRole('button',{name:'保存当前设置'}).click();
  await quality.selectOption('fast');
  await page.getByRole('button',{name:'应用',exact:true}).click();
  assert.equal(await quality.inputValue(),'hd');
  await quality.selectOption('auto');
  await page.getByLabel('增加份数').click();
  await page.locator('.modal footer .primary').click();
  await page.waitForSelector('.modal',{state:'detached',timeout:45000});
  assert.equal(uploads.length,2);
  for(const body of uploads) {
    const record=body.indexOf('JZJZ')+4+52;
    assert.deepEqual([60,72,84].map(k=>body.readUInt32BE(record+k)),[2,9536,6824]);
    assert.ok(body.length>2000);
    assert.ok(body.includes(Buffer.from('@PJL EOJ')));
  }
  await page.getByLabel('关闭提示').first().click();
  await go('history');
  await page.getByText('已发送 2 / 2 页',{exact:false}).first().waitFor();
  await go('files');
  await page.getByText('sample.pdf',{exact:true}).first().waitFor();
  await go('process/merge');
  const photo = {name:'photo.jpg',mimeType:'image/jpeg',buffer:img};
  await page.locator('main input[type=file]').first().setInputFiles([photo,{...photo,name:'photo2.jpg'}]);
  await page.getByLabel('向右旋转').nth(1).click();
  await page.getByRole('button',{name:'保存为 PDF'}).click();
  await page.getByText(/已将.*保存到本地文件/).waitFor();
  await page.getByLabel('关闭提示').first().click();
  await go('');
  await page.setViewportSize({width:390,height:844});
  await page.waitForSelector('nav.bottom a');
  await page.screenshot({path:'test-results/mobile.png'});
  for(const path of ['','printer','history','files','process','settings','maintenance','printers','remote','more']){
    await go(path);
    assert.ok(await page.evaluate(()=>document.querySelector('main').scrollWidth<=innerWidth+1),path+' overflow');
  }
  board.usbGeneration++;board.hdCapable=false;board.state=7;board.diagnostics.installed='';board.diagnostics.runtimeStored=false;
  await go('printers');
  await page.waitForSelector('#autoHelp');
  assert.equal(await page.locator('#driverPick').count(),1);
  assert.equal(await page.locator('#driverPick option').count(),10);
  board.diagnostics.driver='hp1018';board.diagnostics.knownModel='LaserJet 1018';
  board.diagnostics.usb='03F0:4117';
  await page.locator('#autoHelp').filter({hasText:'1018'}).waitFor();
  assert.equal(await page.locator('#autoDriver').isEnabled(),true);
  Object.assign(board.diagnostics,{driver:'hpp1005',knownModel:'LaserJet P1005',usb:'03F0:3D17'});
  await page.locator('#autoHelp').filter({hasText:'已匹配 LaserJet P1005'}).waitFor();
  assert.ok(await page.locator('#autoDriver').isEnabled());
  board.state=5;board.diagnostics.runtimeStored=true;
  board.cups={generation:2,enabled:true,ready:false,message:'等待云端适配'};
  await page.locator('#idcard').filter({hasText:'等待云端适配'}).waitFor();
  assert.doesNotMatch(await page.innerText('#idcard'),/可打印/);
  delete board.cups;board.diagnostics.runtimeStored=false;
  board.state=2;board.diagnostics.driver='hp1022';board.diagnostics.knownModel='LaserJet 1022';
  board.diagnostics.usb='03F0:2C17';
  await page.locator('#idcard').filter({hasText:'无需驱动文件'}).waitFor();
  assert.equal(await page.locator('#runtime').isVisible(),true);
  assert.equal(await page.locator('#autoDriver').isHidden(),true);
  await go('printer');
  for(const mode of ['auto','fast']){
    await page.locator('main input[type=file][hidden]').first().setInputFiles(photo);
    await page.waitForSelector('.preview canvas');
    assert.equal(await quality.locator('option').count(),3);
    assert.equal(await quality.locator('option[value=hd]').count(),0);
    assert.ok(await page.evaluate(()=>document.querySelector('.modal').scrollWidth<=innerWidth+1));
    await quality.selectOption(mode);
    await page.locator('.modal footer .primary').click();
    await page.waitForSelector('.modal',{state:'detached',timeout:30000});
    const body=uploads.at(-1),record=body.indexOf('JZJZ')+4+52;
    assert.deepEqual([60,72,84].map(k=>body.readUInt32BE(record+k)),[1,4960,7016]);
  }
  await go('printers');
  board.state=5;board.diagnostics.driver='';board.diagnostics.knownModel='';
  board.diagnostics.usb='1234:FFFF';board.diagnostics.driverMatch=false;
  await page.locator('#idcard').filter({hasText:'暂不支持'}).waitFor();
  await go('printer');
  await page.click('details summary');
  assert.equal(await page.locator('#go').isDisabled(),true);
  assert.equal(uploads.length,4);
  board.cups={generation:1,ready:false,enabled:true,message:'正在检查云端适配'};
  await page.getByRole('button',{name:'本次开机暂停匹配'}).waitFor();
  assert.ok(await page.locator('#runtime').isHidden());
  board.cups.ready=true;board.cups.message='云端驱动就绪';
  await page.getByText('云端驱动就绪').waitFor();
  await page.locator('main input[type=file][hidden]').first().setInputFiles({
    name:'private-title.pdf',mimeType:'application/pdf',buffer:Buffer.from(await pdf.arrayBuffer())});
  await page.waitForSelector('.preview canvas');
  const confirm=page.locator('.modal footer .primary');
  assert.ok(await confirm.isDisabled());
  await page.getByPlaceholder(/留空打印全部/).fill('1');
  await page.getByRole('checkbox',{name:/同意将/}).check();
  assert.equal(converted.length,0);
  await confirm.click();
  await page.waitForSelector('.modal',{state:'detached',timeout:45000});
  assert.equal(converted.length,1);
  assert.equal(uploads.length,4);
  assert.equal(converted[0].subarray(0,5).toString(),'%PDF-');
  assert.ok(!converted[0].includes(Buffer.from('private-title')));
  assert.equal(converted[0].toString('latin1').match(/\/Type\s*\/Page\b/g).length,1);
  Object.assign(board.diagnostics,{usb:'04F9:0271',manufacturer:'Brother',model:'MFC-7470D'});
  board.cups={generation:4,enabled:true,ready:false,remotePrint:false,remoteRoute:'mono',message:'可开启扫码打印'};
  await go('more');
  await page.locator('main a[href="#/remote"]').click();
  await page.getByRole('heading',{name:'Brother MFC-7470D',exact:true}).waitFor();
  page.once('dialog',d=>d.accept());
  await page.getByRole('button',{name:'开启远程打印'}).click();
  await page.getByRole('button',{name:'获取二维码'}).click();
  const code=page.getByAltText('远程打印二维码');
  await code.waitFor();
  assert.equal(await code.evaluate(img=>img.naturalWidth),348);
  assert.ok(await page.locator('a[download="OnePrintHP.png"]').isVisible());
  assert.ok(await page.evaluate(()=>document.querySelector('main').scrollWidth<=innerWidth+1));
  await page.getByRole('button',{name:'关闭远程打印'}).click();
  await code.waitFor({state:'detached'});
  assert.equal(board.cups.remotePrint,false);
  assert.equal(uploads.length,4);assert.equal(converted.length,1);
  await go('settings');
  assert.equal(await page.evaluate(()=>localStorage.getItem('pbKey')),null);
  assert.deepEqual(errors,[]);
  console.log('HP workbench passed: direct access, routing, settings, HD PDF, standard and fast images, 4 USB receipts, files, rotation, merge, mobile, 1018/1020/1022, unsupported USB, consent and CUPS PDF');
} catch(e){
  console.error((await page.locator('body').innerText()).slice(-750),errors);
  await page.screenshot({path:'test-results/failure.png'});
  throw e;
} finally {await browser.close()}
