<script lang="ts">
  import LayoutDashboard from '@lucide/svelte/icons/layout-dashboard';
  import Printer from '@lucide/svelte/icons/printer';
  import Usb from '@lucide/svelte/icons/usb';
  import Upload from '@lucide/svelte/icons/upload';
  import { sections } from '../lib/navigation';
  import { device } from '../lib/device.svelte';
  let { current, hasUpdate }: { current: string; hasUpdate: boolean } = $props();
  const links = [{ id: '', label: '工作台', icon: LayoutDashboard }, ...sections];
</script>
<nav class="sidebar" aria-label="主导航">
  <div class="brand"><span><Printer size={23}/></span><strong>OnePrint<small>ESP32-S3</small></strong></div>
  {#each links as it}
    <a href={'#/' + it.id} aria-current={current === it.id ? 'page' : undefined}><it.icon size={19}/>{it.label}</a>
  {/each}
  <a href="/usb-diagnostics.html" target="_blank" rel="noopener noreferrer" title="在新标签页打开 USB 诊断"><Usb size={19}/>USB 诊断</a>
  <div class="foot">
    {#if hasUpdate}<a href="/update"><Upload size={17}/>固件更新</a>{/if}
    <p><span class="dot"></span>{device.online ? (device.polling ? '打印桥在线 · 定时刷新' : '打印桥在线') : device.reconnecting ? '打印桥正在重连' : '正在连接打印桥'}</p>
  </div>
</nav>
<style>
  nav{height:100%;overflow:auto;background:var(--surface);border-right:1px solid var(--border);padding:28px 16px;display:flex;flex-direction:column;gap:5px}
  .brand{display:flex;align-items:center;gap:12px;padding:0 8px 28px}.brand span{display:grid;place-items:center;width:42px;height:42px;border-radius:13px;background:#086652;color:white}small{display:block;font-size:.73rem;letter-spacing:.12em;color:var(--muted)}
  a{display:flex;align-items:center;gap:12px;padding:12px;border-radius:10px;text-decoration:none;color:var(--muted);font-weight:600}a:hover,a[aria-current]{background:var(--accent-soft);color:var(--accent)}
  .foot{margin-top:auto;padding-top:18px}.foot p{padding:12px;display:flex;align-items:center;gap:8px;color:var(--muted);font-size:.83rem}
</style>
