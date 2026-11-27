<script lang="ts">
  import { displayError, scanError, scanPhase } from '../lib/zh';
  import ScanLine from '@lucide/svelte/icons/scan-line';
  import CircleStop from '@lucide/svelte/icons/circle-stop';
  import Printer from '@lucide/svelte/icons/printer';
  import Download from '@lucide/svelte/icons/download';
  import Layers from '@lucide/svelte/icons/layers';
  import LoaderCircle from '@lucide/svelte/icons/loader-circle';
  import { device } from '../lib/device.svelte';
  import { download, files, formatSize, thumbUrl } from '../lib/files.svelte';
  import { addFilesToWork } from '../lib/process.svelte';
  import {
    cancelScan,
    scanProgress,
    scanUi,
    sourceLabel,
    startKept,
    startStream,
    type ScanPaper,
  } from '../lib/scan.svelte';
  import { go, openPrint, openViewer, toast } from '../lib/ui.svelte';
      import { defaultPaper } from '../lib/layout';

  const saved = (() => {
    try {
      return JSON.parse(localStorage.getItem('scanSettings.v2') || '{}');
    } catch {
      return {};
    }
  })();
  let paper = $state<ScanPaper>(saved.paper || defaultPaper());
  let dpi = $state<number>(saved.dpi || 150);
  let starting = $state(false);
  let canceling = $state(false);

  $effect(() => {
    try {
      localStorage.setItem('scanSettings.v2', JSON.stringify({ paper, dpi }));
    } catch {
      /* private mode */
    }
  });

  const st = $derived(device.scan);
  const scanning = $derived(st?.state === 'scanning' || scanUi.streaming);
  const progress = $derived(scanProgress(st));
  const recent = $derived(files.list.filter((f) => f.source === 'scan').slice(0, 8));
  const aspect = $derived(paper === 'card' ? 2400 / 1700 : paper === 'letter' ? 8.5 / 11 : 210 / 297);
  const printerBusy = $derived(device.printer?.state === 'processing');

  const statusText = $derived.by(() => {
    if (!st) return '';
    if (scanning) {
      const who = st.source && st.source !== 'web' && st.source !== 'stream' ? ` · 由${sourceLabel(st.source)}启动` : '';
      if (!st.lines) return `正在等待扫描仪${who}`;
      return `正在扫描 ${Math.round(progress * 100)}% · ${formatSize(scanUi.received || st.bytes)}${who}`;
    }
    if (st.state === 'failed') return `扫描失败：${scanError(st.error)}`;
    if (st.state === 'canceled') return '已取消';
    if (st.state === 'done') return `扫描完成：${st.width} × ${st.height} 像素 · ${st.dpi} dpi · ${Math.round(st.elapsed)} 秒`;
    return '';
  });

  async function requestCancel() {
    if (canceling) return;
    canceling = true;
    try {
      await cancelScan();
      toast('已发送取消请求，请等待扫描停止。');
    } catch (e) {
      toast(`取消扫描未获确认：${displayError(e, '请检查连接和扫描状态后重试')}`, 'error');
    } finally {
      canceling = false;
    }
  }

  async function scan() {
    starting = true;
    try {
      if (dpi >= 600) {
        const p = startStream(paper, dpi);
        starting = false;
        await p;
      } else {
        await startKept(paper, dpi);
      }
    } catch (e) {
      toast(displayError(e, '无法启动扫描'), 'error');
    } finally {
      starting = false;
    }
  }
</script>

