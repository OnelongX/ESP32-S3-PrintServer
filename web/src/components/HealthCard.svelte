<script lang="ts">
  import { onMount } from 'svelte';
  import { requestSettings } from '../lib/settings';
  type Heap = { free: number; minimum: number; largest: number };
  type Health = { uptime: number; reset: number; otaFailures: number; settingsFailures: number; internal: Heap; psram: Heap };
  const reasons = ['未知', '上电', '外部复位', '软件重启', '程序异常', '中断看门狗', '任务看门狗', '看门狗', '深度睡眠唤醒', '电压过低', 'SDIO 复位', 'USB 复位', 'JTAG 复位', '熔丝异常', '电源故障', 'CPU 锁死'];
  let data = $state<Health>();
  let busy = $state(false);
  let error = $state('');
  const size = (n: number) => n > 0 && n < 1024 ? (n / 1024).toFixed(3) : (n / 1024).toFixed(1);
  async function refresh() {
    busy = true;
    error = '';
    try {
      const result = await requestSettings<Health>('/api/settings/health');
      if (!result.internal || !result.psram) throw new Error('设备未返回内存数据。');
      data = result;
    } catch (e) {
      data = undefined;
      error = e instanceof Error ? e.message : '读取失败，请重试。';
    } finally { busy = false; }
  }
  onMount(() => { void refresh(); });
</script>

<section class="card card-pad" aria-labelledby="health-heading">
  <header>
    <h2 id="health-heading">设备健康</h2>
    <button type="button" class="btn" disabled={busy} onclick={refresh}>{busy ? '读取中…' : '刷新'}</button>
  </header>
  {#if error}<p role="alert">{error}</p>{/if}
  {#if data}
    <p class="muted small">已运行 {Math.floor(data.uptime / 3600)} 小时 {Math.floor(data.uptime / 60) % 60} 分 {data.uptime % 60} 秒 · 启动原因为{reasons[data.reset] ?? '未知'}</p>
    <table>
      <thead><tr><th>内存 (KiB)</th><th>可用</th><th>最低</th><th>最大连续块</th></tr></thead>
      <tbody>
        {#each (data.psram.free > 0 || data.psram.minimum > 0 || data.psram.largest > 0
          ? ([['内部', data.internal], ['PSRAM', data.psram]] as const)
          : ([['内部', data.internal]] as const)) as [label, heap]}
          <tr><th scope="row">{label}</th><td>{size(heap.free)}</td><td>{size(heap.minimum)}</td><td>{size(heap.largest)}</td></tr>
        {/each}
      </tbody>
    </table>
    <p class="muted small">{#if data.internal.minimum < 1024}内部内存最低 {data.internal.minimum} 字节。{/if}本次启动后，OTA 任务创建失败 {data.otaFailures} 次，设置写入任务创建失败 {data.settingsFailures} 次。</p>
    {#if data.internal.largest < 8192}
      <p role="status">内部连续内存不足 8 KiB。请等打印或扫描结束后刷新，再尝试升级。</p>
    {/if}
  {/if}
</section>

<style>
  header { display: flex; align-items: center; justify-content: space-between; }
  h2 { margin: 0; font-size: 1.1rem; }
  table { width: 100%; font-size: clamp(.72rem, 3vw, .875rem); font-variant-numeric: tabular-nums; }
  td, th { padding: .45rem 0; text-align: right; }
  th:first-child { text-align: left; }
  td, tbody th { border-top: 1px solid currentColor; border-color: color-mix(in srgb, currentColor 12%, transparent); }
</style>
