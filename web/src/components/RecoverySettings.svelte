<script lang="ts">
  import { requestSettings, SettingsError } from '../lib/settings';
  let { csrf }: { csrf: string } = $props();
  let busy = $state(false);
  let message = $state('');
  let error = $state(false);

  async function recover() {
    if (!confirm('清除 Wi-Fi、云端登记、USB/IP 开关和驱动设置，然后重启进入配网热点？此操作不可撤销。')) return;
    busy = true;
    message = '';
    error = false;
    try {
      await requestSettings('/api/settings/recovery', {
        method: 'POST',
        headers: { 'Content-Type': 'application/x-espprint-settings' },
        body: `${csrf}\nrecovery`,
      });
      message = '设置已清除，设备即将重启并进入配网热点。';
    } catch (e) {
      message = e instanceof SettingsError ? e.message : '恢复请求失败，请重试。';
      error = true;
    } finally {
      busy = false;
    }
  }
</script>

<section class="card card-pad" aria-labelledby="recovery-heading">
  <h2 id="recovery-heading">恢复设置</h2>
  <p class="muted small">
    清除 Wi-Fi 凭据、云端登记、USB/IP 开关和驱动档案，然后重启进入配网热点；重新配网后设备会重新注册。
    不会改动固件分区和 OTA 信任链。
  </p>
  {#if message}
    <p role="status" class:error>{message}</p>
  {/if}
  <button class="btn" type="button" disabled={busy} onclick={recover}>
    {busy ? '正在清除…' : '清除设置并重启'}
  </button>
</section>
