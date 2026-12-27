<script lang="ts">
  import { onMount } from 'svelte';
  import Lightbulb from '@lucide/svelte/icons/lightbulb';
  import { requestSettings, SettingsError } from '../lib/settings';

  let { detail = false }: { detail?: boolean } = $props();
  type Light = { token: string; enabled: boolean };
  const url = '/api/settings/led';
  let light = $state<Light | null>(null);
  let busy = $state(true);
  let login = $state(false);
  let error = $state('');

  let pending = $state<boolean | null>(null);

  async function read() {
    const data = await requestSettings<Light>(url);
    if (!data.token || typeof data.enabled !== 'boolean') throw new Error();
    return data;
  }

  async function update(change = false) {
    if (change && (busy || !light)) return;
    busy = true;
    login = false;
    error = '';
    pending = change && light ? !light.enabled : null;
    try {
      if (pending === null || !light) {
        light = await read();
        return;
      }
      // Keep the absolute target even when the previous reply was lost.
      const target = pending;
      let current: Light = light;
      for (let attempt = 0; attempt < 2; ++attempt) {
        try {
          const result = await requestSettings<Light>(url, {
            method: 'POST',
            headers: { 'Content-Type': 'application/x-espprint-settings' },
            body: new URLSearchParams({ token: current.token, enabled: target ? '1' : '0' }).toString(),
          });
          if (result.token && result.enabled === target) {
            light = result;
            return;
          }
        } catch (e) {
          if (e instanceof SettingsError && ![0,408,429,502,503,504].includes(e.status)) throw e;
        }
        current = await read();
        light = current;
        if (current.enabled === target) return;
        if (!attempt) await new Promise(resolve => setTimeout(resolve, 350));
      }
      error = '未能切换，请稍后重试';
    } catch (err) {
      light = null;
      login = err instanceof SettingsError && [401,403].includes(err.status);
      error = change ? '保存结果待确认' : '读取失败';
    } finally {
      pending = null;
      busy = false;
    }
  }

  onMount(() => { void update(); });
</script>

<div class="light" class:detail>
  <span class="label"><Lightbulb size={18} aria-hidden="true" /><span>RGB 状态灯{#if detail}<small>通过灯光显示打印桥的工作状态</small>{/if}</span></span>
  {#if login}
    <a href="#/settings/access">登录管理员</a>
  {:else if error && !light}
    <button type="button" class="retry" onclick={() => update()}>{error} · 重新读取</button>
  {:else if light}
    <button type="button" role="switch" aria-label="RGB 状态灯" aria-checked={pending ?? light.enabled} aria-busy={busy}
      disabled={busy} onclick={() => update(true)}>
      <span class="sr-only" aria-live="polite">{busy ? '保存中…' : light.enabled ? '已开启' : '已关闭'}</span>
      <i aria-hidden="true"></i>
    </button>
    {#if error}<small role="alert">{error}</small>{/if}
  {:else}
    <span role="status">读取中…</span>
  {/if}
</div>

<style>
  .light, .label, button { display: flex; align-items: center; gap: 8px; }
  .light { justify-content: space-between; flex-wrap: wrap; min-height: 44px; font-size: .88rem; }
  .label { font-weight: 600; }
  button, a { background: none; border: 0; padding: 0; color: var(--accent); font: inherit; min-height: 44px; cursor: pointer; }
  a { display: inline-flex; align-items: center; }
  .retry { text-decoration: underline; text-underline-offset: 3px; }
  button[role="switch"] { touch-action: manipulation; min-width: 48px; justify-content: center; }
  button:disabled { cursor: wait; opacity: .7; }
  i { width: 44px; height: 24px; border-radius: 14px; padding: 3px; background: #78848b; }
  i::before { content: ''; display: block; width: 18px; height: 18px; border-radius: 50%; background: white; }
  [aria-checked="true"] i { background: var(--accent); }
  [aria-checked="true"] i::before { transform: translateX(20px); }
  .label {font-size:14px;font-weight:500}
  .detail .label {font-weight:600;font-size:15px}
  .detail .label :global(svg) {color:var(--accent);background:var(--accent-soft);width:38px;height:38px;padding:9px;border-radius:12px}
  small{display:block;margin-top:3px;color:var(--muted);font-weight:400;font-size:12px}
  @media (prefers-reduced-motion: no-preference) {
    i::before { transition: transform .15s ease; }
  }
</style>
