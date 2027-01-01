import {lanHost,getPackage,getStableRelease,program} from './flash-core.js';

const $=id=>document.getElementById(id);
const supported=!!navigator.serial&&isSecureContext;
let pane='flash',busy=false,monitor=null,opening=false;
const dialog=$('tool-dialog');
import {serialSetup} from './setup-serial.js';
const wifi=serialSetup(refresh);
const help=$('serial-help').textContent;
const hint=(id,text,error=false)=>{
  const el=$(id);
  el.textContent=text;el.toggleAttribute('data-error',error);
};
function refresh(){
  const state=$('serial-state');
  wifi.update(!!monitor||busy||opening);
  $('wifi-occupied').hidden=!monitor;
  $('wifi-status').hidden=!!monitor;
  state.textContent=wifi.active?'USB 配网中':monitor?'串口已连接':opening?'正在连接':busy?(bar.hidden?'准备刷机':'正在写入'):supported?'USB 未连接':'使用局域网';
  state.toggleAttribute('data-on',!!monitor||busy||wifi.active);
  $('flash-now').disabled=!supported||busy||!!monitor||opening||wifi.active||!$('flash-file').validity.valid;
  $('flash-file').disabled=$('flash-stable').disabled=busy;
  $('serial-connect').disabled=!supported||busy||opening||wifi.active;
  $('serial-connect').textContent=monitor?'断开串口':'连接串口';
  $('serial-help').hidden=supported&&!monitor;
  $('debug-help').hidden=supported||pane!=='debug';
  $('serial-help').textContent=help;
  $('tool-close').disabled=$('use-ota').disabled=busy||opening||wifi.opening;
  if(monitor&&pane==='flash')$('serial-help').textContent='串口调试正在使用设备。请先在「设备调试」中断开连接。';
  for(const button of document.querySelectorAll('[data-tool]'))button.disabled=busy||opening||wifi.active;
}
function links(){
  const ip=lanHost($('device-ip').value);
  const [title,path]={setup:['打开配网','/setup'],ota:['打开更新页','/update'],debug:['USB 诊断','/usb-diagnostics.html']}[pane]||['打开设备','/#/'];
  $('device-open').textContent=title;
  for(const [node,route] of [[$('device-open'),path],[$('desk-open'),'/#/']]){
    node.setAttribute('aria-disabled',String(!ip));
    if(ip)node.href='http://'+ip+route;
    else node.removeAttribute('href');
  }
  const invalid=!!$('device-ip').value&&!ip;
  hint('ip-help',invalid?'请输入局域网 IPv4 地址或以 .local 结尾的设备名称。':ip?'将打开 http://'+ip+path:'在同一 Wi-Fi 下操作。请填写设备显示的地址。',invalid);
}
function showTool(name){
  if(busy||opening||wifi.active)return;
  pane=name;
  for(const tab of document.querySelectorAll('[data-tool]'))tab.setAttribute('aria-pressed',String(tab.dataset.tool===pane));
  for(const p of document.querySelectorAll('[data-pane]'))p.hidden=p.dataset.pane!==pane;
  $('lan-tools').hidden=pane==='flash';
  links();refresh();
  if(!dialog.open)dialog.showModal();
  dialog.scrollTop=0;
}
for(const b of document.querySelectorAll('[data-launch],[data-tool]')){
  b.onclick=()=>showTool(b.dataset.launch||b.dataset.tool);
}
$('use-ota').onclick=()=>showTool('ota');
$('tool-close').onclick=()=>dialog.close();
dialog.oncancel=e=>{if(busy||opening||wifi.opening)e.preventDefault();};
dialog.onclose=()=>{
  void wifi.stop();
  if(monitor){monitor.stop=true;monitor.reader.cancel().catch(()=>{});}
};
$('device-ip').oninput=links;
$('device-ip').onkeydown=e=>{if(e.key==='Enter'&&lanHost(e.target.value))$('device-open').click();};
function save(data,name){
  const a=document.createElement('a');a.href=URL.createObjectURL(new Blob([data]));a.download=name;a.click();
  setTimeout(()=>URL.revokeObjectURL(a.href),5000);
}
function failure(err){
  if(err.name==='NotFoundError')return '已取消选择串口。';
  if(err.name==='NotAllowedError')return '请允许浏览器访问串口。';
  if(err.name==='TimeoutError'||err.message==='Failed to fetch')return '无法连接固件服务，请检查网络或使用本地签名包。';
  return /[\u4e00-\u9fff]/.test(err.message)?err.message:'操作失败，请确认 USB 数据线、串口占用情况和开发板型号后重试。';
}
$('ota-download').onclick=async()=>{
  $('ota-download').disabled=true;
  hint('download-result','正在获取并校验…');
  try{
    const {pkg,version}=await getPackage();
    save(pkg,'OnePrint-'+version+'.espota');
    hint('download-result',version+' 已校验，下载已开始。');
  }catch(error){hint('download-result',failure(error),true);}
  finally{$('ota-download').disabled=false;}
};
const file=$('flash-file'),bar=$('flash-progress'),output=$('flash-output');
let stableLabel=$('flash-source').textContent;
getStableRelease().then(r=>{
  stableLabel='官网稳定版 · '+r.version;
  if(!file.files[0])$('flash-source').textContent=stableLabel;
  $('ota-download').textContent='下载官方稳定版 ('+r.version+')';
  const hv=$('hero-version');
  if(hv)hv.textContent='v'+r.version;
}).catch(()=>{});
function log(message,kind=''){
  const line=String(message).trim();
  if(!line)return;
  const row=document.createElement('div'),time=document.createElement('span');
  time.textContent=new Date().toTimeString().slice(0,8)+'  ';
  row.className=kind;
  row.append(time,line.slice(0,512));
  output.append(row);
  while(output.childElementCount>240)output.firstElementChild.remove();
  output.scrollTop=output.scrollHeight;
  $('flash-save').disabled=false;
}
function report(message,kind=''){
  hint('flash-result',message,kind==='fail');
  $('flash-result').toggleAttribute('data-success',kind==='ok');
  log(message,kind);
}
$('flash-clear').onclick=()=>{output.replaceChildren();$('flash-save').disabled=true;};
$('flash-save').onclick=()=>save(Array.from(output.children,row=>row.textContent).join('\n'),'OnePrint-flash.txt');
log(supported?'Web Serial 已就绪，等待选择串口。':'当前浏览器不支持串口，请用电脑端 Chrome 或 Edge。');
log('目标板 ESP32-S3-N16R8 · 16 MB Flash · 8 MB PSRAM');
file.onchange=()=>{
  const selected=file.files[0];
  $('flash-stable').hidden=!selected;
  bar.hidden=true;
  $('flash-source').textContent=selected?selected.name:stableLabel;
  file.setCustomValidity(selected&&!/\.espota$/i.test(selected.name)?'请选择 .espota 签名包。应用 .bin 和全量 full.bin 不能直接刷入。':'');
  refresh();
  if(!file.validity.valid){report(file.validationMessage,'fail');return;}
  report(selected?'已选择本地签名包，安装前将校验签名。':'已选择官网稳定版。');
};
$('flash-stable').onclick=()=>{file.value='';file.onchange();};
$('flash-now').onclick=async()=>{
  if(!supported||monitor||busy||opening||wifi.active||!file.validity.valid)return;
  busy=true;refresh();bar.hidden=true;bar.value=0;
  report('请在浏览器中选择开发板的串口。');
  let programming=false,installed='';
  $('install-done').hidden=true;
  const guard=e=>{e.preventDefault();e.returnValue='';};
  try{
    const port=await navigator.serial.requestPort();
    report(file.files[0]?'正在校验本地签名包…':'正在下载并校验官网稳定版…');
    const verified=await getPackage(file.files[0]);
    log('OnePrint '+verified.version+' · '+verified.pkg.length+' 字节 · 签名及内容校验通过','ok');
    if(!confirm('确认在所选串口安装 OnePrint '+verified.version+'？\n仅支持 ESP32-S3-N16R8。将覆盖应用、引导区和分区表，并重置启动选择。旧分区数据可能丢失，请先备份。已安装 OnePrint 的设备建议用 OTA。')){
      report('已取消，未写入设备。');return;
    }
    addEventListener('beforeunload',guard);
    report('正在识别芯片和闪存，请勿断电…');
    await program(port,verified,n=>{
      if(!programming){programming=true;bar.hidden=false;refresh();}
      bar.value=n;
      hint('flash-result','正在写入并校验 '+n+'%，请保持连接。');
    },log);
    installed=verified.version;
    report('OnePrint '+verified.version+' 已写入，已请求重启。首次使用请继续 Wi-Fi 配网。','ok');
  }catch(err){
    report(failure(err)+(programming?' 写入可能未完成，请保持连接后重试。':''),err.name==='NotFoundError'?'':'fail');
  }finally{removeEventListener('beforeunload',guard);busy=false;refresh();}
  if(installed){
    $('install-done').textContent='OnePrint '+installed+' 已写入，已请求重启。请等待设备启动后选择配网方式。';
    $('install-done').hidden=false;
    showTool('setup');
  }
};
let text='',frame=0;
function renderLog(){
  frame=0;
  const log=$('serial-output');
  log.textContent=text;log.scrollTop=log.scrollHeight;
  $('serial-save').disabled=!text;
}
$('serial-clear').onclick=()=>{text='';renderLog();};
$('serial-save').onclick=()=>save(text,'OnePrint-serial.txt');
$('serial-connect').onclick=async()=>{
  if(!supported||busy||opening||wifi.active)return;
  if(monitor){monitor.stop=true;await monitor.reader.cancel().catch(()=>{});return;}
  opening=true;refresh();
  let port,reader,opened=false;
  try{
    port=await navigator.serial.requestPort();
    await port.open({baudRate:115200});opened=true;
    reader=port.readable.getReader();
    monitor={reader,stop:false};opening=false;refresh();
    text='';renderLog();
    hint('serial-result','串口已连接，正在等待日志。');
    const decoder=new TextDecoder();
    while(!monitor.stop){
      const {done,value}=await reader.read();if(done)break;
      text=(text+decoder.decode(value,{stream:true})).slice(-32768);
      if(!frame)frame=requestAnimationFrame(renderLog);
    }
    hint('serial-result','串口已断开。');
  }catch(err){hint('serial-result',failure(err),true);}
  finally{
    reader?.releaseLock();
    if(opened)await port.close().catch(()=>{});
    monitor=null;opening=false;refresh();
  }
};
window.addEventListener('pagehide',()=>{void wifi.stop();monitor?.reader.cancel().catch(()=>{});text='';renderLog();});
links();refresh();

function openWifiLink(){
  if(location.hash==='#wifi-setup')showTool('setup');
}
window.addEventListener('hashchange',openWifiLink);
openWifiLink();
