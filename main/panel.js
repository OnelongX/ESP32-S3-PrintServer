let lastReport,lastState,driverList=[],driverMatch=null,pickerSignature='',pickerMatchKey='',dlTimer=null;
let otaExpected='',otaPrevious='',otaSlot='',otaDeadline=0;
let otaTimer=null,otaActive=false,otaRebooting=false,otaTick=0,otaLast=0;

function renderQR(text){
 const box=$('qrSvg');if(!box||typeof qrcode!=='function')return;
 try{
  const qr=qrcode(0,'M');qr.addData(text);qr.make();
  const n=qr.getModuleCount(),q=3,sz=n+q*2;let d='';
  for(let r=0;r<n;r++)for(let c=0;c<n;c++)if(qr.isDark(r,c))d+='M'+(c+q)+' '+(r+q)+'h1v1h-1z';
  box.innerHTML='<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 '+sz+' '+sz+'" shape-rendering="crispEdges"><rect width="100%" height="100%" fill="#ffffff"/><path d="'+d+'" fill="#102a37"/></svg>';
 }catch(e){box.textContent='二维码生成失败：'+e.message}
}

function needDownload(x){return !!x&&x.download!==false}

function chosenDriver(){
 const key=$('driverPick').value;
 return key?driverList.find(x=>x.key===key):driverMatch;
}

$('driverPick').onchange=()=>{
 $('result').textContent='';$('plugin').value='';
 if(lastState)manualUI(lastState,driverUI(lastState));
};

function driverUI(v){
 const d=v.diagnostics,picker=$('driverPick');
 driverList=Array.isArray(v.drivers)?v.drivers:[];
 driverMatch=d.usb&&d.driverMatch?driverList.find(x=>x.key===d.driver)||null:null;
 const signature=JSON.stringify([driverList,driverMatch?.key]);
 if(signature!==pickerSignature){
  const previous=picker.value;
  const label=driverMatch?'自动匹配 · '+driverMatch.model:'自动匹配 USB 打印机';
  const sorted=[...driverList].sort((a,b)=>Number(b.download)-Number(a.download)||a.model.localeCompare(b.model));
  picker.replaceChildren(new Option(label,''),...sorted.map(x=>new Option(x.model+(!x.download?' · 无需下载':x.localPrint===false?' · 云端 CUPS':''),x.key)));
  // A newly detected USB printer must become the automatic selection. Keep a
  // deliberate user choice while the same printer remains connected.
  const matchChanged=(driverMatch?.key||'')!==pickerMatchKey;
  picker.value=matchChanged?(driverMatch?.key||''):(driverList.some(x=>x.key===previous)?previous:'');
  pickerMatchKey=driverMatch?.key||'';
  pickerSignature=signature;
 }
 const chosen=chosenDriver(),hasDl=needDownload(chosen),matched=!!chosen&&chosen===driverMatch;
 const cached=hasDl&&(chosen.key===d.installed||chosen.key===d.ramInstalled||(matched&&d.runtimeStored));
 const cold=matched&&hasDl&&v.state===7&&!cached;
 const pending=['pending','fetching'].includes(d.autoDriver);
 const blocked=v.native_busy||[1,3].includes(v.state)||d.ota?.busy||v.cups?.busy;
 const waiting=v.state===7&&!matched;
 $('runtime').hidden=false;
 picker.disabled=busy||!driverList.length;
 $('autoDriver').hidden=!hasDl||pending;
 $('autoDriver').disabled=!hasDl||cached||pending||busy||!!blocked||waiting||v.phase!=='online';
 $('autoDriver').textContent=cached?'启动固件已就绪':cold?'下载启动固件':'预下载到打印桥';
 $('cancelDriver').hidden=!pending;
 const name=chosen?.model||'';
 const help=!chosen?'连接 HP 打印机后自动匹配，也可以选择型号提前下载启动固件。':
  !hasDl?name+' 无需下载启动固件。':
  cached?name+' 已就绪，连接该型号并冷启动时自动发送。':
  waiting?'请等当前打印机完成启动固件准备后再预下载。':
  blocked?'设备正在启动、打印或更新，请稍后再试。':
  v.phase!=='online'?'请先连接可上网的 Wi-Fi。':
  cold?'已匹配 '+name+'，联网后自动下载并校验启动固件。':
  '可预下载 '+name+' 的启动固件，仅在 USB 型号匹配且需要冷启动时发送。';
 $('autoHelp').textContent=help+(chosen?.ramOnly?' 启动固件仅缓存在内存中，打印桥重启后按需重新获取。':'')+
  (chosen?.localPrint===false?' 打印需要云端 CUPS 匹配成功。':'');
 $('where').textContent=cold?(v.ap?'也可导入与当前打印机对应的启动固件。':'如需离线导入，请连接 '+apname+' 热点。'):'';
 $('where').hidden=!cold;
 $('licHint').hidden=!hasDl;
 return {chosen,hasDl,cold};
}

