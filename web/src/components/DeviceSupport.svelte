<script lang="ts">
  import {onDestroy,onMount} from 'svelte';
  import {device} from '../lib/device.svelte';
  import {requestSettings} from '../lib/settings';
  let {csrf, printing=false,autoShow=false}:{csrf:string;printing?:boolean;autoShow?:boolean}=$props();
  type Ticket={id:number;model:string;message:string;reply:string;created:number};
  type Result={pending?:boolean;request?:string;error?:string;rows?:string[];permanent?:boolean;model?:string;items?:Ticket[];more?:boolean;id?:number;ok?:boolean};
  let busy=$state(false),note=$state(''),error=$state(''),model=$state(''),message=$state('');
  let edited=false;
  $effect(()=>{if(!edited&&device.printer?.connected)model=(device.printer.model||device.printer.name||"").slice(0,64);});
  let tickets=$state<Ticket[]>([]),more=$state(false),loaded=$state(false);
  let qr=$state<string[]>([]),printer=$state(''),canvas=$state<HTMLCanvasElement>();
  let active=true,ref='',last='';
  onDestroy(()=>{active=false;});
  onMount(()=>{if(printing&&autoShow)void run(code);});
  $effect(()=>{
    if(qr.length&&canvas){
      const ctx=canvas.getContext('2d')!,size=qr.length;
      canvas.width=canvas.height=(size+8)*6;
      ctx.fillStyle='#fff';ctx.fillRect(0,0,canvas.width,canvas.height);
      ctx.fillStyle='#102c31';
      qr.forEach((row,y)=>[...row].forEach((v,x)=>{if(v==='1')ctx.fillRect(24+x*6,24+y*6,6,6);}));
    }
  });
  const errors:Record<string,string>={
    offline:'请确认云端在线，扫码前请先开启远程打印。',busy:'设备正在工作，请稍后重试。',expired:'请求已过期，请重试。',
    unreachable:'云服务暂未响应。提交反馈后可先查看记录，避免重复提交。',limit:'操作过于频繁，请稍后再试。',
    unavailable:'服务暂未开放或当前设备没有使用权限。',invalid:'请检查机型和问题描述。',
    not_ready:'请等待云端同步，确认打印机已连接、驱动已匹配且支持远程打印。'
  };
  async function request(command:string){
    const token=localStorage.getItem('lanToken');
    const post=(v:string)=>requestSettings<Result>('/api/settings/cloud',{method:'POST',
      headers:{'Content-Type':'application/x-espprint-settings',...(token?{'X-Print-Token':token}:{})},
      body:csrf+'\nsupport:'+v});
    let r=await post(command);
    const id=r.request;
    if(id&&/^[a-f0-9]{32}$/.test(id)){
      const quick=command==='invite'?[120,240,480]:[];
      for(let i=0;i<25+quick.length&&active;i++){
        await new Promise(resolve=>setTimeout(resolve,quick[i]??800));
        if(!active)throw Error();
        r=await post('read:'+id);
        if(!r.pending)break;
      }
    }
    if(r.pending||r.request||r.error)throw Error(errors[r.error||'']||errors.unreachable);
    return r;
  }
  async function run(fn:()=>Promise<void>){
    if(busy)return;
    busy=true;error=note='';
    try{await fn();}catch(e){error=e instanceof Error&&e.message?e.message:errors.unreachable;}
    finally{busy=false;}
  }
  async function code(){
    qr=[];
    const r=await request('invite'),rows=r.rows;
    if(!r.permanent&&!r.error)throw Error('请等待云端更新后再查看固定二维码。');
    if(!rows||rows.length<21||rows.length>80||rows.some(x=>x.length!==rows.length||/[^01]/.test(x)))throw Error(errors.unreachable);
    printer=r.model||'';qr=rows;
  }
  function saveCode(){
    if(!canvas)return;
    const link=document.createElement('a');
    link.href=canvas.toDataURL('image/png');link.download='OnePrint-扫码打印.png';link.click();
  }
  async function history(before=0){
    const r=await request('feedback:'+JSON.stringify({op:'list',before}));
    if(!Array.isArray(r.items))throw Error(errors.unreachable);
    tickets=r.items;more=!!r.more;loaded=true;
  }
  async function submit(){
    const m=model.trim(),text=message.trim();
    if(!m||!text||m.length>64||text.length>400)throw Error(errors.invalid);
    const draft=JSON.stringify([m,text]);
    if(last!==draft){
      ref=Array.from(crypto.getRandomValues(new Uint8Array(16)),n=>n.toString(16).padStart(2,'0')).join('');
      last=draft;
    }
    const r=await request('feedback:'+JSON.stringify({op:'submit',model:m,message:text,ref}));
    if(!r.id)throw Error(errors.unreachable);
    note='已提交反馈 #'+r.id+'。稍后点击「查看回复」查看进展。';
    last=message='';loaded=false;tickets=[];
  }
