<script lang="ts">
  import { displayError } from '../lib/zh';
  import FolderOpen from '@lucide/svelte/icons/folder-open';
  import Upload from '@lucide/svelte/icons/upload';
  import IdCard from '@lucide/svelte/icons/id-card';
  import FileDown from '@lucide/svelte/icons/file-down';
  import RotateCcw from '@lucide/svelte/icons/rotate-ccw';
  import RotateCw from '@lucide/svelte/icons/rotate-cw';
  import WandSparkles from '@lucide/svelte/icons/wand-sparkles';
  import Crop from '@lucide/svelte/icons/crop';
  import ChevronLeft from '@lucide/svelte/icons/chevron-left';
  import ChevronRight from '@lucide/svelte/icons/chevron-right';
  import Trash2 from '@lucide/svelte/icons/trash-2';
  import Pencil from '@lucide/svelte/icons/pencil';
  import Layers from '@lucide/svelte/icons/layers';
  import LoaderCircle from '@lucide/svelte/icons/loader-circle';
  import ItemThumb from '../components/ItemThumb.svelte';
  import CropEditor from '../components/CropEditor.svelte';
  import CardEditor from '../components/CardEditor.svelte';
  import { addFile, download, isSupported } from '../lib/files.svelte';
  import { defaultPaper } from '../lib/layout';
  import {
    addCard,
    addFilesToWork,
    exportPdf,
    rotateRef,
    setItems,
    updateItem,
    work,
    type ExportPaper,
    type Item,
  } from '../lib/process.svelte';
  import { go, openPrint, openViewer, pickFiles, toast } from '../lib/ui.svelte';

  let {tool}: {tool:string} = $props();
  const instructions = $derived(tool === 'crop' ? '添加图片或 PDF 后，点击页面下的裁剪或旋转按钮。' :
    tool === 'merge' ? '按顺序添加多个文件，调整页面顺序后导出 PDF。' :
    tool === 'card' ? '点击证件复印，将证件正反面排在同一页。' :
    '合并、旋转或裁剪页面，也可以把证件正反面排在同一页，再保存为 PDF。');
  let paper = $state<ExportPaper>(defaultPaper());
  let dpi = $state(200);
  let exporting = $state(false);
  let progress = $state(0);
  let cropping = $state('');
  let carding = $state('');
  let dragFrom = -1;
  let input: HTMLInputElement;

  async function fromFiles() {
    const fs = await pickFiles('从本地文件添加页面');
    if (fs.length) await addFilesToWork(fs);
  }

  async function upload(e: Event) {
    const el = e.target as HTMLInputElement;
    const added = [];
    for (const file of Array.from(el.files || [])) {
      if (!isSupported(file.type, file.name)) continue;
      try {
        added.push(await addFile({ name: file.name, blob: file, source: 'upload' }));
      } catch (err) {
        toast(`无法导入「${file.name}」：${displayError(err, '无法读取文件')}`, 'error');
      }
    }
    el.value = '';
    if (added.length) await addFilesToWork(added);
  }

  function card() {
    carding = addCard();
  }

  function rotate(it: Item, by: 90 | -90) {
    if (it.kind === 'page') updateItem(it.id, (x) => ({ ...x, ref: rotateRef((x as typeof it).ref, by) }) as Item);
  }

  function toggleEnhance(it: Item) {
    if (it.kind === 'page')
      updateItem(it.id, (x) => {
        const ref = (x as typeof it).ref;
        return { ...x, ref: { ...ref, enhance: !ref.enhance } } as Item;
      });
  }

  function moveItem(i: number, to: number) {
    if (to < 0 || to >= work.items.length || to === i) return;
    const items = [...work.items];
    const [x] = items.splice(i, 1);
    items.splice(to, 0, x);
    setItems(items);
  }

  function remove(id: string) {
    setItems(work.items.filter((x) => x.id !== id));
  }

  function clear() {
    if (confirm('要清空文档处理区吗？本地文件不会被删除。')) setItems([]);
  }

  async function exportIt() {
    exporting = true;
    progress = 0;
    try {
      const f = await exportPdf(work.items, { paper, dpi, fallback: defaultPaper() }, (d, t) => (progress = d / t));
      toast(`已将「${f.name}」保存到本地文件`, 'ok', [
        { label: '打印', run: () => openPrint(f) },
        { label: '下载', run: () => download(f.blob, f.name) },
        { label: '打开', run: () => openViewer(f) },
      ]);
    } catch (e) {
      toast(`导出失败：${displayError(e, '请重试')}`, 'error');
    } finally {
      exporting = false;
    }
  }

  const cropItem = $derived(work.items.find((x) => x.id === cropping && x.kind === 'page') as Extract<Item, { kind: 'page' }> | undefined);
