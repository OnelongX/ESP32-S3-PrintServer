<script lang="ts">
  import { onMount } from 'svelte';
  import { conversionOffer, setSystemPrint, type ConversionOffer } from '../lib/cups';

  let { externalOffer, onOffer }: { externalOffer?: ConversionOffer; onOffer?: (next: ConversionOffer) => void } = $props();
  let offer = $state<ConversionOffer>({ ready: false });
  let pending = $state(false);
  let message = $state('');
  let serial = 0;
  const seconds = $derived(offer.systemRemaining ?? 0);

  $effect(() => {
    if (externalOffer !== undefined && !pending) {
      if (offer.ticket !== externalOffer.ticket) message = '';
      offer = externalOffer;
    }
  });

  async function refresh() {
    if (pending) return;
    const revision = ++serial;
    try {
      const next = await conversionOffer(AbortSignal.timeout(4000));
      if (revision === serial) {
        if (offer.ticket !== next.ticket) message = '';
        offer = next;
        onOffer?.(next);
      }
    } catch {
      if (revision === serial) {
        offer = { ready: false };
        onOffer?.(offer);
      }
    }
  }

  async function toggle() {
    if (pending || !offer.ticket) return;
    pending = true;
    message = '';
    ++serial;
    try {
      offer = await setSystemPrint(offer.ticket, !seconds, AbortSignal.timeout(6000));
      onOffer?.(offer);
    } catch {
      message = '授权状态已变化，请核对当前状态再操作。';
      pending = false;
      await refresh();
    } finally {
      pending = false;
    }
  }

  onMount(() => {
    if (externalOffer !== undefined) return;
    void refresh();
    const timer = setInterval(() => void refresh(), 10000);
    return () => { ++serial; clearInterval(timer); };
  });
</script>

{#if offer.systemAvailable && offer.ticket}
  <section class="card card-pad system-print">
    <div>
      <strong>手机系统打印 · 在线转换</strong>
      <p class="small">授权后，来自本机 IP 的下一份 AirPrint 或 Android 打印页面会加密上传到服务器转换。共享 IP 时，请勿授权。</p>
      <p class="muted small">主 USB 打印机 · 单面 A4 · URF / PWG · 最多 8 页、30 MiB</p>
      <p aria-live="polite" class="small">{message || (seconds ? '请在本机打开系统打印，选择 OnePrint。授权剩余约 ' + Math.ceil(seconds / 60) + ' 分钟。' : '授权有效期 5 分钟，仅限一次。')}</p>
    </div>
    <button type="button" class="btn" class:primary={!seconds} disabled={pending} onclick={toggle}>
      {pending ? '正在确认…' : seconds ? '撤销授权' : '授权下一次系统打印'}
    </button>
  </section>
{/if}

<style>
  .system-print { grid-column: 1 / -1; display: flex; align-items: center; justify-content: space-between; flex-wrap: wrap; gap: 1rem; }
  .system-print div { flex: 1 1 20rem; }
  .system-print p { margin: .4rem 0 0; line-height: 1.6; }
</style>
