// Exercise boot and async actions in the actual packed script against a simulated board.
const fs=require('fs'),vm=require('vm'),zlib=require('zlib'),assert=require('assert/strict');
const html=zlib.gunzipSync(fs.readFileSync('main/web.gz')).toString();
const js=html.split('<script>')[1].split('</script>')[0];
const ctx2d={drawImage(img){this.value=img.value},fillRect(){},fillText(){},strokeRect(){}};
const el=Object.fromEntries(Array.from(html.matchAll(/\bid="([^"]+)"/g),m=>[m[1],{
 dataset:{},style:{},value:'',hidden:false,options:[],getContext(){return ctx2d},
 replaceChildren(...a){this.options=a},add(o){this.options.push(o)},focus(){}
}]));
const model={key:'hp1020',brand:'HP',model:'1020',download:true,file:'hp_laserjet_1020.fw.gz',bytes:128999};
const diag={driver:model.key,version:el.upgrade?'2.3.1':'2.2.1',model:'LaserJet 1020',manufacturer:'HP',usb:'03F0:2B17',driverMatch:true,stage:'ready',runtimeStored:false,uptime:18};
const state={drivers:[model],ap:true,ip:'0.0.0.0',state:7,jobs:0,phase:'idle',diagnostics:diag};
const sent=[];
async function fetch(path,{headers,body}){
 assert.equal(headers?.['X-Print-Key'],undefined);
 sent.push(path);
 let res;
 if(path==='/state')res=JSON.stringify(state);
 else if(path==='/setup/scan')return {ok:true,status:202};
 else if(path==='/setup/scan-status')return {ok:true,json:async()=>({state:'ready',networks:[{ssid:'LabTest',supported:true,rssi:-55}]})};
 else if(path==='/setup/connect'){
  assert.equal(body.get('ssid'),'LabTest');assert.equal(body.get('password'),'mock-password');state.ssid='LabTest';state.ip='10.0.0.10';state.phase='online';res='saved';
 }else if(path==='/runtime'){
  assert.equal(body.length,128999);diag.runtimeStored=true;diag.installed=model.key;state.state=2;res='saved';
 }else if(path==='/update'){res='update accepted'}
 else throw Error('Unexpected '+path);
 return {ok:true,url:path,text:async()=>res};
}
const env=vm.createContext({document:{addEventListener(){},getElementById:id=>el[id],createElement:()=>({click(){},append(){}})},
 setInterval(){},setTimeout:()=>{},Option:class {constructor(k,v){this.text=k;this.value=v}},
 clearTimeout(){},AbortController,console,TextDecoder,TextEncoder,fetch,Blob,URL,URLSearchParams,DecompressionStream,confirm:()=>true});
