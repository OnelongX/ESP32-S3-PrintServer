import {lanHost,getPackage,program} from './flash-core.js';

const $=id=>document.getElementById(id);
const supported=!!navigator.serial&&isSecureContext;
let pane='flash',busy=false,monitor=null,opening=false;
const hint=(id,text,error=false)=>{
  const el=$(id);
  el.textContent=text;el.toggleAttribute('data-error',error);
};
function refresh(){
  const state=$('serial-state');
  state.textContent=monitor?'串口已连接':opening?'正在连接':busy?'正在刷机':supported?'USB 未连接':'使用局域网';
  state.toggleAttribute('data-on',!!monitor||busy);
  $('flash-now').disabled=!supported||busy||!!monitor||opening;
  $('flash-file').disabled=$('flash-stable').disabled=busy;
  $('serial-connect').disabled=!supported||busy||opening;
  $('serial-connect').textContent=monitor?'断开串口':'连接串口';
  $('serial-help').hidden=(supported&&!monitor)||!['flash','debug'].includes(pane)||pane==='debug'&&!!monitor;
  if(monitor&&pane==='flash')$('serial-help').textContent='串口调试正在使用设备。请先在「设备调试」中断开连接。';
  for(const button of document.querySelectorAll('[data-tool]'))button.disabled=busy;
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
for(const b of document.querySelectorAll('[data-tool]'))b.onclick=()=>{
  if(busy)return;
  pane=b.dataset.tool;
  for(const tab of document.querySelectorAll('[data-tool]'))tab.setAttribute('aria-pressed',String(tab===b));
  for(const p of document.querySelectorAll('[data-pane]'))p.hidden=p.dataset.pane!==pane;
  $('lan-tools').hidden=pane==='flash';
  links();refresh();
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
const file=$('flash-file'),bar=$('flash-progress');
file.onchange=()=>{
  const selected=file.files[0];
  $('flash-stable').hidden=!selected;
  bar.hidden=true;
  hint('flash-result',selected?'本地签名包 · '+selected.name:'已选择官网稳定版。');
};
$('flash-stable').onclick=()=>{file.value='';file.onchange();};
$('flash-now').onclick=async()=>{
  if(!supported||monitor||busy||opening)return;
  busy=true;refresh();bar.hidden=true;
  let programming=false;
  const guard=e=>{e.preventDefault();e.returnValue='';};
  try{
    const port=await navigator.serial.requestPort();
    hint('flash-result','正在读取并验证 OnePrint 签名包…');
    const verified=await getPackage(file.files[0]);
    if(!confirm('确认在所选串口安装 OnePrint '+verified.version+'？\n仅支持 ESP32-S3-N16R8。将覆盖应用、引导区和分区表，可能影响已有数据。已有设备建议用 OTA。')){
      hint('flash-result','已取消，未写入设备。');return;
    }
    addEventListener('beforeunload',guard);
    hint('flash-result','正在识别芯片和闪存，请勿断电…');
    await program(port,verified,n=>{
      programming=true;bar.hidden=false;bar.value=n;
      hint('flash-result','正在写入并校验 '+n+'%，请保持连接。');
    });
    hint('flash-result','OnePrint '+verified.version+' 已写入，已请求重启。首次使用请继续 Wi-Fi 配网。');
  }catch(err){
    hint('flash-result',failure(err)+(programming?' 写入可能未完成，请保持连接后重试。':''),true);
  }finally{removeEventListener('beforeunload',guard);busy=false;refresh();}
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
  if(!supported||busy||opening)return;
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
window.addEventListener('pagehide',()=>{monitor?.reader.cancel().catch(()=>{});text='';renderLog();});
links();refresh();
