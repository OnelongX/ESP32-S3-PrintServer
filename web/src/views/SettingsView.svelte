<script lang="ts">
  import { onMount } from 'svelte';
  import HealthCard from '../components/HealthCard.svelte';
  import CloudSupport from '../components/CloudSupport.svelte';
  import UsbIpSettings from '../components/UsbIpSettings.svelte';
  import RecoverySettings from '../components/RecoverySettings.svelte';
  import { device } from '../lib/device.svelte';

  type Network = { token: string; mode: 'dhcp' | 'static'; name: string; hostname: string; ip: string; mask: string; gateway: string; dns: string; defaultHostname: string };
  type Permissions = { name: string; print: boolean; scan: boolean };
  type Rule = Permissions & { kind: 'ip' | 'mac'; address: string };
  type AccessReply = { token: string; enabled: boolean; setupOnly?: boolean; currentMac?: string; devices: (Permissions & { ip?: string; mac?: string })[] };
  type Access = Omit<AccessReply, 'devices'> & { devices: Rule[] };
  const macPattern = /^[0-9a-f]{2}([:-])(?:[0-9a-f]{2}\1){4}[0-9a-f]{2}$/i;
  const normalizeMac = (value: string) => value.trim().replaceAll('-', ':').toUpperCase();
  const limit = 12;
  const networkUrl = '/api/settings/network';
  const accessUrl = '/api/settings/access';
  const messages: Record<string, string> = {
    admin_required: '请先在设备设置中登录管理员账户。',
    admin_password_invalid: '管理员密码不正确。',
    admin_throttled: '请求过于频繁，请等待几秒再试。',
    admin_password_format: '密码需要 16–63 个可打印 ASCII 字符。',
    invalid_network: '请检查名称格式、IP、掩码和网关。静态 IP 必须与网关同网段，且不能与网关或配网地址相同。',
    access_setup_only: 'USB/IP 模式下，只能在设备配网热点中修改白名单。',
    invalid_access: '请检查是否有重复或无效的 IP / MAC。每台设备需填写名称，并至少选择一种权限；开启时至少添加一台设备。',
    busy: '打印桥正在工作或更新固件，请空闲后再保存。',
    save_failed: '设备未能保存设置，请稍后重试。',
    network_unavailable: '暂时无法读取网络配置，请稍后重试。',
  };
  type Admin = { enabled: boolean; authenticated: boolean; available: boolean; csrf: string };
  let admin = $state<Admin | null>(null);
  let adminPassword = $state('');
  let adminConfirm = $state('');
  let adminNote = $state('');
  let adminBusy = $state(false);
  const adminUrl = '/api/settings/admin';
  let network = $state<Network | null>(null);
  let access = $state<Access | null>(null);
  let loading = $state(true);
  let savingNetwork = $state(false);
  let savingAccess = $state(false);
  let loadError = $state('');
  let networkNote = $state('');
  let accessNote = $state('');
  let networkError = $state(false);
  let accessError = $state(false);
  let reconnect = $state('');
  let restarting = $state(false);
  const byteSize = (text: string) => new TextEncoder().encode(text).length;

  async function api<T>(url: string, fields?: Record<string, string>): Promise<T> {
    const reply = await fetch(url, fields ? {
      method: 'POST', headers: { 'Content-Type': 'application/x-espprint-settings' },
      body: new URLSearchParams(fields).toString(), cache: 'no-store',
    } : { cache: 'no-store' });
    const data = await reply.json().catch(() => null);
    if (!reply.ok || !data) throw new Error(messages[data?.error] ?? '无法与打印桥通信，请检查设备是否在线。');
    return data as T;
  }

  async function load() {
    loading = true;
    loadError = '';
    network = null;
    access = null;
    try {
      const reply = await fetch(adminUrl, { cache: 'no-store' });
      // Older firmware has no admin endpoint; never treat other failures as open.
      admin = reply.status === 404 ? null : reply.ok ? await reply.json() : null;
      if (reply.status !== 404 && (!admin || !reply.ok)) throw new Error('admin status unavailable');
      if (admin?.enabled && !admin.authenticated) return;
      const [net, acl] = await Promise.all([api<Network>(networkUrl), api<AccessReply>(accessUrl)]);
      network = net;
      access = { ...acl, devices: acl.devices.map(({ ip, mac, ...permissions }): Rule => ({
        ...permissions, kind: mac ? 'mac' : 'ip', address: mac ?? ip ?? '',
      })) };
    } catch {
      loadError = '无法读取设置。请确认打印桥在线，并已使用支持工作台设置的固件。';
    } finally {
      loading = false;
    }
  }
  onMount(() => { void load(); });

  async function adminAction(action: 'login' | 'change' | 'logout') {
    if (!admin || adminBusy || savingNetwork || savingAccess || restarting) return;
    adminNote = '';
    if (action === 'change' && (adminPassword !== adminConfirm || !/^[ -~]{16,63}$/.test(adminPassword))) {
      adminNote = '请确认两次密码相同，且使用 16–63 个可打印 ASCII 字符。';
      return;
    }
    adminBusy = true;
    try {
      await api(adminUrl, { token: admin.csrf, action, password: action === 'logout' ? '' : adminPassword });
      adminNote = action === 'change' ? '密码已修改，请使用新密码登录。' : '';
      await load();
    } catch (err) {
      adminNote = err instanceof Error ? err.message : '操作失败，请重试。';
    } finally {
      adminPassword = ''; adminConfirm = ''; adminBusy = false;
    }
  }

  async function saveNetwork(event: SubmitEvent) {
    event.preventDefault();
    if (!network || savingNetwork || savingAccess || restarting) return;
    networkNote = '';
    networkError = false;
    if (byteSize(network.name.trim()) > 63) {
      networkError = true;
      networkNote = '打印机发现名称最多 63 个 UTF-8 字节。';
      return;
    }
    if (!window.confirm('如有变更，保存后打印桥将重启并短暂断开。确定保存吗？')) return;
    savingNetwork = true;
    const { token, mode, ip, mask, gateway, dns, name, hostname, defaultHostname } = network;
    try {
      const result = await api<{ changed: boolean }>(networkUrl, {
        token, mode, name: name.trim(), hostname: hostname.trim(), ip: mode === 'static' ? ip.trim() : '',
        mask: mode === 'static' ? mask.trim() : '', gateway: mode === 'static' ? gateway.trim() : '',
        dns: mode === 'static' ? dns.trim() : '',
      });
      if (result.changed) {
        const target = mode === 'static' ? ip.trim() : `${hostname.trim() || defaultHostname}.local`;
        reconnect = `http://${target}/#/settings`;
        restarting = true;
        networkNote = '已保存，打印桥正在重启。请等设备重新上线后打开下面的地址。';
      } else networkNote = '当前设置没有变化，无需重启。';
    } catch (err) {
      networkError = true;
      networkNote = err instanceof Error ? err.message : '保存结果未知，请重新连接后检查。';
    } finally {
      savingNetwork = false;
    }
  }

  function addCurrentDevice() {
    if (!access?.currentMac || access.devices.length >= limit) return;
    if (access.devices.some(d => d.kind === 'mac' && normalizeMac(d.address) === access?.currentMac)) {
      accessError = true;
      accessNote = '当前设备的 MAC 已在列表中。';
      return;
    }
    accessError = false;
    accessNote = '';
    access.devices.push({ kind: 'mac', address: access.currentMac, name: '当前设备', print: true, scan: false });
  }

  async function saveAccess(event: SubmitEvent) {
    event.preventDefault();
    if (!access || access.setupOnly || savingAccess || savingNetwork || restarting) return;
    accessNote = '';
    accessError = false;
    if ((access.enabled && !access.devices.length) || access.devices.some(d => !d.address.trim() || !d.name.trim() || byteSize(d.name.trim()) > 47 || (!d.print && !d.scan))) {
      accessNote = '每条规则都要填写 IP 或 MAC 和名称（最多 47 字节），并至少允许打印或扫描中的一项。开启时至少添加一台设备。';
      accessError = true;
      return;
    }
    if (access.devices.some(d => macPattern.test(d.address.trim()) !== (d.kind === 'mac'))) {
      accessError = true;
      accessNote = '请检查地址类型；MAC 示例：02:12:34:56:78:9A。';
      return;
    }
    const fields: Record<string, string> = { token: access.token, enabled: access.enabled ? '1' : '0' };
    for (let i = 0; i < limit; i++) {
      const d = access.devices[i];
      fields[`ip${i}`] = d?.kind === 'mac' ? normalizeMac(d.address) : d?.address.trim() ?? '';
      fields[`name${i}`] = d?.name.trim() ?? '';
      fields[`print${i}`] = d?.print ? '1' : '0';
      fields[`scan${i}`] = d?.scan ? '1' : '0';
    }
    savingAccess = true;
    try {
      await api<{ ok: boolean }>(accessUrl, fields);
      accessNote = '白名单已保存，立即对新请求生效，无需重启。';
    } catch (err) {
      accessError = true;
      accessNote = err instanceof Error ? err.message : '保存失败，请重试。';
    } finally {
      savingAccess = false;
    }
  }
  let rebootBusy = $state(false);
  let rebootNote = $state('');
  async function rebootDevice() {
    if (rebootBusy) return;
    if (!confirm('确定重启设备？重启期间打印和扫描会短暂中断。')) return;
    rebootBusy = true;
    rebootNote = '';
    try {
      const reply = await fetch('/api/reboot', {
        method: 'POST',
        headers: { 'Content-Type': 'application/x-espprint-settings' },
      });
      if (reply.status === 409) throw new Error('设备正在处理任务，请在空闲后重试。');
      if (reply.status === 503) throw new Error('设备无法启动重启任务，请稍后重试。');
      if (!reply.ok) throw new Error('重启请求失败，请检查设备连接。');
      rebootNote = '设备正在重启，约 10 秒后恢复。';
    } catch (err) {
      rebootNote = err instanceof Error ? err.message : '重启失败，请重试。';
    } finally {
      rebootBusy = false;
    }
  }
