// UART0 framing shared by OnePrint and OnePrintHP. Never log raw RX or TX.
import {lanHost} from './flash-core.js';
const $=id=>document.getElementById('wifi-'+id);
const wait=ms=>new Promise(resolve=>setTimeout(resolve,ms));
const encoder=new TextEncoder();
const disconnected='串口已断开，请重新连接并读取设备状态。';
const noReply='未收到配网响应。请确认已选择 UART 口，且固件支持串口配网。也可使用上方热点配网。';
const result='GET /setup/result';
class SetupError extends Error {}
function fail(message){throw new SetupError(message);}

function channel(port){
  const reader=port.readable.getReader();
  const writer=port.writable.getWriter();
  let pending,closed=false,closing;
  const reading=(async()=>{
    let line='',discard=false;
    const decoder=new TextDecoder();
    try{
      for(;;){
        const {value,done}=await reader.read();
        if(done)break;
        for(const c of decoder.decode(value,{stream:true})){
          if(c!=='\n'){
            if(line.length>=8192)discard=true;
            if(!discard)line+=c;
            continue;
          }
          const match=!discard&&pending&&/^ONEPRINT (\d{3}) (\{.*\})\r?$/.exec(line);
          line='';discard=false;
          if(!match)continue;
          try{
            const info=JSON.parse(match[2]);
            if(typeof info.state==='string')pending.resolve({...info,code:Number(match[1])});
          }catch{/* ignore partial boot lines */}
        }
      }
    }catch{/* the connection may disappear during a reset */}
    finally{closed=true;pending?.reject(new SetupError(disconnected));reader.releaseLock();}
  })();
  function close(){
    if(!closing)closing=(async()=>{
      closed=true;
      pending?.reject(new SetupError(disconnected));
      await reader.cancel().catch(()=>{});
      await reading;
      await writer.abort().catch(()=>{});
      writer.releaseLock();
      await port.close().catch(()=>{});
    })();
    return closing;
  }
  async function request(command,timeout=8500){
    if(closed||pending)fail(disconnected);
    const bytes=encoder.encode(command+'\n');
    if(bytes.length>512)fail('网络名称或密码过长。');
    let timer;
    try{
      return await new Promise((resolve,reject)=>{
        pending={resolve,reject};
        timer=setTimeout(()=>reject(new SetupError(noReply)),timeout);
        writer.write(bytes).catch(()=>reject(new SetupError(disconnected)));
      });
    }finally{pending=null;clearTimeout(timer);}
  }
  return {request,close,reading};
}

