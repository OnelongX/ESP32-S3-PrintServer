<script lang="ts">
  import { onMount } from 'svelte';
  import { requestSettings, SettingsError } from '../lib/settings';

  import Sliders from '@lucide/svelte/icons/sliders-horizontal';
  import ScanText from '@lucide/svelte/icons/scan-text';
  import Zap from '@lucide/svelte/icons/zap';
  let {compact = false}: {compact?: boolean} = $props();
  type Dpi = 300 | 600;
  type Quality = { token: string; defaultDpi: Dpi };
  const path = '/api/settings/print';
  const choices = [600, 300] as const;
  let current = $state<Quality | null>(null);
  let busy = $state(true);
  let note = $state('');
  let error = $state('');
  let login = $state(false);

  async function update(dpi?: Dpi) {
    if (dpi && (busy || !current || current.defaultDpi === dpi)) return;
    busy = true;
    login = false;
    note = dpi ? '正在保存…' : '正在读取…';
    error = '';
    try {
      const data = await requestSettings<Quality>(path, dpi && current ? {
        method: 'POST',
        headers: { 'Content-Type': 'application/x-espprint-settings' },
        body: new URLSearchParams({ token: current.token, dpi: String(dpi) }).toString(),
      } : {});
      if (!data.token || !choices.includes(data.defaultDpi) || (dpi && data.defaultDpi !== dpi)) throw new Error();
      current = data;
      note = dpi ? '已保存，新作业将使用此设置。' : '';
    } catch (e) {
      current = null;
      login = e instanceof SettingsError && e.status===401;
      note = '';
      error = e instanceof SettingsError ? e.message : '无法确认默认打印质量，请重新读取。';
    } finally {
      busy = false;
    }
  }

  onMount(() => { void update(); });
</script>

<section class="quality" class:compact class:card={!compact} class:card-pad={!compact} aria-labelledby="quality-heading">
  <div class="title">
    {#if compact}<Sliders size={18} />{/if}
    <h2 id="quality-heading">{compact ? '打印质量' : '默认打印质量'}</h2>
  </div>
  {#if !compact}<p class="muted small">自动保存，下次打印生效。</p>{/if}
  {#if login}
    <a href="#/settings/access">登录管理员</a>
  {:else}
  <div class:seg={compact} class:choices={!compact} role="group" aria-labelledby="quality-heading">
    {#each choices as dpi}
      <button type="button" class:on={current?.defaultDpi === dpi} aria-pressed={current?.defaultDpi === dpi}
        aria-label={dpi === 600 ? '高清 · 600 dpi' : '快速 · 300 dpi'} disabled={busy || !current} onclick={() => update(dpi)}>
        {#if compact}{dpi} dpi
        {:else}
          <b>{#if dpi===600}<ScanText size={17}/>高清{:else}<Zap size={17}/>快速{/if}<i></i></b>
          <strong>{dpi} <small>dpi</small></strong>
          <small>{dpi === 600 ? '适合小字和精细线条' : '日常文档，传输更快'}</small>
          <span aria-hidden="true">Aa</span>
        {/if}
      </button>
    {/each}
  </div>
  {#if !compact}
    <p class="note small muted">适用于网页打印、设备渲染的 PDF 和测试页。手机指定的分辨率优先，RAW 9100 由电脑驱动控制。</p>
  {/if}
  {#if note}<p role="status" class="small" class:sr-only={compact}>{note}</p>{/if}
  {#if error}
    <div class="row wrap">
      <p role="alert" class="small">{error}</p>
      <button class="btn" type="button" onclick={() => update()}>重新读取打印质量</button>
    </div>
  {/if}
  {/if}
</section>

<style>
  .quality{display:grid;gap:10px;min-width:0}
  .title,b{display:flex;align-items:center;gap:8px}
  .compact{min-height:60px;grid-template-columns:auto auto;align-items:center;justify-content:space-between}
  a{font-size:13px}
  .compact h2{font-size:14px;font-weight:500}
  .compact .row{grid-column:1/-1}
  .seg{width:clamp(128px,12vw,155px)}
  .seg button{flex:1;padding:6px 0;font-size:13px}
  button.on{color:var(--accent)}
  .choices{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:18px;margin-block:9px}
  .choices button{cursor:pointer;background:var(--surface);border:1px solid var(--border);border-radius:15px;position:relative;padding:20px 24px;text-align:left}
  .choices button.on{background:var(--accent-soft);border-color:var(--accent);box-shadow:inset 0 0 0 .5px var(--accent)}
  b i{margin-left:auto;width:18px;height:18px;border-radius:50%;background:var(--surface);border:1px solid var(--muted)}
  .on i{border:5px solid var(--accent)}
  strong{display:block;font-size:36px;margin:8px 0 4px}
  strong small{font-size:16px}
  button>small{color:var(--muted);display:block}
  button span{position:absolute;right:24px;bottom:18px;font:bold 72px/1 Georgia;letter-spacing:-4px;background:radial-gradient(var(--muted) 1px,transparent 1.5px) 0 0/4px 4px;background-clip:text;color:transparent;opacity:.65}
  button:first-child span{background-image:radial-gradient(var(--accent) .65px,transparent .95px);background-size:2px 2px}
  .note{background:var(--surface-2);padding:12px 15px;border-radius:10px;line-height:1.75}
  @media(max-width:760px){
    .compact{min-height:50px}
    .choices{gap:10px}
    .choices button{padding:14px 10px}
    button>small{font-size:11px}
    button span{position:static;display:block;font-size:52px;margin-top:10px}
    strong{font-size:26px}
    b{font-size:14px;gap:5px}
    .seg button{font-size:12px}
  }
  @media(max-width:370px){.seg{width:118px}.compact{gap:4px}.choices button{padding:12px 8px}}
</style>
