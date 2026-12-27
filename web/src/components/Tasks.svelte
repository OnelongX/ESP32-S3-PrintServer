<script lang="ts">
  import ChevronRight from '@lucide/svelte/icons/chevron-right';
  import FileText from '@lucide/svelte/icons/file-text';
  import ScanLine from '@lucide/svelte/icons/scan-line';
  import ListChecks from '@lucide/svelte/icons/list-checks';
  import CircleCheck from '@lucide/svelte/icons/circle-check';
  import { device, type Job } from '../lib/device.svelte';
  import { files } from '../lib/files.svelte';
  import { jobName, jobUser, printerReason, scanError } from '../lib/zh';
  import { sourceLabel } from '../lib/scan.svelte';
  import { openViewer } from '../lib/ui.svelte';
  import type { StoredFile } from '../lib/db';

  let { compact = false }: { compact?: boolean } = $props();
  let filter = $state('全部');
  const labels: Record<Job['state'], string> = {
    pending:'等待中', held:'已暂停', processing:'正在打印', completed:'已发送', aborted:'失败', canceled:'已取消',
  };
  type Entry = { name:string; detail:string; scan:boolean; status:string; time:number; active?:boolean; file?: StoredFile; percent?:number };

  const entries = $derived.by(() => {
    const rows: Entry[] = [];
    if (filter !== '扫描') {
      for (const j of device.printer?.jobs ?? []) {
        const active = ['processing','pending','held'].includes(j.state);
        const detail = [jobUser(j.user), j.pages ? j.pages + ' 页' : '', j.state === 'aborted' && j.reason ? printerReason(j.reason) : ''].filter(Boolean);
        rows.push({name:jobName(j.name), detail:detail.join(' · ') || '打印任务', scan:false,
          status:active && !device.online ? '待确认' : labels[j.state] || '未知状态', time:j.time > 1.6e9 ? j.time * 1000 : 0, active});
      }
    }
    if (filter !== '打印') {
      const s = device.scan;
      if (s && device.online && (s.state === 'scanning' || s.state === 'waiting' || (s.recent && s.state === 'failed'))) {
        const percent = s.state === 'scanning' && s.height ? Math.min(100, Math.round(100*s.lines/s.height)) : undefined;
        rows.push({name:sourceLabel(s.source) + '扫描', detail:s.error ? scanError(s.error) : s.dpi ? s.dpi + ' dpi' : '扫描任务', scan:true,
          status:s.state === 'failed' ? '失败' : s.state === 'waiting' ? '等待中' : '扫描中', time:0, active:true, percent});
      }
      for (const file of files.list) if (file.source === 'scan') {
        rows.push({name:file.name, detail:'扫描件 · ' + (file.pages || 1) + ' 页', scan:true, file,
          status:'已保存', time:file.created});
      }
    }
    rows.sort((a,b)=>Number(!!b.active)-Number(!!a.active)||b.time-a.time);
    return compact ? rows.slice(0,4) : rows;
  });
  function date(ms:number){
    const d = new Date(ms);
    return (d.toDateString() === new Date().toDateString() ? '今天' : (d.getMonth()+1)+'月'+d.getDate()+'日') + ' ' + d.toTimeString().slice(0,5);
  }
</script>

<section class="card card-pad tasks" class:compact>
  <div class="row wrap">
    <h2 class="grow">{compact ? '最近任务' : '全部任务'}</h2>
    {#if compact}
      <a class="more" href="#/history">全部记录 <ChevronRight size={16}/></a>
    {:else}
      <div class="seg">
        {#each ['全部','打印','扫描'] as f}
          <button class:on={filter===f} aria-pressed={filter===f} onclick={()=>filter=f}>{f}</button>
        {/each}
      </div>
    {/if}
  </div>
  {#if !compact}
    <p class="small muted">打印记录来自本次开机，已发送不代表已出纸。扫描件仅显示此浏览器已保存的文件。</p>
  {/if}
  {#if entries.length}
    <ul>
      {#each entries as item}
        <li>
          <i class:scan={item.scan}>{#if item.scan}<ScanLine size={20}/>{:else}<FileText size={20}/>{/if}</i>
          <div class="grow">
            {#if item.file}
              <button class="ellipsis" onclick={()=>item.file && openViewer(item.file)}>{item.name}</button>
            {:else}
              <a href={item.scan ? '#/scanner' : '#/printer'} class="ellipsis">{item.name}</a>
            {/if}
            <small>{item.detail}{#if item.time}<time class="inline"> · {date(item.time)}</time>{/if}</small>
          </div>
          {#if item.time}<time class="column">{date(item.time)}</time>{/if}
          <span class:err={item.status==='失败'} class:done={item.status==='已保存'||item.status==='已发送'}>
            {#if item.status==='已发送'||item.status==='已保存'}<CircleCheck size={15}/>{/if}
            {item.status} {item.percent != null ? item.percent + '%' : ''}
          </span>
        </li>
      {/each}
    </ul>
  {:else}
    <div class="blank"><ListChecks size={32}/>{device.online || filter==='扫描' ? '暂无任务记录' : '等待读取任务'}</div>
  {/if}
</section>
<style>
  .tasks{display:flex;flex-direction:column;min-width:0}
  .more{display:flex;align-items:center;gap:3px;font-size:13px;text-decoration:none}
  p{margin-top:12px}
  ul{padding:0;margin:9px 0 0;list-style:none}
  li{display:flex;align-items:center;gap:14px;min-height:79px}
  li+li{border-top:1px solid var(--border)}
  i{width:40px;height:42px;border-radius:12px;display:grid;place-items:center;color:#dc5141;background:#fff0ed;flex-shrink:0}
  i.scan{color:#088467;background:#e6f7f1}
  .ellipsis{display:block;text-align:left;width:100%;font-weight:600;font-size:15px;color:var(--text);text-decoration:none;background:none;border:0;padding:0;cursor:pointer}
  .ellipsis:hover{color:var(--accent)}
  small,time{display:block;color:var(--muted);font-size:12px;overflow-wrap:anywhere}
  small{margin-top:4px}
  span{font-size:12px;display:flex;gap:5px;align-items:center;justify-content:flex-end;min-width:72px}
  .done{color:var(--accent)}
  li:has(.done) span{font-weight:500}
  .blank{flex:1;min-height:148px;display:grid;gap:12px;justify-items:center;align-content:center;color:var(--muted)}
  .inline{display:none}
  @media(max-width:1100px){
    .compact .column{display:none}
    .compact .inline{display:inline}
  }
  @media(max-width:760px){
    li{gap:10px;min-height:62px}
    .compact li:nth-child(n+3){display:none}
    .tasks.compact{padding-block:16px 10px}
    i{width:36px;height:38px}
    .ellipsis{font-size:14px}
    ul{margin-top:5px}
    .column{display:none}
    .inline{display:inline}
    span{min-width:auto}
    .blank{min-height:110px}
  }
</style>
