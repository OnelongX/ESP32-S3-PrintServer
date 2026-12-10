<script lang="ts">
  import { onMount } from 'svelte';
  import { requestSettings } from '../lib/settings';

  type CloudSettings = { enabled?: boolean; flags: number; online?: boolean; autoRegistration?: boolean; autoManaged?: boolean; registration?: string; deviceRef?: string; cloudLink?: string; lastCloudSuccessAgo?: number };

  let { csrf }: { csrf: string } = $props();
  let enabled = $state(false);
  let online = $state(false);
  let flags = $state(0);
  let automatic = $state(false);
  let autoManaged = $state(false);
  let registration = $state('');
  let deviceRef = $state('');
  let cloudLink = $state('');
  let lastSuccess = $state(-1);
  const linkNotes: Record<string, string> = {
    wifi_offline: '设备尚未连接 Wi-Fi，联网后自动重试。',
    waiting_time: '正在等待网络校时，以便验证云端 HTTPS。',
    unreachable: '本次无法联系云服务，设备会自动重试。',
    rejected: '本次云请求未被接受，设备会自动重试。',
    local_error: '设备暂未能完成本次云同步，稍后自动重试。',
  };
  let enableOta = $state(false);
  let enableProfile = $state(false);
  let code = $state('');
  let method = $state<'signed' | 'physical'>('signed');
  let request = $state('');
  let grant = $state('');
  let rotate = $state(false);
  const permissions = $derived(1 | (enableOta ? 2 : 0) | (enableProfile ? 4 : 0));
  const scope = $derived(permissions | (rotate ? 8 : 0));
  const requestMatches = $derived(request.startsWith(`OPCLD001:${scope}:`));
  const canAuthorize = $derived(method === 'physical'
    ? /^\d{8}$/.test(code)
    : requestMatches && /^[0-9a-f]{128}$/i.test(grant.trim()));
  let token = $state('');
  let enrollment = $state('');
  let note = $state('');
  let busy = $state(false);
  let available = $state(false);
  let reachable = $state(true);
  let revision = 0;
  let retryRefresh = $state<() => void>(() => {});

  onMount(() => {
    let live = true;
    let inFlight = false;

    async function refresh() {
      if (busy || inFlight) return;
      inFlight = true;
      const startedAt = revision;
      try {
        const data = await requestSettings<CloudSettings>('/api/settings/cloud');
        if (!live || busy || startedAt !== revision) return;
        if (!available || autoManaged !== !!data.autoManaged) {
          enableOta = !!(data.flags & 2);
          enableProfile = !!(data.flags & 4);
        }
        enabled = typeof data.enabled === 'boolean' ? data.enabled : !!(data.flags & 1);
        flags = data.flags;
        online = data.online === true;
        automatic = data.autoRegistration === true;
        autoManaged = data.autoManaged === true;
        registration = data.registration || '';
        deviceRef = data.deviceRef || '';
        cloudLink = data.cloudLink || '';
        lastSuccess = Number.isSafeInteger(data.lastCloudSuccessAgo) ? data.lastCloudSuccessAgo! : -1;
        available = true;
        reachable = true;
      } catch {
        if (live && !busy && startedAt === revision) reachable = false;
      } finally {
        inFlight = false;
      }
    }

    retryRefresh = () => { void refresh(); };
    void refresh();
    const timer = setInterval(refresh, 10000);
    return () => {
      live = false;
      clearInterval(timer);
    };
  });

  function post(command: string) {
    return fetch('/api/settings/cloud', {
      method: 'POST',
      cache: 'no-store',
      signal: AbortSignal.timeout(8000),
      headers: {
        'Content-Type': 'application/x-espprint-settings',
        ...(token ? { Authorization: `Bearer ${token}` } : {}),
      },
      body: `${csrf}\n${command}`,
    }).catch(() => {
      throw new Error('保存响应中断或超时，保存结果未知。请重新读取设置确认后再操作。');
    });
  }

  async function createRequest() {
    revision++;
    busy = true;
    request = '';
    grant = '';
    note = '';
    try {
      const response = await post('challenge');
      if (!response.ok) throw new Error('未能生成授权申请，请稍后再试。');
      const data = await response.json();
      if (!/^[a-f0-9]{64}$/.test(data.challenge)) throw new Error('设备返回了无效的授权申请。');
      request = `OPCLD001:${scope}:${data.challenge}`;
      note = `申请剩余约 ${data.expiresIn} 秒，请把申请码交给管理员签发。`;
    } catch (error) {
      note = error instanceof Error ? error.message : '未能生成授权申请。';
    } finally {
      busy = false;
    }
  }

  async function savePermissions() {
    revision++;
    busy = true;
    note = '';
    try {
      const response = await post(`permissions\n${permissions}`);
      if (response.status === 503) throw new Error('设备正在同步或维护，请保留当前输入，稍后重试。');
      if (!response.ok) throw new Error(response.status === 401 || response.status === 403
        ? '管理授权已失效，请重新登录并核对管理口令。' : '未能保存权限，请稍后重试。');
      flags = permissions;
      token = '';
      note = '远程权限已保存。';
    } catch (error) {
      note = error instanceof Error ? error.message : '未能保存权限。';
    } finally {
      busy = false;
    }
  }

  async function change(action: 'on' | 'off' | 'authorize') {
    if (action === 'authorize' && rotate && !confirm('换发后旧登记码失效，设备需在云管理重新绑定。确定换发？')) return;
    revision++;
    busy = true;
    note = '';
    try {
      const proof = method === 'signed' ? `grant:${grant.trim().toLowerCase()}` : code;
      const command = action === 'authorize' ? `${rotate ? 'rotate\n' : ''}${permissions}\n${proof}` : action;
      const response = await post(command);
      if (response.status === 503) {
        throw new Error('设备正在同步或维护，请保留当前输入，稍后重试。');
      }
      if (!response.ok) {
        throw new Error(action === 'authorize' && method === 'signed' && response.status === 403
          ? '授权失败：请核对签名、权限和管理口令；申请过期或已用过时，请重新生成。'
          : '保存失败，请核对管理口令或授权码，刷新状态后再试。');
      }
      const data = await response.json();
      request = '';
      grant = '';
      code = '';
      token = '';
      enabled = action !== 'off';
      flags = action === 'authorize' ? data.flags : 0;
      enableOta = !!(flags & 2);
      enableProfile = !!(flags & 4);
      online = false;
      autoManaged = false;
      registration = enabled ? 'waiting' : 'off';
      cloudLink = '';
      lastSuccess = -1;
      enrollment = data.enrollment || '';
      note = action === 'off' ? '云支持已关闭。'
        : action === 'on' ? (automatic ? '云支持已开启，设备会自动申请登记。' : '云支持已开启，完成授权和绑定后即可联网。')
        : rotate ? '登记码已换发。请在云管理用新码替换原设备的登记。'
        : '设备已授权，请在云管理使用自动生成的登记码完成绑定。';
      rotate = false;
    } catch (error) {
      note = error instanceof Error ? error.message : '操作失败';
    } finally {
      busy = false;
    }
  }
