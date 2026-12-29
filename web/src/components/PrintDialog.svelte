<script lang="ts">
  import { conversionOffer, cupsMaxSheets, renderCupsPdf, sendCupsPdf } from '../lib/cups';
  import { displayError } from '../lib/zh';
  import { onDestroy, onMount } from 'svelte';
  import { fetchPrintQueues, type PrintQueues } from '../lib/target';
  import Printer from '@lucide/svelte/icons/printer';
  import ChevronLeft from '@lucide/svelte/icons/chevron-left';
  import ChevronRight from '@lucide/svelte/icons/chevron-right';
  import Minus from '@lucide/svelte/icons/minus';
  import Plus from '@lucide/svelte/icons/plus';
  import LoaderCircle from '@lucide/svelte/icons/loader-circle';
  import Modal from './Modal.svelte';
  import { device, inkSummary } from '../lib/device.svelte';
  import { fileSource, type StoredFile } from '../lib/files.svelte';
  import {
    defaultPaper,
    MARGINS,
    PAPERS,
    parseRanges,
    place,
    type Fit,
    type Orientation,
    type PaperId,
  } from '../lib/layout';
  import { renderJob, sendJob, type PrintOptions } from '../lib/print';
  import { analyzePdfFonts, fontWarning, type FontReport } from '../lib/preflight';
  import {
    loadPresets,
    MAX_NAME,
    removePreset,
    sanitizeName,
    storePresets,
    upsertPreset,
    type PrintPreset,
  } from '../lib/print-presets';
  import { whiteCanvas, type Source } from '../lib/source';
  import { toast } from '../lib/ui.svelte';

  let { file, onclose }: { file: StoredFile; onclose: () => void } = $props();

  const saved = (() => {
    try {
      return JSON.parse(localStorage.getItem('printSettings.v2') || '{}');
    } catch {
      return {};
    }
  })();

  let src = $state.raw<Source | null>(null);
  let loadError = $state('');
  let copies = $state(1);
  let range = $state('');
  const initPaper = (): PaperId =>
    saved.paper === 'a4' || saved.paper === 'letter' || saved.paper === 'a3' ? saved.paper : defaultPaper();
  let paper = $state<PaperId>(initPaper());
  let orientation = $state<Orientation>('auto');
  // a scan prints at its real size (a copy); anything else fits the page
  // svelte-ignore state_referenced_locally
  let fit = $state<Fit>(file.source === 'scan' && file.dpi ? 'actual' : 'fit'); // a scan: a 1:1 copy
  let gray = $state<boolean>(saved.gray ?? false);
  let chosenDpi = $state<300 | 600 | null>(null);
  let pageIdx = $state(0);
  let fontReport = $state.raw<FontReport | null>(null);
  let presets = $state<PrintPreset[]>(loadPresets());
  let presetName = $state('');
  let presetDraft = $state('');
  let previewEl: HTMLDivElement;

  type Phase = 'setup' | 'render' | 'send' | 'finish';
  let phase = $state<Phase>('setup');
  let frac = $state(0);
  let detail = $state('');
  let abort: AbortController | null = null;
  let closed = false;
  let queues = $state<PrintQueues | null>(null);
  let queueId = $state(0);
  let loadingQueues = $state(true);
  let queueError = $state('');
  let ticket = $state<string | undefined>();
  let mismatch = $state(false);
  let checkingOffer = $state(true);
  let cupsDpi = $state<300 | 600>(300);
  let cupsReady = $state(false);
  let cupsConsent = $state(false);
  let cupsSending = $state(false);
  const queue = $derived(queues?.queues.find((q) => q.id === queueId));
  const usbDestination = $derived(queueId === 0 ? device.target?.mode !== 'net' : queue?.mode==='usb');
  const cups = $derived(cupsReady && usbDestination && (mismatch || (!queueId && !queues?.queues.some(q => q.mode === 'usb'))));
  const mediaQueue = $derived(queue ?? (!queueId && usbDestination ? queues?.queues.find(q => q.mode === 'usb') : undefined));
  const labelOnly = $derived(!cups && mediaQueue?.papers === 32);
  const caps = $derived(mediaQueue ?? queues);
  const dpi = $derived.by((): 300 | 600 => {
    const preferred = chosenDpi ?? queues?.defaultDpi ?? 600;
    if (caps?.dpi300 === false) return 600;
    if (caps?.dpi600 === false) return 300;
    return preferred;
  });
  onMount(() => {
    const request = new AbortController();
    fetchPrintQueues(request.signal).then((value) => {
      if (!closed) queues = value;
    }).catch((e) => {
      if (!closed) queueError = displayError(e, '无法读取打印机列表');
    }).finally(() => {
      if (!closed) loadingQueues = false;
    });
    let pending = false;
    const checkCups = async () => {
      if (pending || closed || phase !== 'setup') return;
      pending = true;
      try {
        const offer = await conversionOffer(AbortSignal.any([request.signal, AbortSignal.timeout(2500)]));
        if (closed || phase !== 'setup') return;
        const changed = offer.ticket !== ticket || (offer.reason === 'mismatch' && !mismatch);
        if (changed || !offer.ready) cupsConsent = false;
        ticket = offer.ticket;
        if (offer.reason === 'mismatch') mismatch = true;
        cupsReady = offer.ready && (!mismatch || offer.reason === 'mismatch');
      } catch {
        if (!closed && phase === 'setup') cupsReady = cupsConsent = false;
      } finally { pending = false; checkingOffer = false; }
    };
    void checkCups();
    const timer = setInterval(checkCups, 3000);
    return () => { request.abort(); clearInterval(timer); };
  });

  $effect(() => {
    if (cups) paper = 'a4';
    else cupsConsent = false;
  });

  $effect(() => {
    if (labelOnly) {
      gray = true;
      paper = 'label100';
      return;
    }
    if (paper === 'label100') paper = 'a4';
    if (cups || !queue) return;
    if (!queue.color) gray = true;
    const paperBit = paper === 'a4' ? 1 : paper === 'letter' ? 2 : 16;
    if (!(queue.papers & paperBit)) paper = queue.papers & 1 ? 'a4' : queue.papers & 2 ? 'letter' : 'a3';
  });

  // svelte-ignore state_referenced_locally
  fileSource(file).then(
    async (s) => {
      if (closed) return;
      s.pin?.();
      src = s;
      if (s.kind === 'pdf') {
        try {
          const report = analyzePdfFonts(new Uint8Array(await file.blob.arrayBuffer()));
          if (!closed) fontReport = report;
        } catch {
          /* a preflight failure must never block printing */
        }
      }
    },
    (e) => {
      if (!closed) loadError = displayError(e, '无法读取文件');
    },
  );

  const count = $derived(src?.pages.length ?? file.pages ?? 1);
  const selected = $derived(parseRanges(range, count));
  const p = $derived(device.printer);
  const blocker = $derived.by(() => {
    if (!device.online) return '无法连接设备。';
    if (loadingQueues) return '正在读取打印机列表…';
    if (queueError) return queueError;
    if (!cups && caps?.dpi300 === false && caps.dpi600 === false) return '当前打印机不支持网页打印的 300 或 600 dpi。';
    if (!Number.isInteger(copies) || copies < 1 || copies > 99) return '请输入有效份数。';
    if (p?.active) return '设备正在处理其他打印作业。';
    if (usbDestination && checkingOffer) return '正在确认驱动…';
    if (usbDestination && mismatch && !cups) return '为避免使用错误驱动，暂停提交。请重新确认打印机。';
    if (queueId && !queue) return '所选打印机不再可用。';
    if (queueId && !cups) {
      if (queue?.mode === 'usb' && device.scan?.reconnect_usb) return '请拔插打印机的 USB 线后重试。';
      return '';
    }
    if (cups) {
      if (!cupsConsent) return '请确认本次作业可以在线转换。';
      if ((selected?.length ?? 0) * copies > cupsMaxSheets) return '在线转换每次最多 8 页（含份数）。';
      return '';
    }
    if (!p?.connected) return queues?.queues.length ? '默认打印机不可用，请选择其他目标。' : '设备未连接打印机。';
    if (device.target?.mode !== 'net' && device.scan?.reconnect_usb) return '请拔插打印机的 USB 线后重试。';
    if (device.target?.mode === 'net' && p.state === 'processing') return '默认打印机正在处理其他作业。';
    return '';
  });

  $effect(() => {
    try {
      localStorage.setItem('printSettings.v2', JSON.stringify({ paper, gray }));
    } catch {
      /* private mode */
    }
  });

  $effect(() => {
    if (pageIdx >= count) pageIdx = Math.max(0, count - 1);
  });

  // preview of the sheet
  let previewToken = 0;
  $effect(() => {
    const s = src;
    const opts = { paper, fit, orientation, pageIdx, gray };
    if (!s || !previewEl) return;
    const token = ++previewToken;
    loadError = '';
    const P = PAPERS[opts.paper];
    const box = previewEl.getBoundingClientRect();
    const scale = Math.min((box.width || 300) / P.w, (box.height || 420) / P.h) * Math.min(2, devicePixelRatio || 1);
    const ps = s.pages[opts.pageIdx];
    const pl = place(ps.w, ps.h, opts.paper, opts.fit, opts.orientation);
    const c = whiteCanvas(P.w * scale, P.h * scale);
    s.draw(c, opts.pageIdx, pl.rot, pl.scale * scale, pl.x * scale, pl.y * scale).then(() => {
      if (token !== previewToken || closed) return;
      if (opts.gray) {
        const ctx = c.getContext('2d')!;
        ctx.globalCompositeOperation = 'saturation';
        ctx.fillStyle = '#000';
        ctx.fillRect(0, 0, c.width, c.height);
      }
      c.className = 'sheet';
      previewEl.querySelector('canvas')?.remove();
      previewEl.prepend(c);
    }).catch((e) => {
      if (token === previewToken && !closed) {
        previewEl.querySelector('canvas')?.remove();
        loadError = displayError(e, '无法生成打印预览');
      }
    });
  });

  async function print() {
    if (!src || !selected?.length || blocker) return;
    const destination = queueId;
    cupsSending = cups;
    const selectedQueue = queue;
    const o: PrintOptions = { paper, fit, orientation, pages: selected, copies, gray, dpi: cupsSending ? cupsDpi : dpi };
    abort = new AbortController();
    const signal = abort.signal;
    const sheets = selected.length * copies;
    const name = file.name;
    try {
      phase = 'render';
      const doc = await (cupsSending ? renderCupsPdf : renderJob)(
        src,
        o,
        (done, total) => {
          frac = done / total;
          detail = `正在准备第 ${Math.min(total, Math.floor(done) + 1)} / ${total} 页`;
        },
        signal,
      );
      phase = 'send';
      frac = 0;
      detail = selectedQueue ? `正在发送给「${selectedQueue.name}」` : '正在发送给打印机';
      if (cupsSending) {
        detail = '后台正在转换，随后等待 USB 打印队列';
        await sendCupsPdf(doc, signal, ticket);
        toast(`「${name}」已发送至 USB 打印机，请确认出纸。`, 'ok');
        if (!closed) onclose();
        return;
      }
      const outcome = await sendJob(
        doc,
        name,
        (f) => {
          frac = f;
          if (f >= 1) {
            phase = 'finish';
            detail = '已发送，等待设备处理完成';
          }
        },
        signal,
        destination,
      );
      if (outcome === 'completed') {
        const network = selectedQueue?.mode === 'net' || (!destination && device.target?.mode === 'net');
        toast(network ? `「${name}」已发送 ${sheets} 页，请在打印机上确认出纸。` : `「${name}」已打印 ${sheets} 页`, 'ok');
      }
      else if (outcome === 'canceled') toast('打印已取消；已出纸的页面不会撤回。');
      else toast('已发送作业，未确认是否完成。请查看「任务记录」，不要重复提交。');
      if (!closed) onclose();
    } catch (e) {
      if ((e as Error).name === 'AbortError') {
        toast(phase === 'render' ? '已取消，未提交打印作业。' : cupsSending ? '已停止等待，请先确认是否出纸，避免重复打印。' : '已停止发送，请在「最近的打印作业」确认设备端结果。');
      } else {
        toast(`打印失败：${displayError(e, '请检查打印机')}`, 'error', [], 9000);
      }
      phase = 'setup';
    } finally {
      abort = null;
      cupsSending = false;
    }
  }

  function close() {
    // a job being sent goes on in the background
    closed = true;
    if (phase === 'render') abort?.abort();
    onclose();
  }

  onDestroy(() => {
    closed = true;
    src?.unpin?.();
  });

  function applyPreset(name: string) {
    const p = presets.find((x) => x.name === name);
    if (!p) return;
    paper = labelOnly ? 'label100' : p.paper;
    fit = p.fit;
    orientation = p.orientation;
    gray = labelOnly || p.gray;
    chosenDpi = p.dpi;
  }

  function savePreset() {
    const name = sanitizeName(presetDraft);
    if (!name) return;
    presets = upsertPreset(presets, { name, paper, fit, orientation, gray, dpi });
    storePresets(presets);
    presetName = name;
    presetDraft = '';
    toast(`已保存预设「${name}」`, 'ok');
  }

  function deletePreset() {
    if (!presetName) return;
    presets = removePreset(presets, presetName);
    storePresets(presets);
    presetName = '';
  }

  const fontWarningText = $derived(fontWarning(fontReport));

  const marginStyle = $derived.by(() => {
    const P = PAPERS[paper];
    return `left:${(MARGINS.left / P.w) * 100}%;right:${(MARGINS.right / P.w) * 100}%;top:${(MARGINS.top / P.h) * 100}%;bottom:${(MARGINS.bottom / P.h) * 100}%`;
  });