<div class="layout">
  <section class="card card-pad settings">
    <h2>扫描设置</h2>
    <div class="field">
      <span class="label">原稿</span>
      <div class="seg">
        <button class:on={paper === 'a4'} onclick={() => (paper = 'a4')} disabled={scanning}>A4</button>
        <button class:on={paper === 'letter'} onclick={() => (paper = 'letter')} disabled={scanning}>美式信纸</button>
        <button class:on={paper === 'card'} onclick={() => (paper = 'card')} disabled={scanning}>证件</button>
      </div>
      {#if paper === 'card'}
        <p class="muted small">将证件放在扫描玻璃板有箭头标记的一角。此模式仅扫描该区域，用时更短。</p>
      {/if}
    </div>
    <div class="field">
      <span class="label">分辨率</span>
      <div class="seg">
        {#each [150, 300, 600] as d}
          <button class:on={dpi === d} onclick={() => (dpi = d)} disabled={scanning}>{d} dpi</button>
        {/each}
      </div>
      <p class="muted small">
        {#if dpi === 150}快速扫描，适合在屏幕上阅读。{:else if dpi === 300}适合文档和复印。{:else}适合照片，耗时较长。只有当前浏览器接收，请保持此页面打开。{/if}
      </p>
    </div>
    <div class="go">
      {#if scanning}
        <button class="btn big danger" onclick={requestCancel} disabled={canceling}><CircleStop size={18} /> {canceling ? '正在请求取消…' : '取消扫描'}</button>
      {:else}
        <button
          class="btn primary big"
          onclick={scan}
          disabled={starting || !device.online || !device.printer?.connected || !st?.scanner || st.reconnect_usb || printerBusy}
        >
          {#if starting}<LoaderCircle size={18} class="spin" />{:else}<ScanLine size={18} />{/if} 开始扫描
        </button>
      {/if}
    </div>
    {#if st?.phase && (scanning || st.state === 'failed' || st.state === 'canceled')}
      <p class="muted small">扫描阶段：{scanPhase(st.phase)}{st.usb_ep ? ` · USB 0x${st.usb_ep.toString(16).padStart(2, '0')}` : ''}</p>
    {/if}
    {#if st?.reconnect_usb}
      <p class="err small">USB 传输未完成。请拔插打印机的 USB 线，再开始下一次作业。</p>
    {:else if device.loaded && !st?.scanner}
      <p class="err small">未检测到扫描接口，请检查打印机电源和 USB 连接。</p>
    {:else if printerBusy && !scanning}
      <p class="muted small">正在打印，请等当前作业完成再扫描。</p>
    {/if}
    {#if st?.button}
      <p class="muted small hint">
        短按打印桥上的扫描按键也可扫描（{st.button.paper === 'letter' ? '美式信纸' : 'A4'}，{st.button.dpi} dpi）。
        已打开的工作台会接收扫描件。
      </p>
    {/if}
  </section>

  <section class="card preview-card">
    <div class="paper" style:aspect-ratio={aspect} style:width={`min(100%, 520px, calc(70vh * ${aspect}))`}>
      {#if scanUi.preview && (scanning || st?.state === 'done' || scanUi.lastFile)}
        <img src={scanUi.preview} alt="扫描预览" />
      {:else}
        <div class="placeholder muted">
          <ScanLine size={36} strokeWidth={1.4} />
          <span>{scanning ? '扫描仪正在准备…' : '扫描预览将在此处显示'}</span>
        </div>
      {/if}
      {#if scanning}
        <div class="beam" style:top={`${progress * 100}%`}></div>
      {/if}
    </div>
    <div class="status">
      {#if scanning}
        <div class="bar"><div style:width={`${Math.max(2, progress * 100)}%`}></div></div>
      {/if}
      <p class:err={st?.state === 'failed'} class="small">{statusText}</p>
      {#if scanUi.error}<p class="err small">{scanUi.error}</p>{/if}
      {#if scanUi.lastFile && !scanning}
        {@const f = scanUi.lastFile}
        <div class="row wrap actions">
          <button class="btn primary" onclick={() => openPrint(f)}><Printer size={17} /> 打印副本</button>
          <button
            class="btn"
            onclick={async () => {
              await addFilesToWork([f]);
              toast('已添加到文档处理', 'ok', [{ label: '打开', run: () => go('process') }]);
            }}><Layers size={17} /> 文档处理</button
          >
          <button class="btn ghost" onclick={() => download(f.blob, f.name)}><Download size={17} /> 下载</button>
        </div>
      {/if}
    </div>
  </section>

  {#if recent.length}
    <section class="recent">
      <div class="row"><h2 class="grow">最近的扫描件</h2><a href="#/files" class="small">全部文件</a></div>
      <div class="strip">
        {#each recent as f (f.id)}
          <button class="thumb" onclick={() => openViewer(f)} title={f.name}>
            <img src={thumbUrl(f)} alt={f.name} loading="lazy" />
          </button>
        {/each}
      </div>
    </section>
  {/if}
</div>

<style>
  .layout {
    display: grid;
    grid-template-columns: minmax(280px, 360px) 1fr;
    gap: 18px;
    align-items: start;
  }
  .settings {
    display: grid;
    gap: 18px;
  }
  .settings h2 {
    margin-bottom: -4px;
  }
  .go .btn {
    width: 100%;
  }
  .hint {
    border-top: 1px solid var(--border);
    padding-top: 14px;
  }
  .preview-card {
    padding: 20px;
    display: grid;
    gap: 14px;
    justify-items: center;
  }
  .paper {
    position: relative;
    background: var(--paper);
    border-radius: 6px;
    box-shadow:
      0 0 0 1px var(--border),
      var(--shadow);
    overflow: hidden;
    display: grid;
  }
  .paper img {
    position: absolute;
    inset: 0;
    width: 100%;
    height: 100%;
    object-fit: contain;
  }
  .placeholder {
    display: grid;
    place-items: center;
    align-content: center;
    gap: 10px;
    text-align: center;
    padding: 20px;
    color: #8a909c;
  }
  .beam {
    position: absolute;
    left: 0;
    right: 0;
    height: 3px;
    background: linear-gradient(90deg, transparent, var(--accent), transparent);
    box-shadow: 0 0 14px var(--accent);
    transition: top 0.9s linear;
  }
  .status {
    width: min(100%, 520px);
    display: grid;
    gap: 8px;
  }
  .actions {
    margin-top: 4px;
  }
  .recent {
    grid-column: 1 / -1;
  }
  .strip {
    display: flex;
    gap: 10px;
    overflow-x: auto;
    padding: 10px 2px 4px;
  }
  .thumb {
    flex: none;
    width: 96px;
    height: 128px;
    padding: 0;
    border: 1px solid var(--border);
    border-radius: 8px;
    background: var(--paper);
    overflow: hidden;
    cursor: pointer;
  }
  .thumb img {
    width: 100%;
    height: 100%;
    object-fit: contain;
  }
  @media (max-width: 900px) {
    .layout {
      grid-template-columns: 1fr;
    }
  }
</style>
