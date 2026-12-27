<script lang="ts">
  import DeviceSupport from './DeviceSupport.svelte';
  import { onMount } from 'svelte';
  import { requestSettings } from '../lib/settings';
  let { csrf }: {csrf:string} = $props();
  const url='/api/settings/cloud';
  let settings=$state<{enabled:boolean; remotePrint?:boolean; online:boolean} | null>(null);
  let busy=$state(false), error=$state('');
  async function read(){
    error='';
    try { settings=await requestSettings(url); }
    catch { error='未能读取远程打印设置。'; }
  }
  onMount(()=>{ void read(); });
  async function toggle(){
    if(!settings || busy)return;
    const next=!settings.remotePrint;
    if(next && !confirm('允许云管理员和持有本设备固定二维码的人发送打印任务？重新开启后，原二维码仍可用。'))return;
    busy=true;error='';
    try {
      const token=localStorage.getItem('lanToken');
      const reply=await requestSettings<{remotePrint:boolean}>(url,{method:'POST',
        headers:{'Content-Type':'application/x-espprint-settings',...(token?{'X-Print-Token':token}:{})},
        body:csrf+'\n'+(next?'print-on':'print-off')});
      if(reply.remotePrint!==next) throw Error();
      settings.remotePrint=next;
    } catch { await read(); if(settings?.remotePrint!==next)error='未能保存，请检查管理权限、局域网口令和连接。'; }
    finally { busy=false; }
  }
</script>
{#if error || typeof settings?.remotePrint==='boolean'}
<section class="card card-pad">
  <h2>远程打印</h2>
  <p class="muted small">开启后，云管理员和持码人都能发送打印任务。关闭会暂停接收新任务，重新开启后原二维码仍可用。</p>
  {#if error}<p role="alert">{error}</p>{/if}
  {#if settings}
    <div class="row wrap"><span>{settings.remotePrint?'已开启':'已关闭'} · {settings.online?'云端在线':settings.enabled?'等待云端连接':'云服务已关闭'}</span>
    <button class="btn" disabled={busy || (!settings.enabled && !settings.remotePrint)} onclick={toggle}>{busy?'正在保存…':settings.remotePrint?'关闭远程打印':'开启远程打印'}</button></div>
  {:else}<button class="btn" onclick={read}>重新读取</button>{/if}
</section>
{#if settings?.remotePrint}<DeviceSupport {csrf} printing />{/if}
{/if}