export function serialSetup(notify){
  let session,working=false,opening=false,closing,engaged=false;
  const supported=!!navigator.serial&&isSecureContext;
  const status=(msg,error=false)=>{
    $('status').textContent=msg;
    $('status').toggleAttribute('data-error',error);
  };
  const refresh=()=>{
    $('port').disabled=!supported||opening||!!closing;
    $('port').textContent=session?'断开串口':opening?'正在连接…':'连接串口';
    $('fields').disabled=working||!session;
    notify();
  };
  function hideAddress(){
    $('online').hidden=true;
    $('online').querySelector('a').removeAttribute('href');
  }
  function show(info){
    hideAddress();
    const ip=typeof info.ip==='string'?lanHost(info.ip):'';
    const restored=info.state==='recovered';
    if((info.state==='online'||restored)&&ip&&!ip.endsWith('.local')&&ip!=='192.168.4.1'){
      $('online').hidden=false;
      $('online').querySelector('span').textContent=(restored?'原网络 IP · ':'设备 IP · ')+ip;
      $('online').querySelector('a').href='http://'+ip+'/';
      status(restored?'连接失败，已恢复原网络。':'已连接。请在同一局域网打开工作台。',restored);
    }else if(info.state==='idle')status('串口已连接。可扫描附近网络，也可手动填写。');
    else if(info.state==='pending')status('正在连接，请保持 USB 连接…');
    else if(info.state==='online')status('已连接，暂未获得可用的局域网地址。',true);
    else if(restored)status('连接失败，正在恢复原网络。',true);
    else status(({201:'找不到指定网络，请检查名称和 2.4 GHz 频段。',202:'Wi-Fi 认证失败，请检查密码。',204:'Wi-Fi 握手超时，请核对密码和信号。'})[info.reason]||'连接失败，请检查 Wi-Fi 名称、密码和信号。',true);
  }
  function reset(){
    $('form').reset();$('form').hidden=true;
    $('list').options.length=1;
    $('password').value='';hideAddress();
  }
  async function stop(message){
    if(!session)return;
    const old=session;
    session=null;working=false;reset();
    closing=old.close();refresh();
    if(message)status(message,message!== '已断开串口。');
    await closing;closing=null;refresh();
  }
  async function run(fn){
    const current=session;
    if(!current||working)return;
    working=true;refresh();
    const check=()=>{if(current!==session)fail(disconnected);};
    const ask=async command=>{
      check();
      const info=await current.request(command);
      check();
      return info;
    };
    try{await fn(ask);}
    catch(e){
      if(current!==session)return;
      const message=e instanceof SetupError?e.message:'串口通信失败，请检查 USB 连接。';
      if(message===noReply||message===disconnected||$('form').hidden)await stop(message);
      else status(message,true);
    }finally{
      if(current===session){working=false;refresh();}
    }
  }
  $('port').onclick=async()=>{
    if(session){await stop('已断开串口。');return;}
    if(!supported||engaged||opening||closing)return;
    opening=true;refresh();
    let port;
    try{
      const selected=await navigator.serial.requestPort();
      await selected.open({baudRate:115200,bufferSize:16384});
      port=selected;
      const current=channel(port);
      session=current;
      current.reading.then(()=>{if(current===session)void stop(disconnected);});
    }catch(e){
      await port?.close().catch(()=>{});
      status(e.name==='NotFoundError'?'已取消选择串口。':'串口无法打开，请检查 USB 和串口占用。',true);
    }finally{opening=false;refresh();}
    await run(async ask=>{
      status('正在读取配网状态…');
      await wait(700);
      let info=await ask(result);
      if(![200,202].includes(info.code)||typeof info.setup!=='boolean')fail(noReply);
      for(let i=0;info.code===202&&i<60;i++){
        show(info);await wait(1000);info=await ask(result);
      }
      if(info.code===202)fail('设备仍在连接，请稍后重新连接串口查询结果。');
      if(info.code!==200||typeof info.setup!=='boolean'||!['online','error','recovered','idle'].includes(info.state))fail(noReply);
      $('form').hidden=false;
      show(info);
    });
  };
  $('scan').onclick=()=>run(async ask=>{
    status('设备正在扫描附近的 2.4 GHz 网络…');
    const scan=await ask('POST /setup/scan');
    if(![202,429].includes(scan.code))fail('设备暂时不能扫描，请稍后重试或手动填写。');
    for(let i=0;i<25;i++){
      await wait(600);
      const info=await ask('GET /setup/scan-status');
      if(info.code===200&&info.state==='ready'&&Array.isArray(info.networks)){
        const list=$('list');list.options.length=1;
        for(const n of info.networks.slice(0,64)){
          if(!n||typeof n.ssid!=='string'||!n.ssid||encoder.encode(n.ssid).length>32)continue;
          const o=new Option(n.ssid+' · '+(n.supported===false?'不支持':n.secure?'加密':'开放')+
            (Number.isFinite(n.rssi)?' · '+n.rssi+' dBm':''),n.ssid);
          o.disabled=n.supported===false;o.dataset.secure=String(n.secure);
          list.add(o);
        }
        status(list.length>1?'发现 '+(list.length-1)+' 个网络，请从列表中选择。':'没有找到网络，可手动输入。');
        list.focus();return;
      }
      if(info.state==='error')break;
    }
    fail('扫描未完成，请重试或手动填写。');
  });
  $('list').onchange=()=>{$('ssid').value=$('list').value;$('password').value='';};
  $('ssid').oninput=()=>{$('list').value='';$('password').value='';};
  $('form').onsubmit=e=>{
    e.preventDefault();
    void run(async ask=>{
      const ssid=$('ssid').value,password=$('password').value;
      if(!ssid||encoder.encode(ssid).length>32)fail('网络名称应为 1 至 32 个 UTF-8 字节。');
      if(!password&&$('list').selectedOptions[0]?.dataset.secure==='true')fail('该网络需要 Wi-Fi 密码。');
      if(password&&!/^(?:[ -~]{8,63}|[\da-fA-F]{64})$/.test(password))fail('密码需为 8 至 63 位可打印 ASCII 字符或 64 位十六进制。');
      $('password').value='';hideAddress();status('正在通过串口提交…');
      const command='POST /setup/connect '+new URLSearchParams({ssid,password});
      let reply=await ask(command);
      // Standard firmware needs a setup boot first. Only an explicit 202
      // plus a new idle setup state permits a second submission.
      if(reply.code===202){
        status('设备正在重启进入配网模式，请保持连接…');
        await wait(4000);
        for(let i=0;i<18;i++){
          const state=await ask(result);
          if(state.code===200&&state.setup===true&&state.state==='idle'){
            reply=await ask(command);break;
          }
          await wait(1000);
        }
      }
      if(reply.code!==303)fail(reply.code===409?'设备正在忙，请稍后再试。':'设备未接受配网，请检查设备状态和网络信息。');
      status('设备正在连接 Wi-Fi，请保持 USB 连接…');
      for(let i=0;i<75;i++){
        await wait(1000);
        const info=await ask(result);
        if(info.code===202||info.state==='idle')continue;
        if(info.code!==200)fail('读取连接结果失败，请重新连接串口查看。');
        show(info);return;
      }
      fail('连接超时，请重新连接串口查询结果。');
    });
  };
  if(!supported)status('请用电脑端 Chrome 或 Edge 连接 USB，手机请使用上方热点配网。');
  return {
    get active(){return !!(opening||session||closing);},
    get opening(){return opening;},
    update(blocked){engaged=blocked;$('port').disabled=blocked||!supported||opening||!!closing;},
    stop:()=>stop('已断开串口。')
  };
}
