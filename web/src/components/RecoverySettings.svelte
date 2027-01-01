<script lang="ts">
  import { requestSettings, SettingsError } from '../lib/settings';
  let { csrf }: { csrf: string } = $props();
  let busy = $state(false);
  let message = $state('');
  let error = $state(false);

  let clearPrinterFw = $state(false);
  let factoryArmed = $state(false);
  let factoryBusy = $state(false);
  let factoryMessage = $state('');
  let factoryError = $state(false);

  async function recover() {
    if (!confirm('清除 Wi-Fi、网络队列和驱动覆盖等设置，保留设备登记与管理密码，然后重启进入配网热点？此操作不可撤销。')) return;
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

  async function factoryReset() {
    factoryBusy = true;
    factoryMessage = '';
    factoryError = false;
    try {
      await requestSettings('/api/settings/factory-reset', {
        method: 'POST',
        headers: { 'Content-Type': 'application/x-espprint-settings' },
        body: new URLSearchParams({
          token: csrf,
          confirm: 'FACTORY-RESET',
          clear_printer_fw: clearPrinterFw ? '1' : '0',
        }).toString(),
      });
      factoryArmed = false;
      factoryMessage = '已完成交付清机，设备正在重启进入出厂配网热点；待重启完成后即可断电装箱交付。';
    } catch (e) {
      factoryMessage = e instanceof SettingsError ? e.message : '恢复出厂设置请求失败，请重试。';
      factoryError = true;
    } finally {
      factoryBusy = false;
    }
  }
</script>

<section class="card card-pad" aria-labelledby="recovery-heading">
  <h2 id="recovery-heading">恢复设置</h2>
  <p class="muted small">
    清除 Wi-Fi 凭据、远程打印开关、网络队列和驱动覆盖等运行设置，然后重启进入配网热点；保留云端设备登记与签名密钥、已修改的热点密码与管理员密码，适合日常重新配网或故障排查。不会改动固件分区和 OTA 信任链。
  </p>
  {#if message}
    <p role="status" class:error>{message}</p>
  {/if}
  <button class="btn" type="button" disabled={busy || factoryBusy} onclick={recover}>
    {busy ? '正在清除…' : '清除设置并重启'}
  </button>
</section>

<section class="card card-pad factory" aria-labelledby="factory-reset-heading">
  <div class="row wrap">
    <h2 id="factory-reset-heading" class="grow">恢复出厂设置（交付清机）</h2>
    <span class="tag">出厂交付专用</span>
  </div>
  <p class="muted small">
    用于测试完成后一键清机交付客户。将彻底擦除本机全部配置与测试痕迹，并自动重启进入出厂默认配网热点：
  </p>
  <ul class="small muted list">
    <li>Wi-Fi 凭据、静态 IP、自定义名称与打印／扫描白名单</li>
    <li>工作台管理员密码（恢复出厂未启用状态）与自定义配网热点密码（恢复出厂默认密码）</li>
    <li>云端登记、远程打印绑定与设备密钥、网络打印／扫描队列、崩溃转储日志</li>
    <li>保留当前运行的应用固件版本与 OTA 签名信任链</li>
  </ul>
  <label class="check">
    <input type="checkbox" bind:checked={clearPrinterFw} disabled={factoryBusy} />
    <span>同时清空已预置的 HP 冷启动打印机固件槽（.dl）</span>
  </label>
  <p class="muted small hint">
    默认不勾选：保留测试阶段已写入的 HP LaserJet 1020 / 1018 / P1005 等冷启动固件，客户插上打印机即可即插即用；如需彻底清空固件槽请勾选。
  </p>
  <p class="muted small hint">
    提示：设备开机空闲时，也可直接长按板载 BOOT 键满 10 秒（待状态灯呈白色快闪后松手），无需登录网页即可盲操清机（默认保留已预置的 HP 冷启动固件）。
  </p>
  {#if factoryMessage}
    <p role={factoryError ? 'alert' : 'status'} class:error={factoryError}>{factoryMessage}</p>
  {/if}
  {#if !factoryArmed}
    <div>
      <button class="btn danger" type="button" disabled={busy || factoryBusy}
        onclick={() => { factoryArmed = true; factoryMessage = ''; factoryError = false; }}>
        准备恢复出厂设置
      </button>
    </div>
  {:else}
    <div class="confirm-box" role="region" aria-label="确认恢复出厂设置">
      <p class="small">
        确认立即执行交付清机？设备将擦除全部配置与管理密码，并自动重启进入出厂默认配网热点（OnePrint-Setup-XXXXXX）。待设备重启进入配网状态后即可断电装箱交付。
      </p>
      <div class="row wrap">
        <button class="btn danger-solid" type="button" disabled={factoryBusy} onclick={factoryReset}>
          {factoryBusy ? '正在清机并重启…' : '确认清机并重启'}
        </button>
        <button class="btn" type="button" disabled={factoryBusy} onclick={() => (factoryArmed = false)}>
          取消
        </button>
      </div>
    </div>
  {/if}
</section>

<style>
  .factory { display: grid; gap: 10px; min-width: 0; }
  .tag {
    font-size: 12px;
    font-weight: 600;
    padding: 3px 9px;
    border-radius: 999px;
    background: var(--accent-soft);
    color: var(--accent);
    white-space: nowrap;
  }
  .list { margin: 0; padding-left: 18px; display: grid; gap: 4px; overflow-wrap: anywhere; }
  .check { display: inline-flex; gap: 8px; align-items: flex-start; min-height: 32px; cursor: pointer; }
  .check input { margin-top: 3px; flex: none; }
  .hint { margin: 0; overflow-wrap: anywhere; }
  .confirm-box {
    border: 1px solid var(--danger, #c62828);
    border-radius: 12px;
    padding: 12px 14px;
    display: grid;
    gap: 10px;
    background: color-mix(in srgb, var(--danger, #c62828) 6%, transparent);
    min-width: 0;
  }
  .confirm-box p { margin: 0; overflow-wrap: anywhere; }
  .danger { color: var(--danger, #c62828); border-color: color-mix(in srgb, var(--danger, #c62828) 45%, var(--border)); }
  .danger-solid { background: var(--danger, #c62828); border-color: var(--danger, #c62828); color: #fff; }
  .error { color: var(--danger, #c62828); }
</style>