</script>

<div class="settings">
  <header><h1>设备设置</h1><p class="muted">在工作台修改打印机名称、网络地址和打印／扫描白名单。</p></header>
  {#if loading}
    <p role="status">正在读取设置…</p>
  {:else if loadError}
    <div class="card card-pad"><p role="alert">{loadError}</p><button class="btn" onclick={load}>重试</button></div>
  {:else}
    {#if admin}
      <section class="card card-pad" aria-labelledby="admin-heading">
        <h2 id="admin-heading">管理员保护</h2>
        {#if !admin.available}
          <p role="alert">管理员凭据暂不可用。管理操作已锁定，请现场恢复；打印扫描不受影响。</p>
        {:else if !admin.enabled}
          <p>尚未启用 · 仅适合可信局域网。</p>
          <p class="muted small">首次启用或忘记密码：现场进入配网模式，修改默认热点密码，重新进入私有热点后打开「工作台管理员设置」。启用后日常管理无需按键。</p>
        {:else if !admin.authenticated}
          <form onsubmit={(event) => { event.preventDefault(); void adminAction('login'); }}>
            <fieldset disabled={adminBusy}>
              <label class="field">管理员密码<input class="input" type="password" required maxlength="63" autocomplete="current-password" bind:value={adminPassword} /></label>
              <button class="btn primary">{adminBusy ? '正在登录…' : '登录管理员'}</button>
            </fieldset>
          </form>
        {:else}
          <p>已登录 · 会话最长 8 小时，重启后需重新登录。</p>
          <form onsubmit={(event) => { event.preventDefault(); void adminAction('change'); }}>
            <fieldset disabled={adminBusy || savingNetwork || savingAccess || restarting}>
              <label class="field">新管理员密码<input class="input" type="password" minlength="16" maxlength="63" required autocomplete="new-password" bind:value={adminPassword} /></label>
              <label class="field">确认管理员密码<input class="input" type="password" minlength="16" maxlength="63" required autocomplete="new-password" bind:value={adminConfirm} /></label>
              <div class="row wrap"><button class="btn primary">修改密码</button><button class="btn" type="button" onclick={() => void adminAction('logout')}>退出登录</button></div>
            </fieldset>
          </form>
        {/if}
        {#if adminNote}<p role="status">{adminNote}</p>{/if}
        <small class="muted">局域网网页仍使用 HTTP，请勿在公共网络输入密码。签名固件升级和现场恢复保留独立授权。</small>
      </section>
    {/if}
    {#if !admin?.enabled || admin.authenticated}<HealthCard />{/if}
    <section class="card card-pad" aria-labelledby="reboot-heading">
      <h2 id="reboot-heading">重启设备</h2>
      <p class="muted small">设置保存后若未自动生效，可在此重启。重启期间打印、扫描和网页会短暂中断。</p>
      {#if rebootNote}<p role="status">{rebootNote}</p>{/if}
      <button class="btn" type="button" disabled={rebootBusy} onclick={() => void rebootDevice()}>{rebootBusy ? '正在重启…' : '重启设备'}</button>
    </section>
    {#if network && access}
    <section class="card card-pad" aria-labelledby="network-heading">
      <h2 id="network-heading">名称与网络</h2>
      <p class="muted small">当前地址：{device.network?.ipv4 || '—'}　·　名称或网络改动需重启打印桥，不会更改 Wi-Fi 密码。</p>
      <form onsubmit={saveNetwork}>
        <fieldset disabled={savingNetwork || savingAccess || restarting}>
          <div class="fields">
            <label class="field">打印机发现名称<input class="input" maxlength="63" bind:value={network.name} placeholder={device.printer?.name ?? '留空使用默认名称'} /><small class="muted">AirPrint 中显示的名称，支持中文。留空恢复默认。</small></label>
            <label class="field">局域网主机名<input class="input" maxlength="32" pattern={'[A-Za-z0-9](?:[A-Za-z0-9\\-]{0,30}[A-Za-z0-9])?'} autocapitalize="none" spellcheck="false" bind:value={network.hostname} placeholder={network.defaultHostname} /><small class="muted">用于 .local 网页地址；不填写 .local 后缀。</small></label>
            <label class="field">IPv4 地址模式<select class="input" bind:value={network.mode}><option value="dhcp">自动获取（DHCP）</option><option value="static">静态 IPv4</option></select></label>
          </div>
          {#if network.mode === 'static'}
            <p class="muted small">请使用未占用的同网段地址，建议先在路由器中预留。</p>
            <div class="fields">
              <label class="field">IPv4 地址<input class="input" maxlength="15" inputmode="decimal" required bind:value={network.ip} placeholder="192.168.1.50" /></label>
              <label class="field">子网掩码<input class="input" maxlength="15" inputmode="decimal" required bind:value={network.mask} placeholder="255.255.255.0" /></label>
              <label class="field">默认网关<input class="input" maxlength="15" inputmode="decimal" required bind:value={network.gateway} placeholder="192.168.1.1" /></label>
              <label class="field">DNS（可选）<input class="input" maxlength="15" inputmode="decimal" bind:value={network.dns} placeholder="留空使用默认网关" /></label>
            </div>
          {/if}
          <button class="btn primary">{savingNetwork ? '正在保存…' : '保存名称与网络'}</button>
        </fieldset>
      </form>
      {#if networkNote}<p role={networkError ? 'alert' : 'status'}>{networkNote}</p>{/if}
      {#if reconnect}
        <p><a href={reconnect} onclick={(event) => {
          if (reconnect === location.href) { event.preventDefault(); location.reload(); }
        }}>重新打开工作台：{reconnect}</a></p>
      {/if}
      <small class="muted">如果新地址无法访问，可长按 BOOT 约 6 秒进入配网热点恢复 DHCP。</small>
    </section>

    <section class="card card-pad" aria-labelledby="access-heading">
      <h2 id="access-heading">打印／扫描白名单</h2>
      <p class="muted small">默认关闭；开启后按客户端的 IP 或 MAC 放行，每条规则可分别授权打印和扫描。MAC 适合 DHCP 客户端，仅限同一二层网络；iPhone 请使用当前 Wi‑Fi 的固定私有地址。</p>
      {#if access.setupOnly}
        <p role="status">USB/IP 已开启：电脑端正在打印或扫描时，本机任务会排队等待（最长约 90 秒）；断开电脑端连接后自动恢复。白名单在工作台中只读，如需修改请断开电脑端后长按 BOOT 约 6 秒进入配网热点。</p>
      {/if}
      <p class="muted small">USB/IP 使用明文 TCP 3240；白名单关闭时，同一局域网内的主机都可尝试连接，请只在可信网络使用。</p>
      <form onsubmit={saveAccess}>
        <fieldset disabled={access.setupOnly || savingAccess || savingNetwork || restarting}>
          <label class="check"><input type="checkbox" bind:checked={access.enabled} /> 启用白名单</label>
          {#each access.devices as rule, i}
            <fieldset class="rule">
              <legend>设备 {i + 1}</legend>
              <div class="fields">
                <label class="field">设备名称<input class="input" required maxlength="47" bind:value={rule.name} placeholder="我的 iPhone" /></label>
                <label class="field">地址类型<select class="input" bind:value={rule.kind} onchange={() => rule.address = ''}>
                  <option value="ip">IP 地址</option><option value="mac">MAC 地址</option>
                </select></label>
                <label class="field">{rule.kind === 'mac' ? 'MAC 地址' : 'IPv4 或 IPv6 地址'}<input class="input" required maxlength={rule.kind === 'mac' ? 17 : 45} spellcheck="false" autocapitalize="none" bind:value={rule.address} placeholder={rule.kind === 'mac' ? '02:12:34:56:78:9A' : '192.168.1.25'} /></label>
              </div>
              <div class="row wrap">
                <label class="check"><input type="checkbox" bind:checked={rule.print} /> 允许打印</label>
                <label class="check"><input type="checkbox" bind:checked={rule.scan} /> 允许扫描</label>
                <button type="button" class="btn ghost" aria-label={`移除设备 ${i + 1}`} onclick={() => access?.devices.splice(i, 1)}>移除</button>
              </div>
            </fieldset>
          {/each}
          <div class="row wrap">
            <button type="button" class="btn" disabled={access.devices.length >= limit} onclick={() => access?.devices.push({ kind: 'ip', address: '', name: '', print: true, scan: false })}>添加设备</button>
            <button type="button" class="btn" disabled={!access.currentMac || access.devices.length >= limit} onclick={addCurrentDevice}>添加当前设备</button>
            <button class="btn primary">{savingAccess ? '正在保存…' : '保存白名单'}</button>
            <small class="muted">{access.devices.length} / {limit} 台</small>
          </div>
        </fieldset>
      </form>
      {#if !access.currentMac}<small class="muted">未识别到当前设备的 MAC。可手动填入；如果打印桥无法识别该设备，请改用 IP 规则。</small>{/if}
      {#if accessNote}<p role={accessError ? 'alert' : 'status'}>{accessNote}</p>{/if}
      <small class="muted">白名单只限制打印和扫描。MAC 可被冒用，不是管理鉴权。{admin?.enabled ? '管理操作需管理员登录。' : '当前未启用管理员保护，仅限可信网络使用。'}</small>
    </section>
    <UsbIpSettings csrf={network.token} />
    <RecoverySettings csrf={network.token} />
    <CloudSupport csrf={network.token} />
    {/if}
  {/if}
</div>

<style>
  .settings { max-width: 900px; margin: auto; display: grid; gap: 18px; }
  header p { margin-top: 5px; }
  section { display: grid; gap: 12px; min-width: 0; }
  fieldset { min-width: 0; border: 0; padding: 0; margin: 0; display: grid; gap: 14px; justify-items: start; }
  .fields { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 10px 14px; width: 100%; }
  .field { display: grid; gap: 4px; align-content: start; min-width: 0; }
  .input { width: 100%; }
  .check { display: inline-flex; gap: 6px; align-items: center; min-height: 36px; }
  .rule { width: 100%; border: 1px solid var(--border); border-radius: 10px; padding: 10px 12px; }
  legend { padding: 0 5px; font-weight: 600; }
  a { overflow-wrap: anywhere; }
  @media(max-width: 620px) { .fields { grid-template-columns: 1fr; } }
</style>
