<script lang="ts">
  import DeviceSupport from './DeviceSupport.svelte';
  import CloudSupport from './CloudSupport.svelte';
  import { onMount } from 'svelte';
  import { requestSettings } from '../lib/settings';
  let { csrf }: {csrf:string} = $props();
  const url='/api/settings/cloud';
  type Cloud = {deviceRef?:string;enabled:boolean; remotePrint?:boolean; online:boolean; flags?:number;
    autoManaged?:boolean; registration?:string; cloudLink?:string; remoteState?:string};
  let settings=$state<Cloud|null>(null);
  let busy=$state(false), error=$state(''), stale=$state(false), advanced=$state(false);
  let reading=0, revision=0;
  const linkNotes:Record<string,string>={
    wifi_offline:'设备未连接 Wi-Fi，请先完成配网。',waiting_time:'正在校时，完成后设备会自动连接。',
    waiting_idle:'正在等待本机服务就绪或作业结束，稍后自动同步。',
    unreachable:'暂时无法联系云端，请检查网络。',rejected:'云端拒绝了连接，请核对设备登记状态。',
    local_error:'设备暂时无法完成同步，请稍后重试。',worker_error:'连接服务未启动，请点击重新连接。'
  };
  const printNotes:Record<string,string>={
    no_printer:'请连接 USB 打印机。',target:'请将本机 USB 打印机设为默认打印目标。',
    unsupported:'当前打印驱动暂不支持扫码打印。',syncing:'正在同步权限，请稍候。',
    mono:'支持 A4 黑白打印，每次最多 3 页。',cups:'云端转换需要已验证的打印配置。'
  };
  const link=$derived(!settings?.enabled?'云连接已关闭':
    settings.registration==='revoked'?'设备授权已撤销，请联系管理员。':
    settings.registration==='pending'?'等待云管理员确认登记。':
    settings.online?'云端在线':linkNotes[settings.cloudLink||'']||'正在连接云端…');
  const ota=$derived(!!((settings?.flags??0)&2));
  async function read(){
    if(reading||busy)return;
    const id=++revision;
    reading=id;
    try{
      const data=await requestSettings<Cloud>(url);
      if(id===revision){settings=data;stale=false;}
    }catch{if(id===revision)stale=true;}
    finally{if(reading===id)reading=0;}
  }
  onMount(()=>{
    void read();
    const timer=setInterval(()=>{if(!document.hidden)void read();},5000);
    return ()=>{revision++;clearInterval(timer);};
  });
  async function change(command:string){
    if(!settings||busy)return;
    if(command==='print-on'&&!confirm('允许云管理员和持有本设备固定二维码的人发送打印任务？重新开启后，原二维码仍可用。'))return;
    if(command==='ota-on'&&!confirm('允许云管理员在设备空闲时下发经过签名验证的新版固件？'))return;
    busy=true;error='';revision++;reading=0;
    try{
      const token=localStorage.getItem('lanToken');
      await requestSettings(url,{method:'POST',
        headers:{'Content-Type':'application/x-espprint-settings',...(token?{'X-Print-Token':token}:{})},
        body:csrf+'\n'+command});
    }catch(e){error=e instanceof Error?e.message:'未能保存设置，请检查管理权限。';}
    finally{
      busy=false;
      await read();
    }
  }
</script>
{#if stale || error || typeof settings?.remotePrint==='boolean'}
<section class="card card-pad" class:stale-card={stale && !!settings}>
  <h2>远程打印</h2>
  {#if stale}<div class="row wrap stale-bar"><p role="alert">无法刷新设备状态，以下为上次读取结果，请检查连接和管理员登录状态。</p>
    <button class="btn" onclick={read}>重新读取</button></div>{/if}
  {#if error}<p role="alert">{error}</p>{/if}
  {#if settings}
    <p class="muted small">开启后，云管理员和持码人都能发送打印任务。关闭会暂停接收新任务，重新开启后原二维码仍可用。</p>
    <div class="row wrap"><span role="status">{settings.remotePrint?'已开启':'已关闭'} · {stale?'状态待刷新（上次：'+link+'）':link}</span>
      <button class="btn" disabled={busy || stale || (!settings.enabled && !settings.remotePrint)} onclick={()=>change(settings?.remotePrint?'print-off':'print-on')}>{settings.remotePrint?'关闭远程打印':'开启远程打印'}</button>
      {#if !settings.online && settings.enabled && settings.registration!=='revoked'}
        <button class="btn" disabled={busy || stale} onclick={()=>change('reconnect')}>重新连接</button>
      {/if}
    </div>
    {#if settings.remotePrint && settings.online && printNotes[settings.remoteState||'']}
      <p class="muted small">{printNotes[settings.remoteState||'']}</p>
    {/if}
    {#if !settings.online && settings.deviceRef}
      <p class="muted small">设备编号 <code>{settings.deviceRef}</code></p>
    {/if}
    {#if settings.autoManaged}
      <div class="row wrap ota">
        <span>云端升级授权 · {ota?'已允许':'未授权'}</span>
        <button class="btn" disabled={busy || stale} onclick={()=>change(ota?'ota-off':'ota-on')}>{ota?'关闭升级授权':'允许云端升级'}</button>
      </div>
      <p class="muted small">仅允许安装已签名的新版固件。更改后，管理台会在设备下次上报时更新。</p>
    {:else if !settings.enabled || ((settings.flags??0)&1)}
      <button class="btn" disabled={stale} onclick={()=>advanced=!advanced}>{advanced?'收起授权设置':'管理云连接与升级授权'}</button>
    {/if}
  {/if}
</section>
{#if advanced && settings && !settings.autoManaged && !stale}<CloudSupport {csrf}/>{/if}
{#if settings?.remotePrint && settings.online && !stale && ['mono','cups',undefined].includes(settings.remoteState)}
  <DeviceSupport {csrf} printing />
{/if}
{/if}
<style>
  code {overflow-wrap:anywhere}
  .ota {border-top:1px solid var(--border);margin-top:16px;padding-top:16px}
  .stale-bar {margin-bottom:10px}
  .stale-bar p {margin:0}
  .stale-card .muted, .stale-card [role=status] {opacity:0.75}
</style>
