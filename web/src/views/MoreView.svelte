<script lang="ts">
  import { groups, sections } from '../lib/navigation';
  import { device } from '../lib/device.svelte';
  import ChevronRight from '@lucide/svelte/icons/chevron-right';
  let { version }: {version:string} = $props();
  const blocks = [{title:'日常工作与工具',items:[sections[3],sections[5]]},groups[2]];
</script>
{#each blocks as group}
  <section class="card card-pad">
    <h2>{group.title}</h2>
    {#each group.items as it}
      <a href={'#/'+it.id}>
        <i><it.icon size={20}/></i>
        <span class="grow">{it.label}<small>{it.hint}</small></span>
        <ChevronRight size={16}/>
      </a>
    {/each}
  </section>
{/each}
<p class="small muted">OnePrint {version} {device.online ? device.network?.ipv4 ?? '' : ''}</p>
<style>
  section{margin-bottom:16px}
  h2{margin-bottom:6px}
  a{display:flex;gap:12px;align-items:center;text-decoration:none;color:var(--text);font-weight:600;padding:13px 0}
  a+a{border-top:1px solid var(--border)}
  i{background:var(--accent-soft);color:var(--accent);display:grid;place-items:center;width:40px;height:40px;border-radius:12px}
  section:first-child a:first-of-type i{background:#e8f3ff;color:#3885c8}
  section:first-child a:last-of-type i{background:#f0ecff;color:#826bc4}
  a:last-child{padding-bottom:0}
  small{display:block;color:var(--muted);font-weight:400;margin-top:3px}
  p{text-align:center}
</style>