</script>

<Modal title="打印：{file.name}" onclose={close} wide>
  <div class="layout">
    <div class="left">
      <div class="preview" bind:this={previewEl} style:aspect-ratio={`${PAPERS[paper].w} / ${PAPERS[paper].h}`}>
        <div class="margins" style={marginStyle}></div>
        {#if !src && !loadError}<div class="loading"><LoaderCircle class="spin" /></div>{/if}
        {#if loadError}<div class="loading err">{loadError}</div>{/if}
      </div>
      {#if count > 1}
        <div class="pager row">
          <button class="icon-btn" onclick={() => pageIdx--} disabled={pageIdx === 0} aria-label="上一页"><ChevronLeft /></button>
          <span class="small muted">第 {pageIdx + 1} 页，共 {count} 页</span>
          <button class="icon-btn" onclick={() => pageIdx++} disabled={pageIdx >= count - 1} aria-label="下一页"><ChevronRight /></button>
        </div>
      {/if}
      {#if fontWarningText}
        <p class="warn small">{fontWarningText}</p>
      {/if}
      <p class="small muted center">虚线框内是打印机可打印的区域。</p>
    </div>

    <div class="opts">
      {#if phase !== 'setup'}
        <div class="progress card card-pad">
          <div class="row"><LoaderCircle size={18} class="spin" /><b>{detail}</b></div>
          <div class="bar"><div style:width={`${Math.max(2, frac * 100)}%`}></div></div>
          <p class="small muted">
            {#if phase === 'render'}
              浏览器正在准备页面，完成后会发送给打印机。
            {:else if cupsSending}
              服务器转换后才会发送给打印机；转换成功不代表已出纸。
            {:else}
              打印机边接收边打印。可关闭此窗口，在「文件打印」查看进度。
            {/if}
          </p>
          <button class="btn danger" onclick={() => abort?.abort()}>取消</button>
        </div>
      {/if}
      <fieldset disabled={phase !== 'setup'}>
        {#if queues?.queues.length}
          <label class="field">
            <span class="label">目标打印机</span>
            <select class="input" bind:value={queueId}>
              <option value={0}>默认打印机{p?.name ? ` · ${p.name}` : ''}</option>
              {#each queues.queues as q (q.id)}
                <option value={q.id}>{q.name} · {q.mode === 'usb' ? 'USB' : `${q.host}:${q.port}`}</option>
              {/each}
            </select>
          </label>
        {/if}
        {#if cups}
          <label class="field small">
            <span><input type="checkbox" bind:checked={cupsConsent} /> 允许本次作业的页面通过加密连接在服务器临时转换</span>
            <span class="muted">{mismatch ? '本地驱动不匹配或已确认打印异常。' : '本地未匹配，已找到在线驱动。'}仅发送所选页面，不上传原文件或文件名。仅支持 A4。</span>
          </label>
        {/if}
        <div class="field">
          <span class="label">打印预设</span>
          <div class="row">
            <select class="input" bind:value={presetName} aria-label="打印预设">
              <option value="">选择预设…</option>
              {#each presets as pr (pr.name)}<option value={pr.name}>{pr.name}</option>{/each}
            </select>
            <button class="btn" onclick={() => applyPreset(presetName)} disabled={!presetName}>应用</button>
            {#if presetName}<button class="btn danger" onclick={deletePreset}>删除</button>{/if}
          </div>
          <div class="row">
            <input class="input" placeholder="新预设名称" maxlength={MAX_NAME} bind:value={presetDraft} />
            <button class="btn" onclick={savePreset} disabled={!presetDraft.trim()}>保存当前设置</button>
          </div>
          <span class="small muted">保存纸张、缩放、方向、色彩和质量的组合；份数不保存。</span>
        </div>
        <div class="field">
          <span class="label">份数</span>
          <div class="stepper">
            <button class="icon-btn" onclick={() => (copies = Math.max(1, copies - 1))} aria-label="减少份数"><Minus size={16} /></button>
            <input class="input" type="number" min="1" max="99" bind:value={copies} aria-label="份数" />
            <button class="icon-btn" onclick={() => (copies = Math.min(99, copies + 1))} aria-label="增加份数"><Plus size={16} /></button>
          </div>
        </div>
        {#if count > 1}
          <div class="field">
            <span class="label">页码范围</span>
            <input class="input" placeholder="留空打印全部 {count} 页，或输入 1-3, 5" bind:value={range} />
            {#if !selected}<span class="err small">请输入 1 至 {count} 页内的范围，例如 1-3, 5</span>{/if}
          </div>
        {/if}
        <div class="field">
          <span class="label">纸张</span>
          <div class="seg">
            {#if labelOnly}
              <button class="on" disabled>标签 100 × 150 mm</button>
            {:else}
            <button class:on={paper === 'a4'} disabled={!!queue && !(queue.papers & 1)} onclick={() => (paper = 'a4')}>A4</button>
            <button class:on={paper === 'letter'} disabled={cups || (!!queue && !(queue.papers & 2))} onclick={() => (paper = 'letter')}>美式信纸</button>
            <button class:on={paper === 'a3'} disabled={!!queue && !(queue.papers & 16)} onclick={() => (paper = 'a3')}>A3</button>
            {/if}
          </div>
        </div>
        <div class="field">
          <span class="label">缩放</span>
          <div class="seg">
            <button class:on={fit === 'fit'} onclick={() => (fit = 'fit')}>适合页面</button>
            <button class:on={fit === 'fill'} onclick={() => (fit = 'fill')}>填满页面</button>
            <button class:on={fit === 'actual'} onclick={() => (fit = 'actual')}>原始尺寸</button>
          </div>
        </div>
        <div class="field">
          <span class="label">方向</span>
          <div class="seg">
            <button class:on={orientation === 'auto'} onclick={() => (orientation = 'auto')}>自动</button>
            <button class:on={orientation === 'portrait'} onclick={() => (orientation = 'portrait')}>纵向</button>
            <button class:on={orientation === 'landscape'} onclick={() => (orientation = 'landscape')}>横向</button>
          </div>
        </div>
        <div class="field">
          <span class="label">色彩</span>
          <div class="seg">
            <button class:on={!gray} disabled={labelOnly || (!!queue && !queue.color)} onclick={() => (gray = false)}>彩色</button>
            <button class:on={gray} onclick={() => (gray = true)}>黑白</button>
          </div>
        </div>
        {#if cups}
        <div class="field">
          <span class="label">在线转换画质</span>
          <div class="seg">
            <button class:on={cupsDpi === 300} aria-pressed={cupsDpi === 300} onclick={() => (cupsDpi = 300)}>高清 · 300 dpi</button>
            <button class:on={cupsDpi === 600} aria-pressed={cupsDpi === 600} onclick={() => (cupsDpi = 600)}>小字 · 600 dpi</button>
          </div>
          <span class="small muted">仅控制上传页面的精度，实际输出取决于驱动。限 30 MiB，照片建议选 300 dpi。</span>
        </div>
        {:else}
        <div class="field">
          <span class="label">打印质量</span>
          <div class="seg">
            <button class:on={dpi === 600} aria-pressed={dpi === 600} disabled={loadingQueues || caps?.dpi600 === false} onclick={() => (chosenDpi = 600)}>标准 · 600 dpi</button>
            <button class:on={dpi === 300} aria-pressed={dpi === 300} disabled={loadingQueues || caps?.dpi300 === false} onclick={() => (chosenDpi = 300)}>快速 · 300 dpi</button>
          </div>
          <span class="small muted">本次选择仅对当前作业生效。可在设备设置中修改默认打印质量。</span>
        </div>
        {/if}
      </fieldset>
    </div>
  </div>

  {#snippet footer()}
    <div class="grow small">
      {#if blocker}
        <span class="err">{blocker}</span>
      {:else}
        <span class="muted">{p?.name} · {inkSummary(p)}</span>
      {/if}
    </div>
    <button class="btn" onclick={close}>{phase === 'setup' ? '取消' : '隐藏'}</button>
    <button class="btn primary" onclick={print} disabled={!src || !!loadError || !selected?.length || !!blocker || phase !== 'setup'}>
      <Printer size={17} /> {cups ? '在线转换并打印' : '打印'} {selected && selected.length * copies > 1 ? `${selected.length * copies} 页` : ''}
    </button>
  {/snippet}
</Modal>

<style>
  .layout {
    display: grid;
    grid-template-columns: 1.1fr 1fr;
    gap: 24px;
    padding: 20px;
  }
  .left {
    display: grid;
    gap: 10px;
    align-content: start;
    justify-items: center;
    background:radial-gradient(var(--border) 1px,transparent 1px) 0 0/15px 15px,var(--surface-2);
    border-radius: var(--radius);
    padding: 22px;
  }
  .preview {
    position: relative;
    width: 100%;
    max-width: 380px;
    max-height: 62vh;
    background: var(--paper);
    box-shadow: var(--shadow);
  }
  .preview :global(canvas.sheet) {
    display: block;
    width: 100%;
    height: 100%;
  }
  .margins {
    position: absolute;
    border: 1px dashed rgba(63, 86, 224, 0.55);
    pointer-events: none;
  }
  .loading {
    position: absolute;
    inset: 0;
    display: grid;
    place-items: center;
    color: #888;
    padding: 20px;
    text-align: center;
  }
  .pager {
    justify-content: center;
  }
  .center {
    text-align: center;
  }
  .opts {
    display: grid;
    gap: 16px;
    align-content: start;
  }
  fieldset {
    border: 0;
    margin: 0;
    padding: 0;
    display: grid;
    gap: 16px;
    min-width: 0;
  }
  fieldset:disabled {
    opacity: 0.55;
  }
  .stepper {
    display: flex;
    align-items: center;
    gap: 4px;
  }
  .stepper .input {
    width: 70px;
    text-align: center;
  }
  .progress {
    display: grid;
    gap: 10px;
    border-color: var(--accent);
  }
  .progress .btn {
    justify-self: start;
  }
  .warn {
    color: #7a4b00;
    background: #fff6e0;
    border: 1px solid #f0d48a;
    border-radius: 8px;
    padding: 8px 10px;
    max-width: 380px;
  }
  @media (max-width: 760px) {
    .layout {
      grid-template-columns: 1fr;
      padding: 14px;
      gap: 16px;
    }
    .left {
      padding: 14px;
    }
    .preview {
      max-width: 240px;
    }
  }
</style>
