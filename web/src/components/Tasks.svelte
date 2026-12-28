<script lang="ts">
  import ChevronRight from '@lucide/svelte/icons/chevron-right';
  import FileText from '@lucide/svelte/icons/file-text';
  import ListChecks from '@lucide/svelte/icons/list-checks';
  import CircleCheck from '@lucide/svelte/icons/circle-check';
  import { device } from '../lib/device.svelte';
  let { compact = false }: { compact?: boolean } = $props();
  const entries = $derived(compact ? device.jobs.slice(0,4) : device.jobs);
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
    {/if}
  </div>
  {#if !compact}
    <p class="small muted">本页保留最近 50 条网页打印记录，刷新后清空。已发送表示 USB 传输完成，请检查实际出纸。</p>
  {/if}
  {#if entries.length}
    <ul>
      {#each entries as item}
        <li>
          <i><FileText size={20}/></i>
          <div class="grow">
            <a href="#/printer" class="ellipsis">{item.name}</a>
            <small>已发送 {item.done} / {item.total} 页<time class="inline"> · {date(item.time)}</time></small>
          </div>
          {#if item.time}<time class="column">{date(item.time)}</time>{/if}
          <span class:err={item.status==='失败'} class:done={item.status==='已发送'}>
            {#if item.status==='已发送'||item.status==='已保存'}<CircleCheck size={15}/>{/if}
            {item.status}
          </span>
        </li>
      {/each}
    </ul>
  {:else}
    <div class="blank"><ListChecks size={32}/>{device.online ? '暂无任务记录' : '等待读取任务'}</div>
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
