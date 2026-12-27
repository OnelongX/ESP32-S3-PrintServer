<script lang="ts">
  import MessageSquare from '@lucide/svelte/icons/message-square';
  import QrCode from '@lucide/svelte/icons/qr-code';
  import ChevronRight from '@lucide/svelte/icons/chevron-right';
  import X from '@lucide/svelte/icons/x';
  import DeviceSupport from './DeviceSupport.svelte';
  import {requestSettings,SettingsError} from '../lib/settings';
  let panel:HTMLDialogElement;
  let printing=$state(false),csrf=$state(''),error=$state(''),locked=$state(false);
  let attempt=0;
  async function open(scan:boolean){
    const seq=++attempt;
    printing=scan;csrf=error='';locked=false;
    if(!panel.open)panel.showModal();
    try{
      const data=await requestSettings<{token:string}>('/api/settings/network');
      if(seq!==attempt)return;
      if(!data.token)throw Error();
      csrf=data.token;
    }catch(e){
      if(seq!==attempt)return;
      locked=e instanceof SettingsError&&[401,403].includes(e.status);
      error=locked?'此设备已启用管理保护，请先登录。':'暂时无法连接设备，请稍后重试。';
    }
  }
</script>
<div class="entries card">
  <button onclick={()=>open(false)}><i><MessageSquare size={20}/></i>
    <span>问题反馈<small>提交问题、查看回复</small></span><ChevronRight size={16}/></button>
  <button onclick={()=>open(true)}><i><QrCode size={20}/></i>
    <span>扫码打印<small>查看和保存打印码</small></span><ChevronRight size={16}/></button>
</div>
<dialog bind:this={panel} aria-label={printing?'扫码打印':'问题反馈'} onclose={()=>{attempt++;csrf=error='';}}>
  <button class="icon-btn close" aria-label="关闭窗口" onclick={()=>panel.close()}><X size={20}/></button>
  {#if csrf}
    <DeviceSupport {csrf} {printing} autoShow />
  {:else}
    <div class="card-pad">
      <h2>{printing?'扫码打印':'问题反馈'}</h2>
      <p role="status">{error||'正在连接设备…'}</p>
      {#if locked}<a class="btn" href="#/settings/support">登录后继续</a>
      {:else if error}<button class="btn" onclick={()=>open(printing)}>重试</button>{/if}
    </div>
  {/if}
</dialog>
<style>
  .entries{display:grid;grid-template-columns:1fr 1fr;margin-top:16px;padding:12px 0}
  .entries button{display:flex;text-align:left;align-items:center;gap:12px;padding:4px 22px;border:0;background:none;color:var(--text);font:inherit;cursor:pointer}
  .entries button+button{border-left:1px solid var(--border)}
  .entries button:hover span{color:var(--accent)}
  i{display:grid;place-items:center;width:40px;height:40px;border-radius:12px;background:var(--accent-soft);color:var(--accent)}
  button+button i{background:#4589e718;color:#4484d6}
  span{flex:1;font-weight:650}
  small{display:block;font-weight:400;color:var(--muted);margin-top:3px}
  dialog{position:fixed;inset:0;margin:auto;padding:0;color:var(--text);background:var(--surface);border:none;border-radius:18px;width:min(480px,94vw);max-height:88dvh;box-shadow:var(--shadow-lg)}
  dialog::backdrop{background:#062a3080}
  .close{position:absolute;right:10px;top:10px}
  dialog :global(.card-pad){padding:24px}
  @media(max-width:650px){
    .entries{margin-top:12px;padding:8px 0}
    .entries button{padding:4px 10px;gap:7px;font-size:14px}
    i{width:32px;height:32px;border-radius:9px}
    small{display:none}
    dialog :global(.card-pad){padding:19px}
  }
</style>