vm.runInContext(js,env);
(async()=>{
 el.supportBox.showModal=function(){this.open=true};
 el.supportBox.close=function(){this.open=false};
 el.supportOpen.onclick();assert.equal(el.supportImage.src,undefined);
 await vm.runInContext('state()',env);await new Promise(setImmediate);
 assert.equal(el.loading.hidden,true);assert.equal(el.panel.hidden,false);
 assert.equal(el.supportImage.src,undefined);
 const sentBeforeCoffee=sent.length;
 el.supportOpen.onclick();
 assert.equal(el.supportImage.src,'https://oneprint.cloud/assets/wechat-pay-qrcode.png');
 el.supportImage.removeAttribute=k=>delete el.supportImage[k];
 el.supportImage.onerror();
 assert.ok(el.supportImage.hidden&&!el.supportRetry.hidden);
 el.supportRetry.onclick();
 assert.equal(el.supportImage.src,'https://oneprint.cloud/assets/wechat-pay-qrcode.png');
 el.supportImage.onload();
 assert.ok(!el.supportImage.hidden&&el.supportRetry.hidden);
 assert.equal(el.supportBox.open,true);
 el.supportClose.onclick();assert.equal(el.supportBox.open,false);
 assert.equal(sent.length,sentBeforeCoffee);
 console.log('Coffee dialog lazy-loads on demand without a print submission');
 assert.equal(el.picker.options[1].value,'LabTest');assert.equal(el.go.disabled,true);
 el.picker.value='LabTest';el.picker.onchange();el.pass.value='mock-password';await el.save.onclick();
 assert.equal(el.addr.href,'http://10.0.0.10/');
 el.plugin.files=[new Blob([process.argv[2]?fs.readFileSync(process.argv[2]):new Uint8Array(128999)])];
 await el.import1020.onclick();assert.equal(el.result.textContent,'saved');assert.equal(el.runtime.hidden,false);assert.equal(el.go.disabled,false);
 el.export.onclick();assert.deepEqual(JSON.parse(el.review.value),diag);assert.ok(!el.review.value.includes('LabTest'));
 if(el.upgrade){
  assert.equal(el.upgrade.disabled,false);
  el.release.files=[{size:2100,name:'test.ota'}];await el.upgrade.onclick();
  assert.equal(el.upgradeStatus.textContent,'update accepted');
 }
 state.ap=false;state.state=5;await vm.runInContext('state()',env);
 assert.equal(el.go.disabled,true);assert.equal(el.setup.hidden,false);
 assert.equal(el.upgrade.disabled,false);
 assert.equal(el.import1020.disabled,true);
 const beforeUploads=sent.filter(x=>x==='/update').length;
 el.release.files=[{size:2100,name:'test.bin'}];await el.upgrade.onclick();
 assert.equal(sent.filter(x=>x==='/update').length,beforeUploads);
 el.release.files=[{size:2100,name:'test.ota'}];await el.upgrade.onclick();
 assert.equal(sent.filter(x=>x==='/update').length,beforeUploads+1);
 for(const [mode,native,updating] of [[1,false,false],[3,false,false],[2,true,false],[2,false,true]]){
  state.state=mode;state.native_busy=native;diag.ota={busy:updating};
  await vm.runInContext('state()',env);assert.equal(el.upgrade.disabled,true);
  await el.upgrade.onclick();assert.equal(sent.filter(x=>x==='/update').length,beforeUploads+1);
 }
 state.native_busy=false;delete diag.ota;
 console.log('Signed upload controls on AP and LAN, busy interlocks and invalid extension OK');
 // Exercise packed handlers with deterministic page content, clock and network.
 state.state=2;state.ap=true;diag.version='2.4.0';diag.partition='ota_0';
 await vm.runInContext('state()',env);
 env.check=assert;
 await vm.runInContext(`(async()=>{
  const realApi=api,realPoll=pollState,realState=state;
  state=async()=>{};
  check.equal(parseRange('3,1-2,3',3).join(','),'1,2,3');
  check.equal(parseRange('9',3),null);
  printFiles=['A','B'];totalPages=2;rendered=true;
  let sent=[],polls=0;
  renderPage=async n=>({value:printFiles[n-1]});
  raster=()=>ctx.value;
  api=async(_,page)=>{sent.push(page);return '已提交 #'+(100+sent.length)};
  pollState=async()=>({state:6,jobs:900,webResults:++polls===1?[999]:[100+sent.length]});
  sleep=async ms=>{
   if(ms===0&&sent.length===1){
    check.ok($('file').disabled&&$('test').disabled&&$('pg').disabled&&$('range').disabled);
    $('test').onclick();await $('file').onchange();$('pg').onchange();
   }
  };
  await printPages([1,2],false);
  check.equal(sent.join(','),'A,B');check.equal(polls,3);check.equal($('file').disabled,false);
  sent=[];sleep=async()=>{$('stop').onclick()};
  await printPages([1,2],false);check.equal(sent.length,0);
  sleep=async()=>{};pollState=async()=>({state:6,jobs:123,webResults:[-101]});
  await printPages([1,2],false);
  check.equal(sent.length,1);check.match($('msg').textContent,/USB 传输失败/);
  let resolveOld;
  renderPage=n=>n===1?new Promise(resolve=>resolveOld=resolve):Promise.resolve({value:'new'});
  const old=preview(1,true);await preview(2,true);resolveOld({value:'stale'});await old;
  check.equal(ctx.value,'new');
  renderPage=async n=>({value:n});
  const now=Date.now;let clock=0;Date.now=()=>clock;
  sleep=async ms=>{clock+=ms?121000:0};
  pollState=async()=>({state:6,jobs:500,webResults:[999]});
  await printPages([1],true);check.match($('msg').textContent,/超时/);
  Date.now=now;
  for(const mode of ['rollback','ok','missed','noTarget','stuck']){
   openOtaModal();
   let d={version:'2.4.0',partition:'ota_0',ota:{stage:mode==='missed'?2:4,version:'2.4.1',busy:true}};
   pollState=async()=>({diagnostics:d});
   if(mode!=='noTarget')await pollOta();
   if(mode==='stuck'){
    otaDeadline=0;await pollOta();check.equal($('otaTitle').textContent,'升级结果未知');continue
   }
   d.ota={stage:0,busy:false};
   if(mode!=='rollback'){d.version='2.4.1';d.partition='ota_1'}
   await pollOta();
   if(mode==='rollback'){check.equal($('otaTitle').textContent,'升级未生效');continue}
   if(mode==='noTarget'){check.equal($('otaTitle').textContent,'升级结果未知');continue}
   check.ok(otaActive);d.bootConfirmed=true;await pollOta();
   check.equal($('otaTitle').textContent,'升级完成');
  }
  api=realApi;pollState=realPoll;state=realState;
  check.ok(initialized);
 })()`,env);
 console.log('Batch page isolation, foreign receipts, cancel, timeout, stale preview, verified OTA and rollback OK');
 console.log('Direct access, setup, network, runtime upload, export and permissions OK',sent);
})().catch(e=>{console.error(e);process.exitCode=1});