function idCard(v){
 const d=v.diagnostics,el=$('idcard');
 const usb=(d.usb||'').toLowerCase();
 if(!usb){el.hidden=true;el.textContent='';el.className='';return}
 const make=(d.manufacturer||'').trim(),mdl=(d.model||'').trim();
 const name1284=make&&mdl?(mdl.toLowerCase().startsWith(make.toLowerCase())?mdl:make+' '+mdl):(make||mdl);
 const name=d.knownModel?d.knownBrand+' '+d.knownModel:(name1284||usb.toUpperCase());
 let text='已识别到打印机：'+name+'（'+usb.toUpperCase()+'）';
 if(d.printLanguage)text+='· 打印协议 '+d.printLanguage;
 if(d.knownModel)text+=' · 适配状态：'+d.support;
 else if(!v.cups?.generation)text+=' · 未收录该机型';
 const m=driverList.find(x=>x.key===d.driver)||null;
 if(v.cups?.generation)text+=v.cups.ready?' · 云端 CUPS 可用':' · '+v.cups.message;
 else if(m?.localPrint===false)text+=' · '+d.stage;
 else text+=d.driverMatch?(m&&!needDownload(m)?' · 无需驱动文件，可直接打印':d.runtimeStored?' · 启动固件已保存，可打印':d.fwver?' · 打印机已启动，断电后需要启动文件':' · 需下载启动固件后使用'):' · 本地暂不支持打印';
 el.textContent=text;
 el.className=v.cups?.ready||[2,6].includes(v.state)?'yes':'wait';
 el.hidden=false;
}

function manualUI(v,ui){
 const manual=!!(v.ap&&ui.cold);
 $('plugin').hidden=$('import1020').hidden=!manual;
 $('import1020').disabled=!manual||busy;
}

