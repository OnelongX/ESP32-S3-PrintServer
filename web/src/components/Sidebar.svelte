<script lang="ts">
  import { groups, shortcuts } from '../lib/navigation';
  import Cpu from '@lucide/svelte/icons/cpu';
  import ChevronRight from '@lucide/svelte/icons/chevron-right';
  import Brand from './Brand.svelte';
  let { current, version }: { current:string; version:string } = $props();
</script>
<nav class="sidebar" aria-label="主导航">
  <div class="wordmark"><Brand /></div>
  {#each groups as group}
    <div class="group">{group.title}</div>
    {#each group.items as it}
      <a href={'#/' + it.id} aria-current={current === it.id ? 'page' : undefined}><it.icon size={20}/>{it.label}</a>
    {/each}
  {/each}
  <div class="foot">
    <a href="#/maintenance"><i><Cpu size={21}/></i><span class="grow">OnePrint 打印桥<small>{version ? '固件 ' + version : '维护与更新'}</small></span><ChevronRight size={15}/></a>
  </div>
</nav>
<nav class="bottom" aria-label="快捷导航">
  {#each shortcuts as it,i}
    <a href={'#/'+it.id} aria-current={(it.id === current || (it.id === 'more' && !shortcuts.some(s=>s.id === current))) ? 'page' : undefined}>
      <it.icon size={21}/>{['首页','打印','扫描','文件','更多'][i]}
    </a>
  {/each}
</nav>
<style>
  nav{display:flex;background:var(--surface)}
  .sidebar{height:100%;overflow:auto;border-right:1px solid var(--border);padding:26px 16px 20px;flex-direction:column}
  .wordmark{padding-left:13px}
  .group{margin:29px 16px 8px;color:var(--muted);font-size:12px;letter-spacing:.8px}
  a{display:flex;align-items:center;gap:12px;min-height:46px;padding:0 15px;margin-top:4px;border-radius:11px;text-decoration:none;color:var(--text)}
  a :global(svg){color:var(--muted)}
  a:hover,a[aria-current]{background:var(--accent-soft);color:var(--accent)}
  a[aria-current]{font-weight:650}
  a[aria-current] :global(svg){color:inherit}
  .sidebar a[aria-current]:after{content:'';margin-left:auto;background:var(--accent);width:6px;height:6px;border-radius:50%}
  .foot{margin-top:auto;padding-top:25px}
  .foot a{border-top:1px solid var(--border);padding:18px 5px 0;border-radius:0;font-weight:600;font-size:13px;gap:10px}
  i{display:grid;place-items:center;width:38px;height:38px;background:var(--surface-2);border-radius:12px}
  small{display:block;font-size:12px;margin-top:3px;color:var(--muted);overflow-wrap:anywhere;font-weight:400}
  .bottom{display:none}
  @media(max-width:920px){
    .sidebar{display:none}
    .bottom{display:flex;grid-row:2;border-top:1px solid var(--border);padding-bottom:env(safe-area-inset-bottom);box-shadow:0 -4px 12px #204c4206}
    .bottom a{flex:1;justify-content:center;flex-direction:column;gap:4px;font-size:12px;padding:0;margin:0;height:66px;background:none;color:var(--muted)}
    .bottom a[aria-current]{color:var(--accent)}
  }
</style>
