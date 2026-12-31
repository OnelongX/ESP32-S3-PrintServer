<script lang="ts">
  import { onMount } from 'svelte';
  import { requestSettings, SettingsError } from '../lib/settings';

  type SlotInfo = {
    active: boolean;
    version: number;
    drivers: number;
    rules: number;
    sha256: string;
  };
  type DriverPackStatus = {
    format: string;
    fleet: SlotInfo;
    device: SlotInfo;
    activeDriver: string;
    packDriver: boolean;
  };

  let status = $state<DriverPackStatus | null>(null);
  let loading = $state(true);
  let busy = $state(false);
  let scope = $state<'device' | 'fleet'>('device');
  let note = $state('');
  let isError = $state(false);
  let fileInput = $state<HTMLInputElement | null>(null);
  let unavailable = $state(false);

  async function refresh() {
    loading = true;
    unavailable = false;
    try {
      status = await requestSettings<DriverPackStatus>('/api/settings/driver-pack');
    } catch (err) {
      if (err instanceof SettingsError && err.status === 404) {
        unavailable = true;
      } else {
        isError = true;
        note = err instanceof Error ? err.message : '读取驱动包状态失败。';
      }
    } finally {
      loading = false;
    }
  }

  onMount(() => { void refresh(); });

  async function uploadPack(event: Event) {
    const input = event.currentTarget as HTMLInputElement;
    const file = input.files?.[0];
    input.value = '';
    if (!file || busy) return;
    note = '';
    isError = false;

    const maxBytes = scope === 'device' ? 2048 : 4096;
    if (file.size < 80 || file.size > maxBytes) {
      isError = true;
      note = `文件大小无效（需 80–${maxBytes} 字节，当前 ${file.size} 字节）。`;
      return;
    }

    const buf = await file.arrayBuffer();
    const bytes = new Uint8Array(buf);
    if (bytes[0] !== 0x4f || bytes[1] !== 0x50 || bytes[2] !== 0x44 || bytes[3] !== 0x31) {
      isError = true;
      note = '不是有效的 OPD1 签名驱动包（文件头需为 OPD1）。';
      return;
    }

    busy = true;
    try {
      status = await requestSettings<DriverPackStatus>(
        `/api/settings/driver-pack?scope=${scope}`,
        {
          method: 'POST',
          headers: { 'Content-Type': 'application/octet-stream' },
          body: bytes,
        },
      );
      note = scope === 'device'
        ? `已安装单机覆盖驱动包 v${status.device.version}。`
        : `已安装车队驱动包 v${status.fleet.version}。`;
    } catch (err) {
      isError = true;
      note = err instanceof Error ? err.message : '导入驱动包失败。';
    } finally {
      busy = false;
    }
  }

  async function clearDeviceOverride() {
    if (busy || !status?.device.active) return;
    if (!window.confirm('确定清除单机覆盖驱动包？清除后将回退到车队驱动包或内置驱动。')) return;
    busy = true;
    note = '';
    isError = false;
    try {
      status = await requestSettings<DriverPackStatus>('/api/settings/driver-pack?scope=device', {
        method: 'DELETE',
      });
      note = '已清除单机覆盖驱动包。';
    } catch (err) {
      isError = true;
      note = err instanceof Error ? err.message : '清除失败，请稍后重试。';
    } finally {
      busy = false;
    }
  }

  function formatSlot(slot: SlotInfo): string {
    if (!slot.active) return '未安装';
    const shortSha = slot.sha256 ? ` · ${slot.sha256.slice(0, 12)}` : '';
    return `v${slot.version}（${slot.drivers} 驱动 / ${slot.rules} 规则${shortSha}）`;
  }
</script>

{#if !unavailable}
<section class="card card-pad" aria-labelledby="drvpack-heading">
  <div class="row wrap">
    <h2 id="drvpack-heading" class="grow">本地驱动包（OPD1）</h2>
    <button type="button" class="btn ghost" disabled={loading || busy} onclick={() => void refresh()}>刷新</button>
  </div>
  <p class="muted small">离线导入 ECDSA 签名的 OPD1 驱动包，可在不刷写固件的情况下扩展机型匹配与本地渲染参数。</p>

  {#if loading && !status}
    <p role="status" class="muted small">正在读取驱动包状态…</p>
  {:else if status}
    <div class="slot-grid">
      <div class="slot-item">
        <span class="muted small">车队通用包</span>
        <strong>{formatSlot(status.fleet)}</strong>
      </div>
      <div class="slot-item">
        <span class="muted small">单机覆盖包</span>
        <strong>{formatSlot(status.device)}</strong>
      </div>
      <div class="slot-item">
        <span class="muted small">当前匹配驱动</span>
        <strong>
          {status.activeDriver || '无'}
          {#if status.packDriver}<span class="tag">驱动包</span>{/if}
        </strong>
      </div>
    </div>

    <div class="row wrap controls">
      <label class="scope-pick">
        <span class="muted small">导入目标</span>
        <select class="input" bind:value={scope} disabled={busy}>
          <option value="device">单机覆盖（≤ 2 KB）</option>
          <option value="fleet">车队通用（≤ 4 KB）</option>
        </select>
      </label>
      <input
        bind:this={fileInput}
        type="file"
        accept=".opd1,.bin,application/octet-stream"
        class="sr-only"
        onchange={uploadPack}
      />
      <button type="button" class="btn primary" disabled={busy} onclick={() => fileInput?.click()}>
        {busy ? '正在导入…' : '导入签名驱动包 (.opd1/.bin)'}
      </button>
      {#if status.device.active}
        <button type="button" class="btn ghost" disabled={busy} onclick={clearDeviceOverride}>
          清除单机覆盖
        </button>
      {/if}
    </div>
  {/if}

  {#if note}
    <p role={isError ? 'alert' : 'status'} class="small">{note}</p>
  {/if}
</section>
{/if}

<style>
  .slot-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(180px, 1fr)); gap: 10px; }
  .slot-item { display: grid; gap: 3px; padding: 10px 12px; border: 1px solid var(--border); border-radius: 10px; min-width: 0; }
  .slot-item strong { overflow-wrap: anywhere; font-size: 14px; }
  .tag { display: inline-block; margin-left: 6px; padding: 1px 6px; border-radius: 6px; font-size: 12px; background: var(--accent-soft); color: var(--accent); font-weight: 600; }
  .controls { align-items: end; gap: 10px; }
  .scope-pick { display: grid; gap: 4px; }
  .sr-only { position: absolute; width: 1px; height: 1px; overflow: hidden; clip: rect(0 0 0 0); white-space: nowrap; }
</style>
