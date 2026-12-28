<script lang="ts">
  import { displayError } from '../lib/zh';
  import { onDestroy } from 'svelte';
  import Printer from '@lucide/svelte/icons/printer';
  import ChevronLeft from '@lucide/svelte/icons/chevron-left';
  import ChevronRight from '@lucide/svelte/icons/chevron-right';
  import Minus from '@lucide/svelte/icons/minus';
  import Plus from '@lucide/svelte/icons/plus';
  import LoaderCircle from '@lucide/svelte/icons/loader-circle';
  import Modal from './Modal.svelte';
  import { device } from '../lib/device.svelte';
  import { fileSource, type StoredFile } from '../lib/files.svelte';
  import {
    MARGINS,
    PAPERS,
    parseRanges,
    place,
    type Fit,
    type Orientation,
  } from '../lib/layout';
  import { analyzePdfFonts, fontWarning, type FontReport } from '../lib/preflight';
  import {
    loadPresets,
    MAX_NAME,
    removePreset,
    sanitizeName,
    storePresets,
    upsertPreset,
    type PrintPreset,
    type Quality,
  } from '../lib/print-presets';
  import { whiteCanvas, type Source } from '../lib/source';
  import { toast } from '../lib/ui.svelte';

  let { file, onclose }: { file: StoredFile; onclose: () => void } = $props();

  let src = $state.raw<Source | null>(null);
  let loadError = $state('');
  let copies = $state(1);
  let range = $state('');
  const paper = 'a4';
  const gray = true;
  import {conversionOffer, renderCupsPdf, sendCupsPdf, cupsMaxSheets} from '../lib/cups';
  import { renderHpPage } from '../lib/hp-page';
  let quality = $state<Quality>('auto');
  const supportsHD = $derived(!!device.report?.hdCapable);
  const localMode = $derived(quality==='auto' ? (supportsHD?'hd':'standard') : quality);
  $effect(()=>{ if(!supportsHD && quality==='hd')quality='auto'; });
  let cloudDpi = $state<300|600>(300);
  const dpi = $derived(device.cloud ? cloudDpi : 600);
  let consent = $state(0);
  let cloudJob = $state(false);
  $effect(()=>{ if(!device.cloud || consent !== device.cups?.generation) consent=0; });
  let orientation = $state<Orientation>('auto');
  let fit = $state<Fit>('fit');
  let pageIdx = $state(0);
  let fontReport = $state.raw<FontReport | null>(null);
  let presets = $state<PrintPreset[]>(loadPresets());
  let presetName = $state('');
  let presetDraft = $state('');
  let previewEl: HTMLDivElement;

  type Phase = 'setup' | 'send';
  let phase = $state<Phase>('setup');
  let frac = $state(0);
  let detail = $state('');
  let closed = false;
  let stopping = $state(false);
  let previewReady = $state(false);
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
  const blocker = $derived.by(() => {
    if (!device.online) return '无法连接设备。';
    if (!Number.isInteger(copies) || copies < 1 || copies > 99) return '请输入有效份数。';
    if (device.cloud && phase==='setup') {
      if ((selected?.length || 0)*copies>cupsMaxSheets) return '在线转换每次最多 8 页（含份数）';
      if (!consent || consent!==device.cups?.generation) return '请确认本次云端转换';
      if (device.printing) return '正在处理其他作业';
    }
    if (!device.ready && phase === 'setup') return device.printing ? '正在处理其他作业' : device.report?.state === 7 ? '请先在打印机管理中安装 HP 驱动' : device.status;
    return '';
  });

  $effect(() => {
    if (pageIdx >= count) pageIdx = Math.max(0, count - 1);
  });

  // preview of the sheet
  let previewToken = 0;
  $effect(() => {
    const s = src;
    const opts = { paper, fit, orientation, pageIdx, gray } as const;
    if (!s || !previewEl) return;
    const token = ++previewToken;
    previewReady = false;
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
      previewReady = true;
    }).catch((e) => {
      if (token === previewToken && !closed) {
        previewEl.querySelector('canvas')?.remove();
        loadError = displayError(e, '无法生成打印预览');
      }
    });
  });

  async function print() {
    if (!src || !previewReady || !selected?.length || blocker || phase !== 'setup') return;
    const source = src;
    const pages = Array.from({length: copies}, () => selected!.map(n => n+1)).flat();
    if (device.cloud) {
      const generation=consent, time=Date.now();
      const total=pages.length;
      const record=(status:string,done=0)=>window.dispatchEvent(new CustomEvent('hp-job',{detail:{time,name:file.name,total,done,status}}));
      const signal=AbortSignal.timeout(210000);
      device.converting=cloudJob=true;
      phase='send'; detail='正在生成选中页面的 PDF'; frac=0;
      record('准备云转换');
      let submitted=false;
      try {
        const pdf=await renderCupsPdf(source,{paper,pages:selected,copies,dpi,fit,orientation,gray},
          (value,n)=>{frac=0.8*value/n},signal);
        const offer=await conversionOffer(signal);
        if(!offer.ready || !offer.ticket || offer.generation!==generation || !device.cloud || device.cups?.generation!==generation)
          throw Error('匹配已过期或打印机已更换，请重新确认。');
        detail='正在云端转换并等待 USB 回执'; record('转换中');
        submitted=true;
        await sendCupsPdf(pdf,signal,offer.ticket);
        record('已发送',total);toast('CUPS 转换完成，已发送到 USB。');
        if(!closed) close();
      } catch(e) {
        record(submitted?'未确认':'未提交');
        toast(submitted && (e instanceof TypeError || signal.aborted)?'结果未知，请先检查是否出纸，避免重复打印。':displayError(e,'云转换未完成'),'error',[],9000);
      } finally {
        device.converting=cloudJob=false;phase='setup';consent=0;
      }
      return;
    }
    const mode = localMode;
    const sheet = mode === 'fast' ? whiteCanvas(2480,3508) : null;
    const scale = 300 / 72;
    const placement = { fit, orientation };
    phase = 'send';
    stopping = false;
    source.pin?.();
    try {
      await window.hpBridge.print({
        name: file.name, pages,
        async draw(index,cancelled) {
          const ps = source.pages[index];
          const pl = place(ps.w,ps.h,paper,placement.fit,placement.orientation);
          if(!sheet)return renderHpPage(source,index,pl,mode==='hd',cancelled);
          const ctx = sheet.getContext('2d')!;
          ctx.setTransform(1,0,0,1,0,0);
          ctx.fillStyle = '#fff';
          ctx.fillRect(0,0,sheet.width,sheet.height);
          await source.draw(sheet,index,pl.rot,pl.scale*scale,pl.x*scale,pl.y*scale,true);
          return ctx;
        },
        progress(done,total) {
          frac = done / total;
          detail = '正在打印第 ' + (done+1) + ' / ' + total + ' 页';
        },
        finish(status,message) {
          if (!device.initialized) return;
          toast(message,status === '已发送' ? 'ok' : status === '已取消' ? 'info' : 'error',[],8000);
          if (!closed && status === '已发送') close();
        },
      });
    } catch (e) {
      toast(displayError(e,'打印中断'),'error');
    } finally {
      source.unpin?.();
      if(sheet)sheet.width = sheet.height = 1;
      phase = 'setup';
    }
  }

  function close() {
    closed = true;
    onclose();
  }

  onDestroy(() => {
    closed = true;
    src?.unpin?.();
  });

  function applyPreset(name: string) {
    const p = presets.find((x) => x.name === name);
    if (!p) return;

    fit = p.fit;
    orientation = p.orientation;
    if(device.cloud)cloudDpi=p.dpi;
    else quality=p.quality==='hd'&&!supportsHD?'auto':p.quality??'auto';

  }

  function savePreset() {
    const name = sanitizeName(presetDraft);
    if (!name) return;
    presets = upsertPreset(presets, { name, paper, fit, orientation, gray, dpi, quality });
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
      <p class="small muted center">虚线框表示建议的安全边距。</p>
    </div>

    <div class="opts">
      {#if phase !== 'setup'}
        <div class="progress card card-pad">
          <div class="row"><LoaderCircle size={18} class="spin" /><b>{detail}</b></div>
          <div class="bar"><div style:width={`${Math.max(2, frac * 100)}%`}></div></div>
          <p class="small muted">
            已提交的页面会继续传输，可在「文件打印」查看进度。
          </p>
          {#if !cloudJob}<button class="btn danger" disabled={stopping} onclick={() => {stopping=true;window.hpBridge.stop()}}>{stopping ? '正在停止…' : '停止后续页面'}</button>{/if}
        </div>
      {/if}
      <fieldset disabled={phase !== 'setup'}>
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
          <span class="small muted">保存缩放、方向和打印质量。份数仅用于本次打印。</span>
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
        {#if device.cloud || cloudJob}
          <div class="field"><span class="label">云端 CUPS · A4 黑白</span>
            <select class="input" aria-label="转换分辨率" bind:value={cloudDpi}><option value={300}>300 dpi</option><option value={600}>600 dpi</option></select>
            <label class="small"><input type="checkbox" checked={!!consent} onchange={e=>consent=e.currentTarget.checked?(device.cups?.generation||0):0}/> 同意将本次选中页面生成的 PDF 发往 OnePrint 云端转换（最多 8 页、2 MB）</label>
          </div>
        {:else}
          <div class="field">
            <span class="label">打印质量</span>
            <select class="input" aria-label="打印质量" bind:value={quality}>
              <option value="auto">自动 · {supportsHD?'高清':'标准'}</option>
              <option value="fast">快速 · 300 dpi 渲染</option>
              <option value="standard">标准 · 600 dpi</option>
              {#if supportsHD}<option value="hd">高清 · 1200 × 600 dpi</option>{/if}
            </select>
            <span class="small muted">A4 黑白单面 · {localMode==='hd'?'高清适合小字和细线，处理时间较长':'600 × 600 dpi 输出'}</span>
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
        <span class="muted">{device.model}</span>
      {/if}
    </div>
    <button class="btn" onclick={close}>{phase === 'setup' ? '取消' : '隐藏'}</button>
    <button class="btn primary" onclick={print} disabled={!src || !previewReady || !!loadError || !selected?.length || !!blocker || phase !== 'setup'}>
      <Printer size={17} /> 打印 {selected && selected.length * copies > 1 ? `${selected.length * copies} 页` : ''}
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