</script>
<section class="card card-pad">
  {#if printing}
    <h2>手机扫码打印</h2>
    <p class="muted small">二维码长期有效，可保存后重复使用。持码人可以向本设备打印，请只分享给可信人员。仅云管理员可刷新换码。</p>
    {#if qr.length}
      <div class="qr"><canvas bind:this={canvas} aria-label="固定打印二维码"></canvas>
        <strong>{printer}</strong><small>每次扫码可提交一份任务</small></div>
    {/if}
    <div class="row wrap">
      {#if qr.length}<button class="btn primary" onclick={saveCode}>保存二维码</button>{/if}
      <button class="btn" disabled={busy} onclick={()=>run(code)}>{qr.length?'重新读取':'查看打印二维码'}</button>
    </div>
    {#if autoShow&&error}<a href="#/settings/support">打开远程打印设置</a>{/if}
  {:else}
    <h2>问题反馈</h2>
    <p class="muted small">机型和描述会发送到 OnePrint 云端，回复在本设备可见。请勿填写密码、个人信息或文档内容。</p>
    <form onsubmit={e=>{e.preventDefault();void run(submit);}}>
      <fieldset disabled={busy}>
        <label class="field">打印机型号<input class="input" maxlength="64" required placeholder="例如 Brother MFC-7470D" oninput={()=>{edited=true;}} bind:value={model}/></label>
        <label class="field">问题描述<textarea class="input" required maxlength="400" rows="4" placeholder="进行什么操作时出现了什么问题？有错误提示吗？" bind:value={message}></textarea></label>
        <div class="row wrap"><button class="btn primary" disabled={!message.trim()}>提交反馈</button>
          <button type="button" class="btn" onclick={()=>run(()=>history())}>查看回复</button><small>{message.length}/400</small></div>
      </fieldset>
    </form>
  {/if}
  {#if busy}<p role="status">{printing?'正在读取打印二维码…':'正在连接云服务…'}</p>{/if}
  {#if error}<p role="alert">{error}</p>{/if}
  {#if note}<p role="status">{note}</p>{/if}
  {#if loaded&&!tickets.length}<p>暂无反馈记录。</p>{/if}
  {#each tickets as t}
    <article><strong>#{t.id} · {t.model}</strong><p class="small muted">{new Date(t.created).toLocaleString()} · {t.reply?'已回复':'等待回复'}</p>
      <p>{t.message}</p>{#if t.reply}<p class="answer">OnePrint 回复<br/>{t.reply}</p>{/if}</article>
  {/each}
  {#if more}<button class="btn" disabled={busy} onclick={()=>run(()=>history(tickets[tickets.length-1].id))}>更早记录</button>{/if}
</section>
<style>
  fieldset{border:0;padding:0;min-width:0;display:grid;gap:14px;margin:16px 0 0}
  textarea.input{height:auto;min-height:104px;resize:vertical}
  .qr{display:grid;justify-items:center;gap:6px;margin:14px auto}
  canvas{width:min(100%,264px);height:auto;image-rendering:pixelated}
  article{border-top:1px solid var(--border);padding-top:14px;overflow-wrap:anywhere}
  p{white-space:pre-wrap;overflow-wrap:anywhere}
  .answer{background:var(--bg);padding:12px;border-radius:12px}
</style>
