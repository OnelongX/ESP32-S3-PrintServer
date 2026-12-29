<script lang="ts">
  import { onMount } from 'svelte';
  import { device, hasUsbHost } from '../lib/device.svelte';
  import { driverLabel, fetchPrintQueues, testTargetConnection, updatePrintQueue, validateNetTarget,
    type PrintQueue, type PrintQueues } from '../lib/target';
  import { displayError, targetError } from '../lib/zh';
  const usbSupported = $derived(hasUsbHost(device));

  let data = $state<PrintQueues | null>(null);
  let issue = $state('');
  let note = $state('');
  let busy = $state(false);
  let editing = $state<number | null>(null);
  let name = $state('');
  let host = $state('');
  let port = $state(9100);
  let driver = $state('generic-pcl5e');
  const networks = $derived(data?.queues.filter((q) => q.mode === 'net') ?? []);

  async function load() {
    data = await fetchPrintQueues();
  }
  onMount(() => { void load().catch((e) => issue = displayError(e, '无法读取打印机列表')); });

  function edit(q?: PrintQueue) {
    editing = q?.id ?? 0;
    name = q?.name ?? '';
    host = q?.host ?? '';
    port = q?.port ?? 9100;
    driver = q?.driver ?? 'generic-pcl5e';
    note = issue = '';
  }

  async function save(e: SubmitEvent) {
    e.preventDefault();
    if (!data || editing === null || busy) return;
    issue = validateNetTarget(host, port) ?? '';
    if (!issue && port === 631) issue = '此处填写 RAW 打印端口（通常是 9100），不是 IPP 端口 631。';
    if (!issue && (!name.trim() || new TextEncoder().encode(name.trim()).length > 63)) issue = '请输入名称，最多 63 个 UTF-8 字节。';
    if (issue) return;
    busy = true;
    try {
      await updatePrintQueue(data.token, 'save', editing, {name: name.trim(), host: host.trim(), port, driver});
      editing = null;
      note = '配置已保存。';
      await load();
    } catch (e) {
      issue = displayError(e, '无法保存打印机');
    } finally { busy = false; }
  }

  async function remove(q: PrintQueue) {
    if (!data || busy || !window.confirm(`移除「${q.name}」？`)) return;
    busy = true;
    issue = note = '';
    try {
      await updatePrintQueue(data.token, 'delete', q.id);
      if (editing === q.id) editing = null;
      note = '已移除。';
      await load();
    } catch (e) {
      issue = displayError(e, '无法移除打印机');
    } finally { busy = false; }
  }

  async function test() {
    if (busy) return;
    issue = validateNetTarget(host, port) ?? '';
    note = '';
    if (!issue && port === 631) issue = '网络打印机需要 RAW 打印端口，不能使用 IPP 端口 631。';
    if (issue) return;
    busy = true;
    try {
      const result = await testTargetConnection(host.trim(), port);
      if (result.ok) note = `端口可连接${result.detected_model ? ` · ${result.detected_model}` : ''}，不代表驱动匹配。`;
      else issue = targetError(result.error);
    } catch (e) {
      issue = targetError(e instanceof Error ? e.message : '', '测试连接失败');
    } finally { busy = false; }
  }
</script>

{#if data || issue}
  <section class="card card-pad queues">
    <div class="row wrap">
      <h2 class="grow">工作台打印机</h2>
      {#if data}
        <button class="btn" onclick={() => edit()} disabled={busy || networks.length >= data.maxNetwork}>添加网络打印机</button>
        <button class="btn" onclick={() => { issue = ''; void load().catch((e) => issue = displayError(e, '刷新失败')); }} disabled={busy}>刷新</button>
      {/if}
    </div>
    <p class="small muted">{usbSupported ? `可同时保留一台 USB 和最多 ${data?.maxNetwork ?? 4} 台网络打印机。在打印窗口选择目标；不影响下方的 AirPrint 默认打印机，也不改变原有的 USB 9100 入口。` : `最多可添加 ${data?.maxNetwork ?? 4} 台网络打印机。在打印窗口选择目标；不影响下方的 AirPrint 默认打印机。`}</p>
    {#each data?.queues ?? [] as q (q.id)}
      <div class="row wrap queue">
        <div class="grow">
          <b>{q.name}</b>
          <div class="small muted">{q.mode === 'usb' ? 'USB 直连' : `${q.host}:${q.port} · ${driverLabel(q.driver)}`}</div>
        </div>
        {#if q.mode === 'net'}
          <button class="btn" onclick={() => edit(q)} disabled={busy}>编辑</button>
          <button class="btn" onclick={() => remove(q)} disabled={busy}>移除</button>
        {/if}
      </div>
    {/each}
    {#if data && data.queues.length === 0}<p class="muted">{usbSupported ? '未连接支持的 USB 打印机，也未添加网络打印机。' : '尚未添加网络打印机。'}</p>{/if}
    {#if editing !== null && data}
      <form class="queue-form" onsubmit={save}>
        <label class="field">名称<input class="input" required maxlength="63" bind:value={name} disabled={busy} /></label>
        <label class="field">打印机 IP 或主机名<input class="input" required maxlength="63" bind:value={host} disabled={busy} /></label>
        <label class="field">RAW 端口<input class="input" required type="number" min="1" max="65535" bind:value={port} disabled={busy} /></label>
        <label class="field">打印驱动<select class="input" bind:value={driver} disabled={busy}>
          {#each data.drivers as id}<option value={id}>{driverLabel(id)}</option>{/each}
        </select></label>
        <div class="row wrap">
          <button type="button" class="btn" onclick={test} disabled={busy}>测试连接</button>
          <button class="btn primary" disabled={busy}>保存打印机</button>
          <button type="button" class="btn" onclick={() => { editing = null; issue = note = ''; }} disabled={busy}>取消编辑</button>
        </div>
      </form>
    {/if}
    {#if issue}<p class="err" role="alert">{issue}</p>{/if}
    {#if note}<p class="small" role="status">{note}</p>{/if}
  </section>
{/if}

<style>
  .queues {grid-column:1 / -1; min-width:0}
  .queues, .queue-form { display: grid; gap: 12px; }
  .queue { padding-top: 12px; border-top: 1px solid var(--border); overflow-wrap: anywhere; }
  .queue-form { grid-template-columns: repeat(2, minmax(0, 1fr)); }
  .queue-form .row { grid-column: 1 / -1; }
  @media (max-width: 640px) { .queue-form { grid-template-columns: 1fr; } }
</style>
