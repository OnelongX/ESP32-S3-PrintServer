<script lang="ts">
  import ArrowUpRight from '@lucide/svelte/icons/arrow-up-right';
  import ChevronRight from '@lucide/svelte/icons/chevron-right';
  import Usb from '@lucide/svelte/icons/usb';
  import Upload from '@lucide/svelte/icons/upload';
  import Wifi from '@lucide/svelte/icons/wifi';
  import { device } from '../lib/device.svelte';
  import { files } from '../lib/files.svelte';
  import { work } from '../lib/process.svelte';
  import { sections } from '../lib/navigation';
  import { overview } from '../lib/workbench';
  let { hasUpdate }: { hasUpdate: boolean } = $props();
  const state = $derived(overview(device));
</script>
<div class="desk">
  <header><small>OnePrint &nbsp;/&nbsp; ESP32-S3</small><h1>工作台</h1></header>
  <section class="device" aria-label="设备状态">
    <div class="device-head"><span>当前设备</span><b><i class="dot"></i>打印桥{state.bridge}</b></div>
    <h2>{state.model}</h2>
    <dl><div><dt>打印驱动</dt><dd>{state.usb}</dd></div><div><dt>扫描接口</dt><dd>{state.scanner}</dd></div></dl>
    <p role="status">{state.activity}</p>
  </section>
  <section><h2>打印与扫描</h2><div class="primary">
    {#each sections.slice(0,2) as it}
      <a href={'#/'+it.id} class="action"><span class="icons"><i><it.icon size={23}/></i><ArrowUpRight size={17}/></span><strong>{it.label}</strong><span class="hint">{it.hint}</span></a>
    {/each}
  </div></section>
  <section><h2>文件与工具</h2><div class="tools">
    {#each sections.slice(2) as it}
      <a href={'#/'+it.id}><it.icon size={21}/><span class="grow"><strong>{it.label}</strong><span class="hint">{it.hint}</span></span>
        {#if it.id === 'files'}<small>{files.loaded ? `${files.list.length} 个文件` : '…'}</small>{/if}
        {#if it.id === 'process'}<small>{work.loaded ? `${work.items.length} 页` : '…'}</small>{/if}<ChevronRight size={16}/></a>
    {/each}
    <a href="/setup" title="连接或切换 Wi-Fi 网络"><Wifi size={21}/><span class="grow"><strong>配网 / 切换 Wi-Fi</strong><span class="hint">连接新的 Wi-Fi 网络，热点和局域网都可用</span></span><ChevronRight size={16}/></a>
    <a href="/usb-diagnostics.html" target="_blank" rel="noopener noreferrer" title="在新标签页打开 USB 诊断"><Usb size={21}/><span class="grow"><strong>USB 诊断</strong><span class="hint">查看接入记录、驱动和扫描错误</span></span><ChevronRight size={16}/></a>
    {#if hasUpdate}<a href="/update"><Upload size={21}/><span class="grow"><strong>固件更新</strong><span class="hint">查看当前版本、检查官方更新或上传固件</span></span><ChevronRight size={16}/></a>{/if}
  </div></section>
</div>
<style>
  .desk{max-width:900px;margin:auto;display:grid;gap:24px}.desk header small{font-size:.75rem;font-weight:650;letter-spacing:.09em;color:var(--accent)}h1{font-size:clamp(1.7rem,3vw,2.35rem);margin-top:4px}h2{margin-bottom:10px}
  .device{background:#124d42;color:#fff;border-radius:18px;padding:20px 24px;overflow-wrap:anywhere}.device-head,.icons{display:flex;justify-content:space-between;align-items:center}.device-head{font-size:.8rem;color:#dbefe7}.device-head b{display:inline-flex;align-items:center;gap:6px;padding:4px 9px;background:#ffffff16;border-radius:20px}.device h2{font-size:clamp(1.3rem,3vw,1.9rem);margin:8px 0 15px}.device dl{display:flex;margin:0;gap:clamp(20px,6vw,70px)}dt{color:#cae4d9;font-size:.78rem}dd{margin:3px 0 0;font-weight:600}.device p{margin-top:16px;padding-top:12px;border-top:1px solid #ffffff36;font-size:.88rem}
  .primary{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:12px}a{color:var(--text);text-decoration:none}a:hover,a:focus-visible{background:var(--accent-soft)}.action,.tools{border:1px solid var(--border);background:var(--surface);border-radius:15px}.action{padding:16px;display:flex;flex-direction:column;align-items:stretch}.icons{color:var(--muted);margin-bottom:14px}.icons i{background:var(--accent-soft);color:var(--accent);display:grid;place-items:center;border-radius:11px;width:40px;height:40px}.hint{display:block;font-size:.82rem;color:var(--muted);margin-top:4px;line-height:1.55}.tools a{display:flex;align-items:center;gap:12px;padding:13px 16px;min-height:48px;color:var(--accent)}.tools a:first-child{border-radius:15px 15px 0 0}.tools a:last-child{border-radius:0 0 15px 15px}.tools a+a{border-top:1px solid var(--border)}.tools strong{color:var(--text)}.tools small{color:var(--muted)}
  @media(max-width:760px){.desk{gap:19px}.device{padding:16px 18px}.action{padding:13px}.icons{margin-bottom:10px}}
</style>
