<script lang="ts">
  import { displayError } from '../lib/zh';
  import { onDestroy } from 'svelte';
  import Printer from '@lucide/svelte/icons/printer';
  import Download from '@lucide/svelte/icons/download';
  import Layers from '@lucide/svelte/icons/layers';
  import Trash2 from '@lucide/svelte/icons/trash-2';
  import LoaderCircle from '@lucide/svelte/icons/loader-circle';
  import Modal from './Modal.svelte';
  import { download, fileSource, formatSize, removeFile, type StoredFile } from '../lib/files.svelte';
  import { addFilesToWork } from '../lib/process.svelte';
  import { renderPage } from '../lib/source';
  import { go, openPrint, toast } from '../lib/ui.svelte';

  let { file, onclose }: { file: StoredFile; onclose: () => void } = $props();

  // svelte-ignore state_referenced_locally
  const isPdf = file.type === 'application/pdf';
  // svelte-ignore state_referenced_locally
  const url = isPdf ? '' : URL.createObjectURL(file.blob);
  let pagesEl = $state<HTMLDivElement>();
  let error = $state('');
  let loading = $state(isPdf);
  let cancelled = false;

  onDestroy(() => {
    cancelled = true;
    if (url) URL.revokeObjectURL(url);
  });

  $effect(() => {
    if (!isPdf || !pagesEl) return;
    const el = pagesEl;
    (async () => {
      let src: Awaited<ReturnType<typeof fileSource>> | null = null;
      try {
        src = await fileSource(file);
        src.pin?.();
        const width = Math.min(1600, (el.clientWidth || 600) * Math.min(2, devicePixelRatio || 1));
        for (let i = 0; i < src.pages.length && !cancelled; i++) {
          const c = await renderPage(src, i, 0, width / src.pages[i].w);
          c.className = 'page';
          el.appendChild(c);
          loading = false;
        }
      } catch (e) {
        error = displayError(e, '无法预览该文件');
        loading = false;
      } finally {
        src?.unpin?.();
      }
    })();
  });

  function print() {
    // Open the print dialog before unmounting the viewer: the other order can
    // leave the app with no visible dialog until the next route change.
    openPrint(file);
    onclose();
  }

  async function toWork() {
    const n = await addFilesToWork([file]);
    toast(`已添加 ${n} 页到文档处理`, 'ok', [{ label: '打开', run: () => go('process') }]);
  }

  async function del() {
    if (!confirm(`要从此浏览器删除「${file.name}」吗？`)) return;
    await removeFile(file.id);
    onclose();
  }
</script>

<Modal title={file.name} {onclose} wide>
  <div class="view">
    {#if isPdf}
      <div class="pages" bind:this={pagesEl}></div>
      {#if loading}<div class="center"><LoaderCircle class="spin" /></div>{/if}
    {:else}
      <img src={url} alt={file.name} />
    {/if}
    {#if error}<p class="err center">{error}</p>{/if}
  </div>
  {#snippet footer()}
    <span class="grow small muted">
      {formatSize(file.size)}{file.dpi ? ` · ${file.dpi} dpi` : ''}{file.width && !isPdf ? ` · ${file.width} × ${file.height} px` : ''}
    </span>
    <button class="btn ghost danger" onclick={del} aria-label="删除"><Trash2 size={17} /></button>
    <button class="btn" onclick={toWork}><Layers size={17} /> 文档处理</button>
    <button class="btn" onclick={() => download(file.blob, file.name)}><Download size={17} /> 下载</button>
    <button class="btn primary" onclick={print}><Printer size={17} /> 打印</button>
  {/snippet}
</Modal>

<style>
  .view {
    background: var(--surface-3);
    padding: 20px;
    min-height: 100%;
  }
  img {
    display: block;
    max-width: 100%;
    margin: 0 auto;
    background: var(--paper);
    box-shadow: var(--shadow);
  }
  .pages {
    display: grid;
    gap: 16px;
    justify-items: center;
  }
  .pages :global(canvas.page) {
    width: 100%;
    max-width: 800px;
    height: auto;
    background: var(--paper);
    box-shadow: var(--shadow);
  }
  .center {
    display: grid;
    place-items: center;
    padding: 30px;
  }
  @media (max-width: 760px) {
    .view {
      padding: 10px;
    }
  }
</style>
