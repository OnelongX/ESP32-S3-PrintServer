<script lang="ts">
  import QrCode from '@lucide/svelte/icons/qr-code';
  import Download from '@lucide/svelte/icons/download';
  import { device } from '../lib/device.svelte';

  const cloud = $derived(device.cups);
  const enabled = $derived(!!cloud?.remotePrint);
  const synced = $derived(device.online && enabled && !!cloud?.remoteOnline);
  const mono = $derived(cloud?.remoteRoute === 'mono');
  let pending = $state(false);
  let error = $state('');
  let image = $state('');
  let generation = $state(0);
  const messages:Record<string,string> = {
    not_ready:'云端暂未确认该机型。请检查打印机连接和驱动适配状态。',
    unavailable:'云端暂未为这台设备开放扫码打印，请联系服务管理员。',
    unsupported:'当前云服务尚未部署扫码打印接口。',
    usb_busy:'设备正忙，请稍后再试。',
    storage:'设备无法保存设置，请检查存储空间。',
    cloud:'未能从云端获取固定码，请稍后重试。'
  };
  $effect(()=>{
    if (!synced || generation !== cloud?.generation) image = '';
  });
  async function command(action:'print-on'|'print-off'|'support:invite') {
    if (pending) return;
    if (action==='print-on' && !confirm('开启后，云管理员和持有本机固定二维码的人均可发送打印任务，旧码也会恢复生效。确认开启？')) return;
    const gen = cloud?.generation;
    pending=true; error=''; image='';
    try {
      const res=await fetch('/api/settings/cloud',{method:'POST',cache:'no-store',
        headers:{'Content-Type':'application/x-espprint-settings'},body:action,signal:AbortSignal.timeout?.(60000)});
      const data=await res.json();
      if (!res.ok || data.error) {error=messages[data.error] || '请求失败，请检查云端连接。';return;}
      if (action!=='support:invite') return;
      const rows=data.rows, n=rows?.length;
      if (!gen || gen!==cloud?.generation || !synced) return;
      if (!data.permanent || !Array.isArray(rows) || n<21 || n>80 || (n-21)%4 ||
          !rows.every(row=>typeof row==='string' && row.length===n && /^[01]+$/.test(row))) {
        error='云端返回的二维码格式有误。';return;
      }
      const canvas=document.createElement('canvas'), scale=12;
      canvas.width=canvas.height=(n+8)*scale;
      const ctx=canvas.getContext('2d')!;
      ctx.fillStyle='white';ctx.fillRect(0,0,canvas.width,canvas.height);
      ctx.fillStyle='black';
      rows.forEach((row:string,y:number)=>{
        for(let x=0;x<n;x++) if(row[x]==='1') ctx.fillRect((x+4)*scale,(y+4)*scale,scale,scale);
      });
      generation=gen;
      image=canvas.toDataURL('image/png');
    } catch {error='未收到打印桥响应，请检查网络后重试。';}
    finally {pending=false;}
  }
</script>

<div class="layout">
  <section class="card card-pad">
    <div class="row wrap"><h2 class="grow">{device.model}</h2>
      <span class:synced>{synced?'已同步云端':enabled?'已开启 · 等待同步':'已关闭'}</span>
    </div>
    <p role="status">
      {#if !device.online}正在重连打印桥…
      {:else if !cloud?.generation}
        {device.printing?'设备正忙，请稍候。':device.usb?'当前打印机暂不支持扫码远程打印。':'请先连接 USB 打印机。'}
      {:else if synced && mono}已匹配 Brother 专用驱动，支持 A4 单面黑白打印，每次最多 3 页。
      {:else if synced}扫码打印需云端确认 CUPS 驱动和实际出纸记录。请获取二维码检查可用性。
      {:else}{cloud.message}{/if}
    </p>
    <button class="btn" class:primary={!enabled} disabled={pending || !device.online || (!enabled && (!cloud?.generation || device.printing))}
      onclick={()=>command(enabled?'print-off':'print-on')}>{enabled?'关闭远程打印':'开启远程打印'}</button>
    <div class="info">
      <h3>谁可以打印？</h3>
      <p>开启后，云管理员和持有这台打印桥固定二维码的人都能发送打印任务。请只向可信的人分享。</p>
      <p>关闭后停止接收任务。再次开启时，之前保存的二维码也会恢复生效。</p>
      <a href="#/printers">查看打印机与驱动</a>
    </div>
    {#if error}<p class="error" role="alert">{error}</p>{/if}
  </section>
  <section class="card card-pad code" aria-busy={pending}>
    <h2>固定打印码</h2>
    {#if image}
      <img src={image} alt="远程打印二维码" />
      <p>用手机扫码，打开云端页面并提交文件。</p>
    {:else}
      <div class="placeholder"><QrCode size={68}/></div>
      <p>{pending?'正在请求打印桥…':synced?'获取后可扫码或保存为图片。':'开启远程打印并同步云端后可取码。'}</p>
    {/if}
    <div class="row wrap">
      <button class="btn" class:primary={!image} onclick={()=>command('support:invite')} disabled={!synced || pending || cloud?.busy}>{image?'重新获取':'获取二维码'}</button>
      {#if image}<a class="btn primary" download="OnePrintHP.png" href={image}><Download size={17}/>保存图片</a>{/if}
    </div>
  </section>
</div>
<style>
  .layout{display:grid;grid-template-columns:minmax(0,1.25fr) minmax(310px,1fr);gap:18px}
  h2{overflow-wrap:anywhere}
  span{font-size:13px;color:var(--muted)}
  .synced{color:var(--accent)}
  p{line-height:1.7;color:var(--muted);margin:12px 0 18px}
  .info{margin-top:24px;padding-top:22px;border-top:1px solid var(--border)}
  .error{color:var(--warn)}
  .code{text-align:center}
  .code .row{justify-content:center}
  img,.placeholder{display:grid;place-items:center;max-width:100%;width:252px;aspect-ratio:1;margin:18px auto 0}
  .placeholder{background:var(--surface-2);color:var(--muted);border-radius:14px}
  @media(max-width:740px){.layout{grid-template-columns:100%}}
</style>
