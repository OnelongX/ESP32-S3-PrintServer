<script lang="ts">
  import { onMount } from 'svelte';
  import ArrowLeft from '@lucide/svelte/icons/arrow-left';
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
  import { connect } from './lib/device.svelte';
  import { loadFiles } from './lib/files.svelte';
  import { loadWork } from './lib/process.svelte';
  import { initScanSync } from './lib/scan.svelte';
  import { ui } from './lib/ui.svelte';

  import WorkbenchView from './views/WorkbenchView.svelte';
  import { sections } from './lib/navigation';
  let hash = $state(location.hash);
  let main: HTMLElement;
  let hasUpdate = $state(false);
  const section = $derived(sections.find(it => it.id === hash.replace(/^#\/?/, '').split('/')[0]));
  const current = $derived(section?.id ?? '');

  onMount(() => {
    const controller = new AbortController();
    fetch('/update/status', {signal:controller.signal, cache:'no-store'}).then(async r => {
      if (r.ok && r.headers.get('content-type')?.startsWith('text/plain'))
        hasUpdate = (await r.text()).trim().split('\n').length === 4;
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
  <Sidebar {current} {hasUpdate} />
  <main bind:this={main} tabindex="-1">
      {#if section}
        <header class="topbar">
          <a href="#/" aria-label="返回工作台"><ArrowLeft size={18} />工作台</a>
          <strong>{section.label}</strong>
        </header>
      {/if}
      <div class="content">
        {#if !current}
          <WorkbenchView {hasUpdate} />
        {:else if current === 'printer'}
          <PrinterView />
        {:else if current === 'scanner'}
          <ScannerView />
        {:else if current === 'files'}
          <FilesView />
        {:else if current === 'settings'}
          <SettingsView />
        {:else}
          <ProcessView />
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
  .app {
    display: grid;
    grid-template-columns: var(--sidebar) 1fr;
    height: 100%;
  }
  main {
    min-width: 0;
    height: 100%;
    overflow: auto;
    display: flex;
    flex-direction: column;
  }
  .content {
    width: 100%;
    max-width: 1180px;
    margin: 0 auto;
    padding: 28px 32px 48px;
    flex: 1;
  }
  .topbar {
    position: sticky;
    top: 0;
    z-index: 5;
    display: flex;
    align-items: center;
    gap: 6px;
    padding: 8px 10px;
    padding-top: max(8px, env(safe-area-inset-top));
    background: color-mix(in srgb, var(--bg) 88%, transparent);
    backdrop-filter: blur(10px);
    -webkit-backdrop-filter: blur(10px);
    border-bottom: 1px solid var(--border);
  }
  .topbar a { display:inline-flex;min-height:44px;align-items:center;gap:5px;padding:0 8px;text-decoration:none }
  @media(min-width:761px){.topbar{display:none}}
  @media (max-width: 760px) {
    .app {
      grid-template-columns: 1fr;
    }
    .app :global(.sidebar) {
      display: none;
    }
    .content {
      padding: 16px 14px 40px;
      padding-bottom: max(40px, env(safe-area-inset-bottom));
    }
  }
</style>