function showDevice(v){
 lastState=v;
 const d=v.diagnostics;lastReport=d;
 $('slot').textContent='V'+d.version+' · '+d.partition+' · Wi-Fi 断线 '+d.wifiLosses+' 次 · DHCP 重试 '+d.dhcpRetries+' 次';
 const otaNet=v.phase==='online'&&v.ip!=='0.0.0.0';
 const updateBusy=busy||v.native_busy||[1,3].includes(v.state)||!!d.ota?.busy;
 $('otaCheck').disabled=!otaNet||updateBusy;
 $('otaHelp').textContent=otaNet?'从 OnePrint 云端获取最新签名固件，校验通过后自动重启。升级中请勿断电。':'请先在设备设置中连接可上网的家庭 Wi-Fi（板子热点本身不能联网）；离线时可在下方手动上传 .espota 文件。';
 $('upgrade').disabled=updateBusy;
 $('stage').textContent=d.stage;
 $('device').textContent=d.knownModel?d.knownBrand+' '+d.knownModel:([d.manufacturer,d.model].filter(Boolean).join(' ')||'暂无型号');
 $('usb').textContent=d.usb||'尚未枚举';
 $('id1284').textContent=[d.manufacturer,d.model].filter(Boolean).join(' ')||'未读取';
 $('commands').textContent=d.commands||'未声明';
 $('proto').textContent=d.printLanguage||'未识别';
 $('support').textContent=d.support||'未收录';
 const ui=driverUI(v);
 idCard(v);

 const au=d.autoDriver||'';

 const ae=$('autoState');
 if(ae){
  if(au){
   const am=driverList.find(x=>x.key===d.autoKey);
   const an=am?am.brand+' '+am.model:(d.autoKey||'');
   const at={pending:'等待下载 '+an+' 的启动固件',fetching:'正在后台获取 '+an+' 的启动固件…',done:'',error:ui.chosen?.key===d.autoKey?'下载失败：'+(d.autoMsg||'请稍后重试'):''}[au]||'';
   ae.hidden=!at;ae.textContent=at;ae.className=au==='error'?'badText':au==='done'?'okText':'hint';
  }else{ae.hidden=true;ae.textContent='';}
 }
 const m=driverList.find(x=>x.key===d.driver)||null;
 const noDl=!!(d.driverMatch&&m&&!needDownload(m));
 const stored=noDl?'该型号无需驱动文件':[d.installed&&'已存启动固件 '+d.installed,d.ramInstalled&&'内存缓存 '+d.ramInstalled].filter(Boolean).join(' · ')||'未存启动固件';
 $('health').textContent='V'+d.version+' · '+d.reset+' · 已运行 '+d.uptime+' 秒\n内部可用最低 '+d.internalMinKB+' KB · 外部可用 '+d.psramKB+' KB\n'+
 (d.usb?(d.driverMatch?'驱动已匹配':v.cups?.ready?'云端已匹配':v.cups?.remoteRoute==='mono'?'已匹配扫码打印驱动':'没有本地驱动'):'等待连接')+' · '+stored;
 manualUI(v,ui);
}

$('cancelDriver').onclick=async()=>{
 if(busy)return;
 try{$('result').textContent=await api('driver_cancel',null,null,10000);await state()}
 catch(e){$('result').textContent='未能确认取消，请重新检查驱动状态。'}
};

$('export').onclick=()=>{
 if(!lastReport)return;
 const text=JSON.stringify(lastReport,null,2);
 $('review').hidden=false;$('review').value=text;
 const a=document.createElement('a');
 a.href=URL.createObjectURL(new Blob([text],{type:'application/json'}));
 a.download='oneprinthp-diagnostics.json';a.click();setTimeout(()=>URL.revokeObjectURL(a.href),5000)
};

function openDownloadModal(chosen){
 if(dlTimer){clearTimeout(dlTimer);dlTimer=null}
 $('dlMask').hidden=false;
 $('dlBox').className='dlBox';
 $('dlSpin').hidden=false;
 $('dlIcon').hidden=true;
 $('dlIcon').className='dlIcon';
 $('dlIcon').textContent='';
 $('dlClose').hidden=true;
 $('dlNote').hidden=false;
 $('dlTitle').textContent='正在下载启动固件';
 $('dlText').textContent='正在获取 '+chosen.brand+' '+chosen.model+' 的启动固件，并校验文件完整性…';
}
function finishDownloadModal(ok,msg){
 $('dlSpin').hidden=true;
 $('dlIcon').hidden=false;
 $('dlIcon').className='dlIcon '+(ok?'ok':'bad');
 $('dlIcon').textContent=ok?'✓':'✕';
 $('dlBox').className='dlBox '+(ok?'ok':'bad');
 $('dlTitle').textContent=ok?'启动固件已就绪':'下载未完成';
 $('dlText').textContent=msg;
 if(ok){
  $('dlNote').hidden=true;
  $('dlClose').hidden=true;
  if(dlTimer)clearTimeout(dlTimer);
  dlTimer=setTimeout(closeDownloadModal,1500);
 }else{
  $('dlClose').hidden=false;
  $('dlClose').focus();
 }
}
function closeDownloadModal(){
 if(dlTimer){clearTimeout(dlTimer);dlTimer=null}
 $('dlMask').hidden=true;
}
$('dlClose').onclick=closeDownloadModal;
$('dlMask').onclick=e=>{if(e.target===$('dlMask')&&!$('dlClose').hidden)closeDownloadModal()};
document.addEventListener('keydown',e=>{if(e.key==='Escape'){if(!$('dlMask').hidden&&!$('dlClose').hidden)closeDownloadModal();if(!$('otaMask').hidden&&!$('otaClose').hidden)closeOtaModal()}});