</script>

{#if available}
  <section class="card card-pad cloud">
    <h2>云适配与远程支持</h2>
    <p class="muted small">
      {automatic ? '设备联网后会自动申请登记，无需输入或复制登记码。管理员确认前不会上传诊断。' : '云支持默认开启，可随时关闭。首次授权后自动生成设备登记码。'}
      登记成功后只上报固件、型号、驱动和结构化诊断；文档仅在你确认在线转换时发送。
    </p>
    <p class="muted small">
      在线转换会把本次所选页面发送到 oneprint.cloud 临时处理；共享局域网请同时配置管理口令或 IP/MAC 白名单，CUPS 打印只接受可信来源。
    </p>
    <p>
      状态：{!reachable
        ? '本地设备暂时无法访问'
        : !enabled ? '已关闭'
        : registration === 'revoked' ? '云端已撤销此设备'
        : registration === 'pending' ? '已自动申请登记，等待管理员确认'
        : flags & 1
          ? online
            ? '最近一次上报成功'
            : '已授权，等待云端登记或连接'
          : automatic ? '已开启，等待联网登记' : '已开启，待授权与绑定'}
    </p>
    {#if reachable && enabled && linkNotes[cloudLink]}<p class="muted small">{linkNotes[cloudLink]}</p>{/if}
    {#if reachable && enabled && lastSuccess >= 0}
      <p class="muted small">上次收到云端回复：{lastSuccess < 60 ? `${lastSuccess} 秒前` : `约 ${Math.floor(lastSuccess / 60)} 分钟前`}</p>
    {/if}
    {#if automatic && enabled && deviceRef}<p class="muted small">云设备编号：<code>{deviceRef}</code></p>{/if}
    <div class="row wrap">
      {#if enabled}
        <button class="btn" disabled={busy || !reachable} onclick={() => change('off')}>关闭云支持</button>
      {:else}
        <button class="btn primary" disabled={busy || !reachable} onclick={() => change('on')}>开启云支持</button>
      {/if}
    </div>
    {#if enabled && autoManaged}
    <label><input type="checkbox" bind:checked={enableOta} disabled={busy} /> 允许安装经过签名的固件</label>
    <label><input type="checkbox" bind:checked={enableProfile} disabled={busy} /> 允许下发经过签名的打印机适配配置</label>
    <div><button class="btn" onclick={savePermissions} disabled={busy || !reachable || flags === permissions}>保存远程权限</button></div>
    {/if}
    {#if enabled}
    <details open={!automatic} class="advanced">
    <summary>旧版手动授权与换发登记码</summary>
    <div class="cloud legacy">
    <label>
      <input type="checkbox" bind:checked={enableOta} disabled={busy} />
      允许设备空闲时安装经过签名的指定固件
    </label>
    <label>
      <input type="checkbox" bind:checked={enableProfile} disabled={busy} />
      允许下发经过签名且匹配设备身份的打印机适配配置
    </label>
    <label>
      授权方式
      <select class="input" bind:value={method} disabled={busy} onchange={() => { rotate = false; request = ''; grant = ''; }}>
        <option value="signed">网页签名授权（无需按键或串口）</option>
        <option value="physical">现场一次性授权码</option>
      </select>
    </label>
    {#if method === 'signed'}
      <label><input type="checkbox" bind:checked={rotate} disabled={busy} /> 换发设备登记码</label>
      {#if rotate}<p class="muted small">新码由设备随机生成。旧码会失效，需要重新绑定。</p>{/if}
      <p class="muted small">选择权限后生成申请码，交给管理员签发，再把签名粘贴到下方。申请最多有效 10 分钟，只适用于本机和所选权限。</p>
      <div><button class="btn" disabled={busy || !reachable} onclick={createRequest}>生成授权申请</button></div>
      {#if requestMatches}
        <label>
          授权申请码（点击可全选复制）
          <input class="input" readonly value={request} onclick={(e) => e.currentTarget.select()} />
        </label>
        <label>
          管理员签名
          <input class="input" maxlength="128" spellcheck="false" bind:value={grant} autocomplete="off" />
        </label>
      {/if}
    {:else}
      <p class="muted small">请在设备空闲时长按 BOOT 约 4 秒后松开，并从串口读取一次性授权码。</p>
      <label>
        一次性授权码
        <input class="input" maxlength="8" inputmode="numeric" bind:value={code} autocomplete="off" />
      </label>
    {/if}
    <div class="row wrap">
      <button class="btn primary" disabled={busy || !reachable || !canAuthorize} onclick={() => change('authorize')}>
        {rotate ? '授权并换发登记码' : '授权并获取登记码'}
      </button>
    </div>
    {#if enrollment}<label>设备登记码（点击可全选复制）<input class="input" readonly value={enrollment} onclick={(e) => e.currentTarget.select()} /></label>{/if}
    </div>
    </details>
    {/if}
    <label>
      管理口令（如已配置）
      <input class="input" type="password" bind:value={token} autocomplete="off" disabled={busy} />
    </label>
    {#if note}<p role="status">{note}</p>{/if}
  </section>
{:else}
  <section class="card card-pad cloud">
    <h2>云适配与远程支持</h2>
    <p role={reachable ? 'status' : 'alert'}>{reachable ? '正在读取云支持设置…' : '暂时无法读取云支持设置，设备会自动重试。'}</p>
    {#if !reachable}<div><button class="btn" onclick={retryRefresh}>重试读取云支持设置</button></div>{/if}
  </section>
{/if}

<style>
  .cloud { display: grid; gap: 12px; min-width: 0; }
  .legacy { padding-top: 12px; }
  .cloud label { display: grid; gap: 6px; }
  .cloud label:has(input[type='checkbox']) { display: flex; align-items: center; }
</style>