</script>

<div class="head row wrap">
  <div class="grow">

    <p class="muted small">{instructions}</p>
  </div>
</div>

<div class="toolbar row wrap">
  <button class="btn" onclick={fromFiles}><FolderOpen size={17} /> 从本地文件添加</button>
  <button class="btn" onclick={() => input.click()}><Upload size={17} /> 上传</button>
  <button class="btn" class:primary={tool==="card"} onclick={card}><IdCard size={17} /> 证件复印</button>
  <input bind:this={input} type="file" accept="application/pdf,image/*" multiple hidden onchange={upload} />
  <span class="grow"></span>
  {#if work.items.length}
    <button class="btn ghost danger" onclick={clear}>清空</button>
  {/if}
</div>

{#if !work.items.length}
  <div class="card empty">
    <Layers size={40} strokeWidth={1.4} />
    <div>
      <b>尚未添加页面</b>
      <p class="small">可从本地文件添加扫描件、图片或 PDF 页面，也可开始证件复印。</p>
    </div>
    <div class="row wrap" style="justify-content:center">
      <button class="btn primary" onclick={fromFiles}><FolderOpen size={17} /> 从本地文件添加</button>
      <button class="btn" onclick={card}><IdCard size={17} /> 证件复印</button>
    </div>
  </div>
{:else}
  <ol class="grid">
    {#each work.items as it, i (it.id)}
      <li
        class="card item"
        draggable="true"
        ondragstart={() => (dragFrom = i)}
        ondragover={(e) => e.preventDefault()}
        ondrop={(e) => {
          e.preventDefault();
          moveItem(dragFrom, i);
          dragFrom = -1;
        }}
      >
        <button
          class="preview"
          onclick={() => (it.kind === 'card' ? (carding = it.id) : (cropping = it.id))}
          aria-label="编辑第 {i + 1} 页"
        >
          <ItemThumb item={it} />
          <span class="num">{i + 1}</span>
          {#if it.kind === 'card'}<span class="tag"><IdCard size={13} /> 证件</span>{/if}
        </button>
        <div class="tools">
          {#if it.kind === 'page'}
            <button class="icon-btn" onclick={() => rotate(it, -90)} title="向左旋转" aria-label="向左旋转"><RotateCcw size={17} /></button>
            <button class="icon-btn" onclick={() => rotate(it, 90)} title="向右旋转" aria-label="向右旋转"><RotateCw size={17} /></button>
            <button class="icon-btn" onclick={() => (cropping = it.id)} title="裁剪" aria-label="裁剪"><Crop size={17} /></button>
            <button
              class="icon-btn"
              class:active={it.ref.enhance}
              onclick={() => toggleEnhance(it)}
              title="文档白底增强"
              aria-label="文档白底增强"
              aria-pressed={!!it.ref.enhance}><WandSparkles size={17} /></button
            >
          {:else}
            <button class="icon-btn" onclick={() => (carding = it.id)} title="编辑" aria-label="编辑证件"><Pencil size={17} /></button>
          {/if}
          <span class="grow"></span>
          <button class="icon-btn" onclick={() => moveItem(i, i - 1)} disabled={i === 0} title="前移" aria-label="前移"><ChevronLeft size={17} /></button>
          <button class="icon-btn" onclick={() => moveItem(i, i + 1)} disabled={i === work.items.length - 1} title="后移" aria-label="后移"><ChevronRight size={17} /></button>
          <button class="icon-btn" onclick={() => remove(it.id)} title="移除" aria-label="移除"><Trash2 size={17} /></button>
        </div>
      </li>
    {/each}
  </ol>

  <section class="card card-pad export">
    <div class="field">
      <span class="label">页面尺寸</span>
      <div class="seg">
        <button class:on={paper === 'a4'} onclick={() => (paper = 'a4')}>A4</button>
        <button class:on={paper === 'letter'} onclick={() => (paper = 'letter')}>美式信纸</button>
        <button class:on={paper === 'a3'} onclick={() => (paper = 'a3')}>A3</button>
        <button class:on={paper === 'original'} onclick={() => (paper = 'original')}>按裁剪尺寸</button>
      </div>
    </div>
    <div class="field">
      <span class="label">清晰度</span>
      <div class="seg">
        <button class:on={dpi === 150} onclick={() => (dpi = 150)}>省空间</button>
        <button class:on={dpi === 200} onclick={() => (dpi = 200)}>标准</button>
        <button class:on={dpi === 300} onclick={() => (dpi = 300)}>高清</button>
      </div>
    </div>
    <div class="go">
      {#if exporting}
        <div class="bar"><div style:width={`${Math.max(3, progress * 100)}%`}></div></div>
      {/if}
      <button class="btn primary big" onclick={exportIt} disabled={exporting}>
        {#if exporting}<LoaderCircle size={18} class="spin" />{:else}<FileDown size={18} />{/if}
        保存为 PDF
      </button>
      <span class="small muted">导出后保存到<a href="#/files" onclick={() => go('files')}>本地文件</a>，可打印或下载。</span>
    </div>
  </section>
{/if}

{#if cropItem}
  <CropEditor
    ref={cropItem.ref}
    onsave={(r) => updateItem(cropItem.id, (x) => ({ ...x, ref: r }) as Item)}
    onclose={() => (cropping = '')}
  />
{/if}
{#if carding}
  <CardEditor id={carding} onclose={() => (carding = '')} />
{/if}

<style>
  .head {
    margin-bottom: 14px;
  }
  .toolbar {
    margin-bottom: 18px;
  }
  .grid {
    list-style: none;
    margin: 0 0 20px;
    padding: 0;
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(190px, 1fr));
    gap: 16px;
  }
  .item {
    display: flex;
    flex-direction: column;
    overflow: hidden;
  }
  .preview {
    position: relative;
    aspect-ratio: 3 / 4;
    padding: 14px;
    border: 0;
    background: var(--surface-3);
    cursor: pointer;
  }
  .num {
    position: absolute;
    left: 8px;
    top: 8px;
    min-width: 24px;
    height: 24px;
    padding: 0 6px;
    border-radius: 12px;
    background: var(--surface);
    box-shadow: var(--shadow);
    font-size: 0.8rem;
    font-weight: 700;
    display: grid;
    place-items: center;
  }
  .tag {
    position: absolute;
    right: 8px;
    top: 8px;
    display: inline-flex;
    align-items: center;
    gap: 4px;
    padding: 2px 8px;
    border-radius: 12px;
    background: var(--accent);
    color: var(--accent-text);
    font-size: 0.72rem;
    font-weight: 700;
  }
  .tools {
    display: flex;
    align-items: center;
    padding: 4px;
    gap: 0;
  }
  .tools .icon-btn {
    width: 32px;
    height: 32px;
  }
  .tools .icon-btn.active {
    color: var(--accent);
    background: color-mix(in srgb, var(--accent) 14%, transparent);
  }
  .export {
    display: flex;
    flex-wrap: wrap;
    gap: 22px;
    align-items: flex-end;
    position: sticky;
    bottom: 12px;
    box-shadow: var(--shadow-lg);
  }
  .go {
    margin-left: auto;
    display: grid;
    gap: 6px;
    justify-items: end;
  }
  .go .bar {
    width: 100%;
  }
  @media (max-width: 760px) {

    .grid {
      grid-template-columns: repeat(2, 1fr);
      gap: 10px;
    }
    .export {
      gap: 14px;
      bottom: 6px;
    }
    .go {
      margin-left: 0;
      width: 100%;
      justify-items: stretch;
    }
  }
</style>
