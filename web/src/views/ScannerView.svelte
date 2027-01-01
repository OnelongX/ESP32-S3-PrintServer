<script lang="ts">
  import { onMount } from 'svelte';
  import { displayError, scanError, scanPhase, targetError } from '../lib/zh';
  import ScanLine from '@lucide/svelte/icons/scan-line';
  import CircleStop from '@lucide/svelte/icons/circle-stop';
  import Printer from '@lucide/svelte/icons/printer';
  import Download from '@lucide/svelte/icons/download';
  import Layers from '@lucide/svelte/icons/layers';
  import FileDown from '@lucide/svelte/icons/file-down';
import FileText from '@lucide/svelte/icons/file-text';
  import Plus from '@lucide/svelte/icons/plus';
  import Trash2 from '@lucide/svelte/icons/trash-2';
  import LoaderCircle from '@lucide/svelte/icons/loader-circle';
  import PlugZap from '@lucide/svelte/icons/plug-zap';
  import { device } from '../lib/device.svelte';
  import {
    fetchScanTargetConfig,
    saveScanTargetConfig,
    testScanTargetConnection,
    validateNetScanTarget,
  } from '../lib/target';
  import { download, files, formatSize, thumbUrl, type StoredFile } from '../lib/files.svelte';
  import { addFilesToWork, exportPdf, pageItems } from '../lib/process.svelte';
  import {
    cancelScan,
    retryScan,
    scanUrl,
    scanProgress,
    scanUi,
    sourceLabel,
    startKept,
    startStream,
    whenSaved,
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
  let gray = $state<boolean>(saved.gray ?? false);
  let clean = $state<boolean>(saved.clean ?? false);
  let adf = $state<boolean>(saved.adf ?? false);
  let scanFormat = $state<'jpg' | 'pdf'>(saved.format === 'pdf' ? 'pdf' : 'jpg');
  let starting = $state(false);
  let canceling = $state(false);
  let batch = $state<StoredFile[]>([]);
  let merging = $state(false);

  let formMode = $state<'usb' | 'net'>('usb');
  let formHost = $state('');
  let formPort = $state(80);
  let formRoot = $state('/eSCL');
  let dirty = $state(false);
  let savingTarget = $state(false);
  let probingTarget = $state(false);
  let targetHint = $state<{ tone: 'ok' | 'err' | ''; text: string } | null>(null);

  onMount(() => {
    void fetchScanTargetConfig()
      .then((cfg) => {
        device.scan_target = cfg;
        if (!dirty) {
          formMode = cfg.mode;
          formHost = cfg.host;
          formPort = cfg.port || 80;
          formRoot = cfg.root || '/eSCL';
        }
      })
      .catch(() => {});
  });

  $effect(() => {
    const stTgt = device.scan_target;
    if (stTgt && !dirty) {
      formMode = stTgt.mode;
      formHost = stTgt.host;
      formPort = stTgt.port || 80;
      formRoot = stTgt.root || '/eSCL';
    }
  });

  $effect(() => {
    try {
      localStorage.setItem('scanSettings.v2', JSON.stringify({ paper, dpi, gray, clean, adf, format: scanFormat }));
    } catch {
      /* private mode */
    }
  });

  const st = $derived(device.scan);
  const stTgt = $derived(device.scan_target);
  const scanMode = $derived<'usb' | 'net'>(stTgt?.mode ?? 'usb');
  const hpEscl = $derived(scanMode === 'usb' && !!st?.hpEscl);
  const scanDpi = $derived(hpEscl && dpi === 150 ? 300 : dpi);
  const printMode = $derived<'usb' | 'net'>(device.target?.mode ?? 'usb');
  const waiting = $derived(st?.state === 'waiting');
  const scanning = $derived(st?.state === 'scanning' || scanUi.streaming);
  const progress = $derived(scanProgress(st));
  const recent = $derived(files.list.filter((f) => f.source === 'scan').slice(0, 8));
  const aspect = $derived(paper === 'card' ? 2400 / 1700 : paper === 'letter' ? 8.5 / 11 : 210 / 297);
  const activeQueue = $derived(device.printer?.jobs.find((j) => j.id === device.printer?.active)?.queue ?? 0);
  const sameUsbBusy = $derived(scanMode === 'usb' && device.printer?.state === 'processing' &&
    (activeQueue === 1 || (activeQueue === 0 && printMode === 'usb')));

  const statusText = $derived.by(() => {
    if (!st) return '';
    if (waiting) return '扫描已排队，打印结束后自动开始';
    if (scanning) {
      const who = st.source && st.source !== 'web' && st.source !== 'stream' ? ` · 由${sourceLabel(st.source)}启动` : '';
      if (!st.lines) {
        if (scanUi.received || st.bytes) return `正在接收图像 · ${formatSize(scanUi.received || st.bytes)}${who}`;
        return `正在等待扫描仪${who}`;
      }
      return `正在扫描 ${Math.round(progress * 100)}% · ${formatSize(scanUi.received || st.bytes)}${who}`;
    }
    if (st.state === 'failed' && st.phase === 'hp_webscan')
      return 'HP 扫描仪暂不可用。请确认没有其他扫描任务，并在打印机管理页启用 WebScan（网页扫描）。';
    if (st.state === 'failed') return `扫描失败：${scanError(st.error)}`;
    if (st.state === 'canceled') return '已取消';
    if (st.state === 'done') return `扫描完成：${st.width} × ${st.height} 像素 · ${st.dpi} dpi · ${Math.round(st.elapsed)} 秒`;
    return '';
  });

  function pickScanMode(mode: 'usb' | 'net') {
    formMode = mode;
    dirty = true;
    targetHint = null;
  }

  function formatTargetError(e: unknown, fallback: string): string {
    const raw = e instanceof Error ? e.message : '';
    const fb = displayError(e, fallback);
    return raw ? targetError(raw, fb) || fb : fb;
  }

  async function probeNetScan() {
    const port = Number(formPort) || 0;
    const err = validateNetScanTarget(formHost, port, formRoot);
    if (err) {
      targetHint = { tone: 'err', text: err };
      return toast(err, 'error');
    }
    probingTarget = true;
    targetHint = { tone: '', text: `正在探测 ${formHost.trim()}:${port}${formRoot.trim() || '/eSCL'} …` };
    try {
      const res = await testScanTargetConnection(formHost.trim(), port, formRoot.trim() || '/eSCL');
      if (res.ok) {
        const mdl = res.model ? ` · ${res.model}` : '';
        targetHint = { tone: 'ok', text: `eSCL 连通正常（${res.host}:${res.port}${res.root}${mdl}），请点击「保存并生效」` };
        toast(`已识别网络扫描仪：${res.model || `${res.host}:${res.port}`}`, 'ok');
      } else {
        const msg = targetError(res.error || 'connect failed');
        targetHint = { tone: 'err', text: msg };
        toast(msg, 'error');
      }
    } catch (e) {
      const msg = formatTargetError(e, '连接测试失败');
      targetHint = { tone: 'err', text: msg };
      toast(msg, 'error');
    } finally {
      probingTarget = false;
    }
  }

  async function saveScanTarget() {
    const port = Number(formPort) || 0;
    const root = formRoot.trim() || '/eSCL';
    if (formMode === 'net') {
      const err = validateNetScanTarget(formHost, port, root);
      if (err) {
        targetHint = { tone: 'err', text: err };
        return toast(err, 'error');
      }
    }
    savingTarget = true;
    try {
      const saved = await saveScanTargetConfig({
        mode: formMode,
        host: formHost.trim(),
        port: port || 80,
        root,
      });
      device.scan_target = saved;
      dirty = false;
      if (saved.mode === 'usb') {
        targetHint = { tone: 'ok', text: '已切换为 USB 扫描模式' };
        toast('已切换为 USB 扫描（默认）', 'ok');
      } else if (saved.probe === 'ok') {
        const mdl = saved.model ? ` · ${saved.model}` : '';
        targetHint = { tone: 'ok', text: `网络扫描已生效：${saved.host}:${saved.port}${saved.root}${mdl}` };
        toast(`网络扫描已生效（${saved.model || saved.host}）`, 'ok');
      } else {
        const warn = targetError(saved.error || 'connect failed');
        targetHint = { tone: 'err', text: `已保存配置，但当前探测未通：${warn}` };
        toast(`配置已保存，但暂未连上：${warn}`);
      }
    } catch (e) {
      const msg = formatTargetError(e, '保存扫描配置失败');
      targetHint = { tone: 'err', text: msg };
      toast(msg, 'error');
    } finally {
      savingTarget = false;
    }
  }

  async function requestCancel() {
    if (canceling) return;
    canceling = true;
    try {
      const wasWaiting = waiting;
      await cancelScan();
      if (!wasWaiting) toast('已发送取消请求，请等待扫描停止。');
    } catch (e) {
      toast(`取消扫描未获确认：${displayError(e, '请检查连接和扫描状态后重试')}`, 'error');
    } finally {
      canceling = false;
    }
  }

  async function runScan(): Promise<StoredFile | null> {
    starting = true;
    const opts = { gray, clean: !hpEscl && clean, adf: scanMode === 'net' && adf };
    try {
      if (scanDpi >= 600) {
        const p = startStream(paper, scanDpi, opts);
        starting = false;
        return await p;
      } else {
        const id = await startKept(paper, scanDpi, opts);
        starting = false;
        return id ? await whenSaved(id) : null;
      }
    } catch (e) {
      toast(displayError(e, '无法启动扫描'), 'error');
      return null;
    } finally {
      starting = false;
    }
  }

  async function prepareOutput(f: StoredFile): Promise<StoredFile> {
    if (scanFormat !== 'pdf') return f;
    const pdf = await exportPdf(
      pageItems([f]),
      { paper: paper === 'card' ? defaultPaper() : paper, dpi: dpi >= 300 ? 300 : 200, fallback: defaultPaper() },
      () => {},
    );
    toast('扫描件已同时保存为 PDF', 'ok');
    return pdf;
  }

  async function scan() {
    const f = await runScan();
    if (f) {
      try { await prepareOutput(f); } catch (e) { toast(`生成 PDF 失败：${displayError(e, '仍可下载 JPG')}`, 'error'); }
    }
  }

  function addToBatch(f: StoredFile) {
    if (!batch.some((x) => x.id === f.id)) batch = [...batch, f];
  }

  async function scanNext() {
    if (scanUi.lastFile) addToBatch(scanUi.lastFile);
    const next = await runScan();
    if (next) {
      addToBatch(next);
      try { await prepareOutput(next); } catch (e) { toast(`生成 PDF 失败：${displayError(e, '仍可下载 JPG')}`, 'error'); }
    }
  }

  async function downloadScan(f: StoredFile) {
    try {
      const deliver = scanFormat === 'pdf' ? await prepareOutput(f) : f;
      download(deliver.blob, deliver.name);
    } catch (e) {
      toast(`生成 PDF 失败：${displayError(e, '仍可下载 JPG')}`, 'error');
    }
  }

  async function mergeBatchPdf() {
    if (!batch.length || merging) return;
    merging = true;
    try {
      const targetPaper = paper === 'card' ? defaultPaper() : paper;
      const out = await exportPdf(
        pageItems(batch),
        { paper: targetPaper, dpi: dpi >= 300 ? 300 : 200, fallback: defaultPaper() },
        () => {},
      );
      toast(`已合并 ${batch.length} 页为「${out.name}」`, 'ok', [
        { label: '打印', run: () => openPrint(out) },
        { label: '下载', run: () => download(out.blob, out.name) },
        { label: '查看', run: () => openViewer(out) },
      ]);
      batch = [];
    } catch (e) {
      toast(`合并 PDF 失败：${displayError(e, '请重试')}`, 'error');
    } finally {
      merging = false;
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
        {#each (hpEscl ? [300, 600] : [150, 300, 600]) as d}
          <button class:on={scanDpi === d} onclick={() => (dpi = d)} disabled={scanning}>{d} dpi</button>
        {/each}
      </div>
      <p class="muted small">
        {#if scanDpi === 150}快速扫描，适合在屏幕上阅读。{:else if scanDpi === 300}适合文档和复印。{:else}适合照片，耗时较长。只有当前浏览器接收，请保持此页面打开。{/if}
      </p>
    </div>
    <div class="field">
      <span class="label">色彩</span>
      <div class="seg">
        <button class:on={!gray} onclick={() => (gray = false)} disabled={scanning}>彩色</button>
        <button class:on={gray} onclick={() => (gray = true)} disabled={scanning}>黑白</button>
      </div>
      {#if gray}
        <p class="muted small">单通道灰度 JPEG，体积更小、传输更快。</p>
      {/if}
    </div>
    <div class="field">
      <span class="label">保存格式</span>
      <div class="seg">
        <button class:on={scanFormat === 'jpg'} onclick={() => (scanFormat = 'jpg')} disabled={scanning}><FileDown size={16} /> JPG 图片</button>
        <button class:on={scanFormat === 'pdf'} onclick={() => (scanFormat = 'pdf')} disabled={scanning}><FileText size={16} /> PDF 文档</button>
      </div>
      <p class="muted small">设备先接收 JPEG。选择 PDF 时，网页会在本地把扫描页封装成 A4 PDF，原始 JPG 仍会保存在文件库中。</p>
    </div>
    {#if hpEscl}
      <p class="muted small">HP 平板扫描 · 直接接收 JPEG。请在打印机管理页启用 WebScan（网页扫描）。</p>
    {:else}
    <div class="field">
      <span class="label">原稿增强</span>
      <div class="seg">
        <button class:on={!clean} onclick={() => (clean = false)} disabled={scanning}>原样</button>
        <button class:on={clean} onclick={() => (clean = true)} disabled={scanning}>文档白底</button>
      </div>
      {#if clean}
        <p class="muted small">
          {scanMode === 'net'
            ? '网络扫描直接接收扫描仪输出 JPEG（仅 USB 扫描执行本地文档提白）。'
            : '自动提白灰底并加深文字，保留红章与签名色彩。'}
        </p>
      {/if}
    </div>
    {/if}
    {#if scanMode === 'net'}
      <div class="field">
        <span class="label">进纸方式</span>
        <div class="seg">
          <button class:on={!adf} onclick={() => (adf = false)} disabled={scanning}>平板玻璃</button>
          <button class:on={adf} onclick={() => (adf = true)} disabled={scanning}>ADF 自动进纸</button>
        </div>
        <p class="muted small">ADF 由网络扫描仪执行。当前设备会把 eSCL 的 InputSource 设置为 Feeder。</p>
      </div>
    {/if}
    <div class="go">
      {#if scanning || waiting}
        <button class="btn big danger" onclick={requestCancel} disabled={canceling}><CircleStop size={18} /> {canceling ? '正在请求取消…' : waiting ? '取消等待' : '取消扫描'}</button>
      {:else}
        <button
          class="btn primary big"
          onclick={scan}
          disabled={starting || !device.online || !st?.scanner || (scanMode === 'usb' && st.reconnect_usb)}
        >
          {#if starting}<LoaderCircle size={18} class="spin" />{:else}<ScanLine size={18} />{/if} 开始扫描
        </button>
      {/if}
    </div>
    {#if st?.phase && (scanning || st.state === 'failed' || st.state === 'canceled')}
      <p class="muted small">扫描阶段：{scanPhase(st.phase)}{scanMode === 'usb' && st.usb_ep ? ` · USB 0x${st.usb_ep.toString(16).padStart(2, '0')}` : ''}</p>
    {/if}
    {#if scanMode === 'net'}
      {#if stTgt?.probe === 'failed'}
        <p class="warn small">网络扫描探测未通（{stTgt.host}:{stTgt.port}），仍可重试或检查下方连接配置。</p>
      {:else if !st?.scanner}
        <p class="err small">尚未配置可用的网络扫描仪，请在下方填写 IP 并保存。</p>
      {/if}
    {:else if st?.reconnect_usb}
      <p class="err small">USB 传输未完成。请拔插扫描仪/打印机的 USB 线，再开始下一次作业。</p>
    {:else if device.loaded && !st?.scanner}
      <p class="err small">未检测到 USB 扫描接口，请检查连接；若使用网络一体机，可在下方切换为「网络扫描」。</p>
    {:else if sameUsbBusy && !scanning}
      <p class="muted small">同一台 USB 设备正在打印。现在可以提交扫描，设备空闲后会自动开始。</p>
    {/if}
    {#if st?.button}
      <p class="muted small hint">
        短按设备上的扫描按键也可扫描（{st.button.paper === 'letter' ? '美式信纸' : 'A4'}，{st.button.dpi} dpi）。
        已打开的工作台会接收扫描件。
      </p>
    {/if}
  </section>

  <section class="card preview-card">
    <h2>扫描预览</h2>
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
      {#if scanUi.error && scanUi.retryId && st?.state === 'done' && st.last_id === scanUi.retryId && !scanning}
        {@const id = scanUi.retryId}
        <div class="row wrap actions">
          <button class="btn primary" onclick={() => retryScan(id)}>重新接收</button>
          <a class="btn" href={scanUrl(id)} target="_blank" rel="noopener">打开原图</a>
        </div>
      {:else if scanUi.lastFile && !scanning}
        {@const f = scanUi.lastFile}
        <div class="row wrap actions">
          <button class="btn primary" onclick={() => openPrint(f)}><Printer size={17} /> 打印副本</button>
          <button class="btn" onclick={scanNext}><Plus size={17} /> 连扫下一页</button>
          <button
            class="btn"
            onclick={async () => {
              await addFilesToWork([f]);
              toast('已添加到文档处理', 'ok', [{ label: '打开', run: () => go('process') }]);
            }}><Layers size={17} /> 文档处理</button
          >
          <button class="btn ghost" onclick={() => downloadScan(f)}><Download size={17} /> 下载 {scanFormat === 'pdf' ? 'PDF' : 'JPG'}</button>
        </div>
      {/if}
    </div>
  </section>

  <section class="card card-pad target">
    <div class="row wrap">
      <div class="row grow">
        <PlugZap size={18} />
        <h2>扫描仪连接方式</h2>
      </div>
      {#if stTgt}
        <span class="pill {stTgt.mode === 'usb' ? 'ok' : stTgt.probe === 'ok' ? 'ok' : stTgt.probe === 'failed' ? 'warn' : ''}">
          {stTgt.mode === 'usb' ? '当前：USB 扫描' : `当前：网络 eSCL ${stTgt.host}:${stTgt.port}`}
        </span>
      {/if}
    </div>
    <div class="seg target-seg" role="group" aria-label="扫描仪连接方式">
      <button type="button" class:on={formMode === 'usb'} onclick={() => pickScanMode('usb')}>USB 扫描（默认）</button>
      <button type="button" class:on={formMode === 'net'} onclick={() => pickScanMode('net')}>网络扫描（eSCL / AirScan）</button>
    </div>

    {#if formMode === 'net'}
      <div class="target-fields">
        <label class="field">
          <span class="label">扫描仪 IP / 主机名</span>
          <input
            class="input"
            type="text"
            placeholder="例如 192.168.1.50 或 scanner.local"
            bind:value={formHost}
            oninput={() => (dirty = true)}
          />
        </label>
        <label class="field">
          <span class="label">HTTP 端口</span>
          <input
            class="input"
            type="number"
            min="1"
            max="65535"
            bind:value={formPort}
            oninput={() => (dirty = true)}
          />
        </label>
        <label class="field">
          <span class="label">eSCL 路径</span>
          <input
            class="input"
            type="text"
            placeholder="/eSCL"
            bind:value={formRoot}
            oninput={() => (dirty = true)}
          />
        </label>
      </div>
      <div class="row wrap">
        {#if device.target?.host}
          <button
            type="button"
            class="btn ghost"
            onclick={() => {
              formHost = device.target!.host;
              dirty = true;
            }}
          >填入打印机 IP</button>
        {/if}
        <button type="button" class="btn" onclick={probeNetScan} disabled={probingTarget || savingTarget}>
          {probingTarget ? '正在测试…' : '测试连接'}
        </button>
        <button type="button" class="btn primary" onclick={saveScanTarget} disabled={savingTarget || probingTarget}>
          {savingTarget ? '保存中…' : '保存并生效'}
        </button>
      </div>
      <p class="muted small">
        通过标准 Mopria AirScan eSCL 连接局域网一体机或网络扫描仪。选择 ADF 后会请求 Feeder 输入源。HTTPS eSCL 设备请使用 443 端口。
      </p>
    {:else}
      <p class="muted small">默认读取插入开发板 USB OTG 接口的扫描仪；即使当前打印机设为「网络打印」，USB 扫描仍可同时使用。</p>
      {#if dirty || stTgt?.mode === 'net'}
        <div class="row wrap">
          <button type="button" class="btn primary" onclick={saveScanTarget} disabled={savingTarget}>
            {savingTarget ? '保存中…' : '保存并切换为 USB'}
          </button>
        </div>
      {/if}
    {/if}

    {#if targetHint}
      <p class="small {targetHint.tone === 'err' ? 'err' : targetHint.tone === 'ok' ? 'ok-note' : 'muted'}">{targetHint.text}</p>
    {/if}
  </section>

  {#if batch.length}
    <section class="card card-pad batch">
      <div class="row wrap">
        <div class="grow">
          <h2>多页连扫合集（{batch.length} 页）</h2>
          <p class="muted small">依次放置下一张原稿点击「继续扫下一页」，最后一键合并为 PDF。</p>
        </div>
        <div class="row wrap">
          <button class="btn" onclick={scanNext} disabled={scanning || starting}><Plus size={17} /> 继续扫下一页</button>
          <button class="btn primary" onclick={mergeBatchPdf} disabled={merging}>
            {#if merging}<LoaderCircle size={17} class="spin" />{:else}<FileDown size={17} />{/if} 合并为 PDF
          </button>
          <button
            class="btn"
            onclick={async () => {
              await addFilesToWork(batch);
              toast(`已添加 ${batch.length} 页到文档处理`, 'ok', [{ label: '打开', run: () => go('process') }]);
            }}><Layers size={17} /> 送入文档处理</button
          >
          <button class="btn ghost danger" onclick={() => (batch = [])} aria-label="清空合集"><Trash2 size={17} /></button>
        </div>
      </div>
      <div class="strip">
        {#each batch as f, i (f.id)}
          <button class="thumb" onclick={() => openViewer(f)} title={`第 ${i + 1} 页 · ${f.name}`}>
            <img src={thumbUrl(f)} alt={f.name} loading="lazy" />
          </button>
        {/each}
      </div>
    </section>
  {/if}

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
    grid-template-columns: minmax(0,1fr) minmax(290px,36%);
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
  @media(min-width:901px){
    .preview-card{grid-column:1;grid-row:1}
    .settings{grid-column:2;grid-row:1}
  }
  .preview-card h2{justify-self:start}
  .preview-card {
    background:radial-gradient(var(--border) 1px,transparent 1px) 0 0/15px 15px,var(--surface-2);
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
  .recent,
  .batch,
  .target {
    grid-column: 1 / -1;
  }
  .target {
    display: grid;
    gap: 14px;
  }
  .target h2 {
    margin: 0;
  }
  .target-seg {
    justify-self: start;
  }
  .target-fields {
    display: grid;
    grid-template-columns: minmax(180px, 1.4fr) minmax(100px, 0.55fr) minmax(140px, 0.9fr);
    gap: 12px;
  }
  .ok-note {
    color: var(--ok);
  }
  @media (max-width: 900px) {
    .layout {
      grid-template-columns: 1fr;
    }
    .target-fields {
      grid-template-columns: 1fr;
    }
  }
  .batch h2 {
    margin-bottom: 4px;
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
</style>
