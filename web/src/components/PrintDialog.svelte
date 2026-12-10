<script lang="ts">
  import { usbIpExclusive } from '../lib/usbip';
  import { fetchCupsOffer, cupsMaxSheets, renderCupsPdf, sendCupsPdf, type CupsOffer } from '../lib/cups';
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
  let paper = $state<PaperId>(saved.paper || defaultPaper());
  let orientation = $state<Orientation>('auto');
  // a scan prints at its real size (a copy); anything else fits the page
  // svelte-ignore state_referenced_locally
  let fit = $state<Fit>(file.source === 'scan' && file.dpi ? 'actual' : 'fit'); // a scan: a 1:1 copy
  let gray = $state<boolean>(saved.gray ?? false);
  let dpi = $state<300 | 600>(saved.dpi || 600);
  let pageIdx = $state(0);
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
  let cupsOffer = $state<CupsOffer | null>(null);
  let cupsConsent = $state('');
  let cupsSending = $state(false);
  let cupsChecked = $state(false);
  // If an offer disappears, do not silently fall through to a known wrong driver.
  let sawMismatch = $state(false);
  const queue = $derived(queues?.queues.find((q) => q.id === queueId));
  const usbSelected = $derived(queueId ? queue?.mode === 'usb' : device.target?.mode !== 'net');
  const cups = $derived(usbSelected && device.target?.mode !== 'net' ? cupsOffer : null);
  const consentKey = $derived(cups ? `${queueId}:${cups.ticket ?? 'legacy'}` : '');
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
        const offer = await fetchCupsOffer(AbortSignal.any([request.signal, AbortSignal.timeout(2500)]));
        if (!closed && phase === 'setup') {
          cupsOffer = offer;
          if (offer?.reason === 'mismatch') sawMismatch = true;
        }
      } catch { if (!closed && phase === 'setup') cupsOffer = null; }
      finally { if (!closed) cupsChecked = true; pending = false; }
    };
    void checkCups();
    const timer = setInterval(checkCups, 3000);
    return () => { request.abort(); clearInterval(timer); };
  });

  $effect(() => {
    if (cups) paper = 'a4';
    if (cupsConsent !== consentKey) cupsConsent = '';
  });

  $effect(() => {
    if (!queue || cups) return;
    if (!queue.color) gray = true;
    if (!(queue.papers & (paper === 'a4' ? 1 : 2))) paper = queue.papers & 1 ? 'a4' : 'letter';
    if (!(dpi === 300 ? queue.dpi300 : queue.dpi600)) dpi = queue.dpi600 ? 600 : 300;
  });

  // svelte-ignore state_referenced_locally
  fileSource(file).then(
    (s) => {
      if (closed) return;
      s.pin?.();
      src = s;
    },
    (e) => {
      if (!closed) loadError = displayError(e, '无法读取文件');
    },
  );

  const count = $derived(src?.pages.length ?? file.pages ?? 1);
  const selected = $derived(parseRanges(range, count));
  const p = $derived(device.printer);
  const blocker = $derived.by(() => {
    if (!device.online) return '无法连接打印桥。';
    if (loadingQueues) return '正在读取打印机列表…';
    if (queueError) return queueError;
    if (!Number.isInteger(copies) || copies < 1 || copies > 99) return '请输入有效份数。';
    if (p?.active) return '打印桥正在处理其他打印作业。';
    if (queueId && !queue) return '所选打印机不再可用。';
    if (usbSelected && usbIpExclusive(device.usbip))
      return 'USB 已由虚拟 USB 独占，请在挂载的电脑上打印，或选择独立的网络打印机。';
    if (usbSelected && device.scan?.reconnect_usb) return '请拔插打印机的 USB 线后重试。';
    if (usbSelected && !cupsChecked) return '正在检查可用驱动…';
    if (cups) {
      if (cupsConsent !== consentKey) return '请确认本次作业可以在线转换。';
      if ((selected?.length ?? 0) * copies > cupsMaxSheets) return '在线转换每次最多 8 页（含份数）。';
      return '';
    }
    if (usbSelected && sawMismatch) return '当前在线驱动不可用。为避免使用错误驱动，请刷新连接后重试。';
    if (queue) return '';
    if (!p?.connected) return queues?.queues.length ? '默认打印机不可用，请选择其他目标。' : '打印桥未连接打印机。';
    if (device.target?.mode !== 'net' && device.scan?.reconnect_usb) return '请拔插打印机的 USB 线后重试。';
    if (device.target?.mode === 'net' && p.state === 'processing') return '默认打印机正在处理其他作业。';
    return '';
  });

  $effect(() => {
    try {
      localStorage.setItem('printSettings.v2', JSON.stringify({ paper, gray, dpi }));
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
    const offer = cups;
    cupsSending = !!offer;
    const selectedQueue = queue;
    const o: PrintOptions = { paper, fit, orientation, pages: selected, copies, gray, dpi };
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
      if (offer) {
        detail = '后台正在转换，随后等待 USB 打印队列';
        await sendCupsPdf(doc, signal, offer);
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
      else toast('已发送作业，未确认是否完成。请查看「最近的打印作业」，不要重复提交。');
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
                <option value={q.id}>{q.name} ? {q.mode === 'usb' ? 'USB' : `${q.host}:${q.port}`}</option>
              {/each}
            </select>
          </label>
        {/if}
        {#if cups}
          <label class="field small">
            <span><input type="checkbox" checked={cupsConsent === consentKey} onchange={(e) => (cupsConsent = e.currentTarget.checked ? consentKey : '')} /> 允许本次作业的页面通过加密连接在服务器临时转换</span>
            <span class="muted">{cups.reason === 'mismatch' ? '检测到本地驱动错配，将改用已审核的在线驱动。' : '本地未匹配，已找到在线驱动。'}仅发送所选页面，不上传原文件或文件名。仅支持 A4。</span>
          </label>
        {/if}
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
            <button class:on={paper === 'a4'} disabled={!cups && !!queue && !(queue.papers & 1)} onclick={() => (paper = 'a4')}>A4</button>
            <button class:on={paper === 'letter'} disabled={!!cups || (!!queue && !(queue.papers & 2))} onclick={() => (paper = 'letter')}>美式信纸</button>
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
            <button class:on={!gray} disabled={!cups && !!queue && !queue.color} onclick={() => (gray = false)}>彩色</button>
            <button class:on={gray} onclick={() => (gray = true)}>黑白</button>
          </div>
        </div>
        {#if !cups}
        <div class="field">
          <span class="label">打印质量</span>
          <div class="seg">
            <button class:on={dpi === 600} disabled={!!queue && !queue.dpi600} onclick={() => (dpi = 600)}>标准 · 600 dpi</button>
            <button class:on={dpi === 300} disabled={!!queue && !queue.dpi300} onclick={() => (dpi = 300)}>快速 · 300 dpi</button>
          </div>
          <span class="small muted">300 dpi 的原始像素数据量约为 600 dpi 的四分之一，通常更快。</span>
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
    background: var(--surface-3);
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