$('import1020').onclick=async()=>{
 if(busy)return;
 const chosen=chosenDriver();
 if(!chosen||chosen!==driverMatch||!needDownload(chosen)||!lastState.ap||lastState.state!==7){$('result').textContent='请先连接需要启动文件的打印机';return}
 busy=true;controls();$('import1020').disabled=true;
 try{
  const b=await extractDriver($('plugin').files[0],chosen);
  $('result').textContent=await api('runtime',b,{'X-Print-Model':chosen.key});
 }catch(e){$('result').textContent=e.message}
 finally{busy=false;await state()}
};

$('autoDriver').onclick=async()=>{
 if(busy)return;
 const chosen=chosenDriver();
 if(!needDownload(chosen)||$('autoDriver').disabled)return;
 const preload=chosen!==driverMatch||lastState.state!==7;
 const slot=chosen.ramOnly?lastReport.ramInstalled:lastReport.installed;
 const old=driverList.find(x=>x.key===slot);
 if(preload&&old&&old.key!==chosen.key&&!confirm('预下载 '+chosen.model+' 将替换'+(chosen.ramOnly?'内存中':'打印桥上')+'的 '+old.model+' 启动固件。继续吗？'))return;
 const headers=preload?{'X-Print-Cache':slot||'empty'}:null;
 openDownloadModal(chosen);
 busy=true;controls();$('autoDriver').disabled=true;
 let ok=false,msg='';
 try{
  const raw=await api('driver',chosen.key,headers,15000);
  let res;try{res=JSON.parse(raw)}catch(e){res={ok:true,msg:raw}}
  ok=!!res.ok;msg=res.msg||raw;
  if(ok&&res.generation){
   ok=false;msg='后台还在处理，请稍后查看驱动状态。';
   const end=Date.now()+150000;
   while(Date.now()<end){
    await sleep(900);
    const d=(await pollState(5000)).diagnostics;
    if(d.autoGeneration!==res.generation||d.autoKey!==chosen.key){msg='此下载任务已取消或被替换。';break}
    if(d.autoDriver==='done'||d.autoDriver==='error'){
     ok=d.autoDriver==='done'&&[d.installed,d.ramInstalled].includes(chosen.key);
     msg=d.autoMsg||(ok?'启动固件已保存。':'未能保存驱动。');break
    }
   }
  }
 }catch(e){msg=e.message||'请求失败'}
 finishDownloadModal(ok,msg);
 busy=false;
 $('result').textContent=msg;
 try{await state()}catch(e){}
 setTimeout(()=>{if(!busy)state()},800);
};

$('upgrade').onclick=async()=>{
 const file=$('release').files[0],out=$('upgradeStatus');
 if(busy||polling||$('upgrade').disabled){out.textContent='正在读取状态、打印或升级，请稍后重试';return}
 if(!file||!(/(?:\.espota|\.ota)$/i.test(String(file.name||'')))||file.size<1164||file.size>0x3f008c){out.textContent='请选择 OnePrint 签名 .espota 文件';return}
 if(!confirm('将校验并安装 '+file.name+'，成功后自动重启。继续吗？'))return;
 busy=true;controls();$('upgrade').disabled=true;out.textContent='正在写入备用分区，请保持供电…';
 try{out.textContent=await api('update',file,null,190000)}
 catch(e){out.textContent='连接已中断，请重新连接并检查版本，无法确认升级结果'}
 finally{busy=false;setTimeout(state,4000)}
};

