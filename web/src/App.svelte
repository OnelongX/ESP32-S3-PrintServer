<script lang="ts">
  import { onMount } from 'svelte';
  import Settings from '@lucide/svelte/icons/settings';
  import Wifi from '@lucide/svelte/icons/wifi';
  import Brand from './components/Brand.svelte';
  import MoreView from './views/MoreView.svelte';
  import Tasks from './components/Tasks.svelte';
  import Sidebar from './components/Sidebar.svelte';
  import Toasts from './components/Toasts.svelte';
  import PrintDialog from './components/PrintDialog.svelte';
  import Viewer from './components/Viewer.svelte';
  import FilePicker from './components/FilePicker.svelte';
  import PrinterView from './views/PrinterView.svelte';
  import ScannerView from './views/ScannerView.svelte';
  import FilesView from './views/FilesView.svelte';
  import ProcessView from './views/ProcessView.svelte';
  import SettingsView from './views/SettingsView.svelte';
  import { connect, device } from './lib/device.svelte';
  import { loadFiles } from './lib/files.svelte';
  import { loadWork } from './lib/process.svelte';
  import { initScanSync } from './lib/scan.svelte';
  import { ui } from './lib/ui.svelte';

  import WorkbenchView from './views/WorkbenchView.svelte';
  import { sections } from './lib/navigation';
  let hash = $state(location.hash);
  let main: HTMLElement;
  let version = $state('');
  const tab = $derived(hash.split('/')[2] || '');
  const section = $derived(sections.find(it => it.id === hash.replace(/^#\/?/, '').split('/')[0]));
  const current = $derived(section?.id ?? '');

  onMount(() => {
    const controller = new AbortController();
    fetch('/update/status', {signal:controller.signal, cache:'no-store'}).then(async r => {
      if (r.ok && r.headers.get('content-type')?.startsWith('text/plain'))
        {
          const lines = (await r.text()).trim().split('\n');
          if (lines.length === 4) version = lines[0];
        }
    }).catch(() => {});
    const onHash = () => { hash = location.hash; main.scrollTop = 0; main.focus({preventScroll:true}); };
    addEventListener('hashchange', onHash);
    const stopScanSync = initScanSync();
    const disconnect = connect();
    loadFiles();
    loadWork();
    return () => { controller.abort(); disconnect(); stopScanSync(); removeEventListener('hashchange', onHash); };
  });

  $effect(() => {
    document.title = `${section?.label ?? '工作台'} · OnePrint`;
  });
</script>

<div class="app">
  <Sidebar {current} {version} />
  <main bind:this={main} tabindex="-1">
    <div class="content">
      <header class="topbar">
        {#if !current}<div class="logo"><Brand /></div>{/if}
        <h1 class:home={!current}>{section?.label ?? '工作台'}</h1>
        <div class="connection">
          {#if device.online && device.network?.ipv4 && device.network.ipv4 !== '0.0.0.0'}
            <a class="network" href="#/settings/network"><Wifi size={17}/>{device.network.ipv4}</a>
          {/if}
          <span class:online={device.online} title={device.polling ? '定时刷新' : undefined}>
            <i></i>打印桥{device.online ? '在线' : device.reconnecting ? '正在重连' : '连接中'}
          </span>
          <a class="gear" href="#/settings" aria-label="设备设置"><Settings size={19}/></a>
        </div>
      </header>
      {#if !current}
        <WorkbenchView />
      {:else if current === 'printer' || current === 'printers'}
        {#key current}<PrinterView manage={current === 'printers'} />{/key}
      {:else if current === 'scanner'}
        <ScannerView />
      {:else if current === 'history'}
        <Tasks />
      {:else if current === 'files'}
        <FilesView />
      {:else if current === 'settings' || current === 'maintenance'}
        {#key current}<SettingsView {tab} {version} maintenance={current === 'maintenance'}/>{/key}
      {:else if current === 'more'}
        <MoreView {version}/>
      {:else}
        <ProcessView tool={tab} />
      {/if}
    </div>
  </main>
</div>

{#if ui.printFile}
  <PrintDialog file={ui.printFile} onclose={() => (ui.printFile = null)} />
{/if}
{#if ui.viewFile}
  <Viewer file={ui.viewFile} onclose={() => (ui.viewFile = null)} />
{/if}
{#if ui.picker}
  <FilePicker {...ui.picker} onclose={() => (ui.picker = null)} />
{/if}
<Toasts />

<style>
  .app{display:grid;grid-template-columns:var(--sidebar) minmax(0,1fr);grid-template-rows:100%;height:100%}
  main{overflow:auto;min-width:0;grid-row:1;grid-column:-2}
  .content{width:100%;max-width:1270px;margin:auto;padding:0 clamp(24px,3vw,40px) 42px}
  .topbar,.connection,.connection span,.network{display:flex;align-items:center}
  .topbar{justify-content:space-between;height:96px;padding-top:env(safe-area-inset-top)}
  .topbar h1{font-size:26px}
  .connection{gap:18px;color:var(--muted);font-size:13px}
  .connection span{gap:10px}
  i{width:7px;height:7px;border-radius:50%;background:var(--warn)}
  .online i{background:#14ac79;box-shadow:0 0 0 4px var(--accent-soft)}
  a{text-decoration:none}
  .network{gap:8px;border-right:1px solid var(--border);padding-right:18px;color:var(--muted)}
  .gear{width:38px;height:38px;display:grid;place-items:center;background:var(--surface);border:1px solid var(--border);color:var(--text);border-radius:12px}
  .logo{display:none}
  @media(max-width:920px){
    .app{grid-template-columns:100%;grid-template-rows:minmax(0,1fr) auto}
    .content{padding:0 16px 22px}
    .topbar{height:calc(70px + env(safe-area-inset-top))}
    .logo{display:block}
    .home,.network{display:none}
    .topbar h1{font-size:21px}
    .connection{gap:12px;font-size:12px}
    .gear{width:34px;height:34px}
  }
  @media(max-width:370px){.content{padding-inline:10px}.connection{gap:9px;font-size:11px}}
</style>
