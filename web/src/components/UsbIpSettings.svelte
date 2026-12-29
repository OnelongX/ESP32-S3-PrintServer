<script lang="ts">
  import { onMount } from 'svelte';
  import { device, hasUsbHost } from '../lib/device.svelte';
  import { requestSettings, SettingsError } from '../lib/settings';
  let { csrf }: { csrf: string } = $props();
  const usbSupported = $derived(hasUsbHost(device));
  let enabled = $state(true);
  let loaded = $state(false);
  let supported = $state(true);
  let busy = $state(false);
  let message = $state('');
  let error = $state(false);
  const url = '/api/settings/usbip';

  async function load() {
    busy = true;
    message = '';
    try {
      const data = await requestSettings<{ enabled: boolean }>(url);
      if (typeof data.enabled !== 'boolean') throw new Error('设置响应格式错误。');
      enabled = data.enabled;
      loaded = true;
      error = false;
    } catch (e) {
      if (e instanceof SettingsError && e.status === 404) supported = false;
      else { message = e instanceof Error ? e.message : '读取失败，请重试。'; error = true; }
    } finally { busy = false; }
  }

  async function save() {
    busy = true;
    message = '';
    try {
      const data = await requestSettings<{ enabled: boolean }>(url, {
        method: 'POST', headers: { 'Content-Type': 'application/x-espprint-settings' },
        body: new URLSearchParams({ token: csrf, enabled: enabled ? '1' : '0' }),
      });
      if (typeof data.enabled !== 'boolean') throw new Error('保存结果未知，请重新读取设置确认。');
      enabled = data.enabled;
      message = '设置已生效。';
      error = false;
    } catch (e) {
      message = e instanceof Error ? e.message : '保存失败，请重新读取设置。';
      loaded = false;
      error = true;
    } finally { busy = false; }
  }
  onMount(() => { if (hasUsbHost(device)) void load(); });
</script>

{#if supported && usbSupported}
  <section class="card card-pad" aria-labelledby="usbip-settings-heading">
    <h2 id="usbip-settings-heading">虚拟 USB 自动切换</h2>
    <p class="muted small">默认开启，TCP 3240。电脑端占用期间，本机打印/扫描会排队等待（最长约 90 秒）；断开电脑端连接后自动恢复。设置保存后立即生效。</p>
    <form onsubmit={(event) => { event.preventDefault(); void save(); }}>
      <label><input type="checkbox" bind:checked={enabled} disabled={!loaded || busy} />启用虚拟 USB</label>
      <div class="row wrap">
        <button class="btn primary" disabled={!loaded || busy}>{busy ? '正在处理…' : '保存虚拟 USB 设置'}</button>
        <button class="btn" type="button" disabled={busy} onclick={load}>重新读取虚拟 USB 设置</button>
        <a href="#/printer">查看连接状态</a>
      </div>
    </form>
    {#if message}<p role={error ? 'alert' : 'status'}>{message}</p>{/if}
    <p class="muted small">关闭会断开当前透传会话。电脑持续挂载期间，本地 USB 作业最多等待 90 秒。</p>
  </section>
{/if}

<style>
  section, form { display: grid; gap: 12px; }
  h2, p { margin: 0; }
  label { display: flex; align-items: center; gap: 8px; }
</style>