if($('otaSrc')){
 try{$('otaSrc').value=localStorage.getItem('pbOtaSrc')||''}catch(e){}
 $('otaSrc').onchange=()=>{try{localStorage.setItem('pbOtaSrc',$('otaSrc').value.trim())}catch(e){}};
}
function openOtaModal(){
 if(otaTimer){clearTimeout(otaTimer);otaTimer=null}
 otaActive=true;otaRebooting=false;otaTick=0;otaLast=0;
 otaExpected='';otaPrevious=lastState?.diagnostics?.version||'';
 otaSlot=lastState?.diagnostics?.partition||'';otaDeadline=Date.now()+300000;
 $('otaMask').hidden=false;
 $('otaBox').className='dlBox';
 $('otaSpin').hidden=false;
 $('otaIcon').hidden=true;$('otaIcon').className='dlIcon';$('otaIcon').textContent='';
 $('otaBarWrap').hidden=true;$('otaBar').style.width='0%';
 $('otaNote').hidden=false;$('otaClose').hidden=true;
 $('otaTitle').textContent='正在检查更新';
 $('otaText').textContent='正在查询最新发布信息…';
}
function closeOtaModal(){
 if(otaTimer){clearTimeout(otaTimer);otaTimer=null}
 otaActive=false;
 $('otaMask').hidden=true;
 if(!busy)state();
}
function finishOtaModal(ok,title,text,autoClose){
 if(otaTimer){clearTimeout(otaTimer);otaTimer=null}
 otaActive=false;otaRebooting=false;
 $('otaSpin').hidden=true;
 $('otaIcon').hidden=false;
 $('otaIcon').className='dlIcon '+(ok?'ok':'bad');
 $('otaIcon').textContent=ok?'✓':'✕';
 $('otaBox').className='dlBox '+(ok?'ok':'bad');
 $('otaTitle').textContent=title;
 $('otaText').textContent=text;
 $('otaBarWrap').hidden=true;
 $('otaNote').hidden=!!ok;
 $('upgradeStatus').textContent=text;
 busy=false;controls();
 if(ok){
  $('otaClose').hidden=true;
  if(autoClose)otaTimer=setTimeout(closeOtaModal,autoClose);
 }else{
  $('otaClose').hidden=false;$('otaClose').focus();
 }
 setTimeout(()=>{if(!otaActive&&!busy)state()},300);
}
function otaProgressText(o){
 const total=Number(o.total||0),done=Number(o.done||0);
 if(total>0){
  const pct=Math.max(0,Math.min(100,Math.floor(done*100/total)));
  $('otaBarWrap').hidden=false;
  $('otaBar').style.width=pct+'%';
  const mb=n=>(n/1048576).toFixed(2);
  return '正在下载 V'+(o.version||o.tag||'新版本')+' 并写入备用分区：'+mb(done)+' / '+mb(total)+' MB（'+pct+'%）';
 }
 return o.msg||'正在下载并写入固件…';
}
function updateOtaModal(o){
 if(!otaActive||!o)return;
 const stage=o.stage;
 if(stage===1){
  $('otaTitle').textContent='正在检查更新';
  $('otaText').textContent=o.msg||'正在查询最新发布信息…';
 }else if(stage===2){
  $('otaTitle').textContent='正在下载并安装固件';
  $('otaText').textContent=otaProgressText(o);
 }else if(stage===3){
  $('otaTitle').textContent='正在校验固件';
  $('otaBarWrap').hidden=false;$('otaBar').style.width='100%';
  $('otaText').textContent=o.msg||'正在校验签名并完成写入…';
 }else if(stage===4){
  $('otaTitle').textContent='正在重启设备';
  $('otaBarWrap').hidden=false;$('otaBar').style.width='100%';
  $('otaText').textContent=o.msg||'校验通过，正在重启…';
 }else if(stage===5){
  finishOtaModal(false,'升级未完成',o.msg||'升级未完成，请稍后重试');
 }else if(stage===6){
  finishOtaModal(true,'已是最新版本',o.msg||'当前已是最新版本',2400);
 }
}
async function pollState(ms){
 const ctl=new AbortController(),t=setTimeout(()=>ctl.abort(),ms);
 try{
  const r=await fetch('/state',{method:'POST',signal:ctl.signal});

  if(!r.ok)throw Error('HTTP '+r.status);
  return JSON.parse(await r.text());
 }finally{clearTimeout(t)}
}
async function pollOta(){
 if(!otaActive)return;
 if(Date.now()>=otaDeadline){
  finishOtaModal(false,'升级结果未知','等待设备确认超时，请重新连接并核对版本。');return;
 }
 let v;
 try{v=await pollState(4000)}catch(e){
  if(!otaActive)return;
  if(++otaTick>45){finishOtaModal(false,'升级结果未知','暂时无法连接设备，请重新连接并核对版本。');return}
  $('otaText').textContent='等待设备重新上线并确认运行版本…';
  otaTimer=setTimeout(pollOta,1500);return;
 }
 if(!otaActive)return;
 const d=v.diagnostics||{},o=d.ota;
 if(!o){finishOtaModal(false,'升级结果未知','设备未返回升级状态，请核对实际版本。');return}
 otaTick=0;
 if(o.version)otaExpected=o.version;
 if(o.stage===4)otaRebooting=true;
 if(!o.busy&&o.stage===0){
  if(!otaExpected){
   finishOtaModal(false,'升级结果未知','未获取目标版本。当前运行 V'+(d.version||'未知')+'，请核对版本。');return
  }
  if(d.version!==otaExpected||d.version===otaPrevious||(otaSlot&&d.partition===otaSlot)){
   finishOtaModal(false,'升级未生效','目标 V'+otaExpected+'，当前 V'+(d.version||'未知')+'。可能已回滚，请检查设备。');return
  }
  if(d.bootConfirmed===true){
   finishOtaModal(true,'升级完成','设备已通过启动自检，当前固件版本 V'+d.version+'。',1800);return
  }
  $('otaText').textContent='正在等待 V'+otaExpected+' 完成启动自检…';
 }else{
  otaLast=o.stage;
  updateOtaModal(o);
  if(o.stage===5||o.stage===6)return;
 }
 otaTimer=setTimeout(pollOta,otaRebooting?1200:800);
}
if($('otaCheck'))$('otaCheck').onclick=async()=>{
 const out=$('upgradeStatus');
 if(busy||polling){out.textContent='正在读取状态，请稍后重试';return}
 if(!lastState||lastState.phase!=='online'||lastState.ip==='0.0.0.0'){out.textContent='请先连接可上网的家庭 Wi-Fi（板子热点本身不能联网）；离线时可在下方手动上传 .ota。';return}
 if(!confirm('检查更新后，如有新版会自动安装并重启打印桥。现在继续吗？'))return;
 const src=$('otaSrc').value.trim();
 try{localStorage.setItem('pbOtaSrc',src)}catch(e){}
 openOtaModal();
 busy=true;controls();$('otaCheck').disabled=true;
 try{
  const raw=await api('ota_online',src,null,15000);
  let res;try{res=JSON.parse(raw)}catch(e){res={ok:false,msg:raw}}
  if(!res.ok){finishOtaModal(false,'无法开始升级',res.msg||'请求失败');return}
  otaTimer=setTimeout(pollOta,700);
 }catch(e){finishOtaModal(false,'请求失败',e.message||'请检查连接后重试')}
};
if($('otaClose')){
 $('otaClose').onclick=closeOtaModal;
 $('otaMask').onclick=e=>{if(e.target===$('otaMask')&&!$('otaClose').hidden)closeOtaModal()};
}
